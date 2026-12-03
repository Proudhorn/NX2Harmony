"""Container half of fill_shaders_ohos.py (python:3.14, /android = the reference, read-only).
Translates the device's shader requests as android/fill_shaders.py does: the translator's --service mode with the seed's
SPIRV-Cross and chain, then the Vulkan reflection (android/vk_reflect.py). The translator is the HarmonyOS build
(native-harmonyos/xlate, TOTK_XLATE_SB_ALIGN from the environment: the same alignment as the seed). <variant>.spv and .vk
go to <out>; <key>.vv is the seed's own list (<seed>/<key>.vv, when there) plus the new row, written to <out> and <seed>.
usage: fill_xlate_in_container.py <requests dir> <seed shaders/<version> dir> <out dir> <translator> <spirv-cross>

TOTK_VK_DEPS=queried (Z-A): a variant's texture dependencies are only the slots the translator asked the type of
(res.json tex_queried: Ryujinx asks for texture buffers and size / sample-count queries only, BindlessElimination
rewriteSamplerType). Service.cs also makes every sampled slot a dependency, because a depth texture there changes the
Metal declaration; the SPIR-V does not change (Program.cs drops the depth class), so on Vulkan those dependencies only
turned another bound texture kind into a miss: 217 of the first 220 Z-A shaders filled again came out byte-identical.
A row whose dependencies an existing row already has is not added (the device would have matched that one).

Switch 2 (arch sm86; tools/ns2_request.py, docs/design/P2-spill.md 5.3.5 and 5.3.7): the bindings the reference's
reflection leaves unknown get the replay's kinds (ns2_kinds); with TOTK_SMEM_PLAN (the plan file in the container) every
request goes through apply_smem_plan before the translator (TOTK_SMEM_MODE seed, the default, or fill), so each entry
(the seed build, its --variants pass, the device fill) uses the plan here and nowhere else; a module the translator
spilled (res.json "spill") gets the .vk line "spill <slice> <left> <abi>" after vk_reflect.vk_text's. A reflection the
replay would bind wrongly (a sentinel buffer at an unknown offset, a spill without its binding or the reverse) fails that
variant: it is listed in filled.json "failed" and nothing of it is written.
"""
import json, os, shutil, subprocess, sys, tempfile
from pathlib import Path
VK_DEPS = os.environ.get('TOTK_VK_DEPS') == 'queried'
sys.path.insert(0, '/android/games/totk/android'); sys.path.insert(0, '/android/games/totk/scripts')
sys.path.insert(0, str(Path(__file__).resolve().parent))   # ns2_request.py (/tools, /repo/native-harmonyos/tools)
import vk_reflect
from prepare_shader_seed import CHAIN
import ns2_request

# ns2_request.py repeats the reference's descriptor types (it is imported on the PC too, without vk_reflect.py)
if (vk_reflect.SAMPLER, vk_reflect.SAMPLED_IMAGE, vk_reflect.UNIFORM_BUFFER, vk_reflect.STORAGE_BUFFER) != \
        (ns2_request.SAMPLER, ns2_request.SAMPLED_IMAGE, ns2_request.UNIFORM_BUFFER, ns2_request.STORAGE_BUFFER):
    sys.exit('vk_reflect.py descriptor types differ from ns2_request.py')
ns2_kinds = ns2_request.ns2_kinds   # the bindless pools from TOTK_XLATE_POOL_* (the translator's environment)
PLAN, MODE = ns2_request.plan_from_env()

req_dir, seed, out, translator, spirv_cross = (Path(p) for p in sys.argv[1:6])
out.mkdir(parents=True, exist_ok=True)
names = sorted(p.name for p in req_dir.glob('*.json'))
print(f'{len(names)} requests', flush=True)
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp); xl = tmp / 'out'; xl.mkdir()
    proc = subprocess.Popen([str(translator), '--service', '--spirv-cross', str(spirv_cross), '--out', str(xl), '--chain', CHAIN],
                            stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    done, failed, planned = [], [], {}
    for n in names:
        rq = json.loads((req_dir / n).read_text())
        if PLAN is not None:   # before the translator: smem_max / shared by the plan (ns2_request.apply_smem_plan)
            cls = ns2_request.apply_smem_plan(rq, PLAN, MODE)
            planned[cls or '-'] = planned.get(cls or '-', 0) + 1
        code = tmp / f'{rq["variant"]}.code'; code.write_bytes(bytes.fromhex(rq.pop('code_hex')))
        rq['code'] = str(code)
        proc.stdin.write(json.dumps(rq) + '\n'); proc.stdin.flush()
        reply = json.loads(proc.stdout.readline())
        (done if reply.get('ok') else failed).append((n, rq, reply.get('error')))
    proc.stdin.close(); proc.wait()
    files, written = [], []
    for n, rq, _ in done:
        variant = rq['variant']; key = variant.split('-')[0]
        stage = vk_reflect.STAGES[rq['stage']]
        refl = json.loads((xl / f'{variant}_b.json').read_text())
        res = json.loads((xl / f'{variant}.res.json').read_text())
        r = vk_reflect.reflect((xl / f'{variant}.spv').read_bytes(), res, stage)
        try:
            if rq.get('arch') == 'sm86':
                ns2_kinds(r, res)
            # every request, not only sm86: a spill the reflection did not pair (its buffer left of kind 0) fails here, not
            # only at the gate; '' unless the translator spilled the shared memory (unchanged output otherwise)
            spill = ns2_request.spill_line(r, res, stage)
        except ns2_request.ReflectError as e:
            failed.append((n, rq, f'reflection: {e}'))
            continue
        deps = refl.get('deps') or {}
        if VK_DEPS:
            asked = {str(s) for s in res.get('tex_queried') or []}
            deps = {**deps, 'tex': {s: v for s, v in (deps.get('tex') or {}).items() if s in asked}}
        if refl.get('threadgroup_size'):
            r['local'] = tuple(refl['threadgroup_size'])
        shutil.copy2(xl / f'{variant}.spv', out / f'{variant}.spv')
        (out / f'{variant}.vk').write_text(vk_reflect.vk_text(r, stage, refl.get('c1', '')) + spill)
        vv_seed = seed / f'{key}.vv'
        rows = vv_seed.read_text().splitlines() if vv_seed.is_file() else []
        flat = vk_reflect.flat_deps(deps)
        row = f'{variant}\t{flat}'
        if row not in rows and not (VK_DEPS and any(r_.split('\t', 1)[1:] == [flat] or (r_.find('\t') < 0 and not flat) for r_ in rows)):
            rows.append(row)
        text = '\n'.join(rows) + '\n'
        (out / f'{key}.vv').write_text(text); vv_seed.write_text(text)
        shutil.copy2(out / f'{variant}.spv', seed / f'{variant}.spv'); shutil.copy2(out / f'{variant}.vk', seed / f'{variant}.vk')
        files += [f'{variant}.spv', f'{variant}.vk', f'{key}.vv']
        written.append(n)
    summary = {'done': written, 'files': sorted(set(files)), 'failed': [[n, e] for n, _, e in failed]}
    if PLAN is not None:   # (only then: without a plan filled.json stays as it was)
        summary['smem_plan'] = dict(mode=MODE, keys=len(PLAN), requests={k: planned[k] for k in sorted(planned)})
    (out / 'filled.json').write_text(json.dumps(summary, indent=1))
    print(f'filled {len(written)} variants, {len(failed)} failed', flush=True)
    if PLAN is not None:
        print(f'smem plan ({MODE}): ' + ', '.join(f'{k} {v}' for k, v in sorted(planned.items())), flush=True)
    for n, _, e in failed[:20]:
        print(f'  {n}: {e}')
