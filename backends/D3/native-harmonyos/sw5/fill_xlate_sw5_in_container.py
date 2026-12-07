"""tools/fill_xlate_nvn1_in_container.py (Z-A's and Kirby's NVN1 copy) for Samurai Warriors 5, unchanged in what it writes
into the seed, plus a count of the translator's notes (res.json "notes", which the NVN1 copy drops with its temporary
folder): per variant, the notes by class, into filled.json "notes". The class that matters (design 7.4, "the gate's
count"): a texture type query on a combined-handle slot (c[2] + 0x20 + 8 N) the translator could not map, "no PC type,
2D" with slot -1; with TOTK_XLATE_COMBINED_TEX=1 there must be none.

Container half of sw5/sw5_seed.py (python:3.14, /android = the reference, read-only). Translates shader requests as
android/fill_shaders.py does: the translator's --service mode with the seed's SPIRV-Cross and chain, then the Vulkan
reflection (android/vk_reflect.py). <variant>.spv and .vk go to <out>; <key>.vv is the seed's own list (<seed>/<key>.vv,
when there) plus the new row, written to <out> and <seed>.
usage: fill_xlate_sw5_in_container.py <requests dir> <seed shaders/<version> dir> <out dir> <translator> <spirv-cross>

TOTK_VK_DEPS=queried (Z-A): a variant's texture dependencies are only the slots the translator asked the type of
(res.json tex_queried). A row whose dependencies an existing row already has is not added.
"""
import json, os, re, shutil, subprocess, sys, tempfile
from collections import Counter
from pathlib import Path
VK_DEPS = os.environ.get('TOTK_VK_DEPS') == 'queried'
sys.path.insert(0, '/android/games/totk/android'); sys.path.insert(0, '/android/games/totk/scripts')
import vk_reflect
from prepare_shader_seed import CHAIN

# Program.cs QuerySamplerType / QueryTextureFormat, ConstantBuffer1Read and the translator's logger (Notes)
NOTE_TEX = re.compile(r'贴图句柄 (-?[0-9A-F]+)（常量段 (-?\d+)，槽 (-?\d+)）无 PC 类型，按 2D')
COMBINED_BASE, COMBINED_SLOTS = 0x20, 32


def note_class(n):
    m = NOTE_TEX.search(n)
    if m:
        handle, slot = int(m.group(1), 16), int(m.group(3))
        b = (handle & 0x3fff) * 4
        if slot >= 0:
            return 'tex_2d_slot_default'   # a slot the translator mapped, with no answer: the default variant's 2D
        if COMBINED_BASE <= b < COMBINED_BASE + 8 * COMBINED_SLOTS and (b - COMBINED_BASE) % 8 == 0:
            return 'tex_2d_combined_unmapped'   # the gate's count: must be 0 with TOTK_XLATE_COMBINED_TEX=1
        return 'tex_2d_unmapped_other'
    if n.startswith('图像句柄'):
        return 'img_format_default'
    if n.startswith('c1 读越界'):
        return 'c1_out_of_bounds'
    if n.startswith('gather bias'):
        return 'gather_bias'
    if n.startswith('[totk-cg]') or n.startswith('[totk-'):
        return 'translator_log'
    return 'other'


req_dir, seed, out, translator, spirv_cross = (Path(p) for p in sys.argv[1:6])
out.mkdir(parents=True, exist_ok=True)
names = sorted(p.name for p in req_dir.glob('*.json'))
print(f'{len(names)} requests', flush=True)
notes = {}
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp); xl = tmp / 'out'; xl.mkdir()
    proc = subprocess.Popen([str(translator), '--service', '--spirv-cross', str(spirv_cross), '--out', str(xl), '--chain', CHAIN],
                            stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    done, failed = [], []
    for n in names:
        rq = json.loads((req_dir / n).read_text())
        code = tmp / f'{rq["variant"]}.code'; code.write_bytes(bytes.fromhex(rq.pop('code_hex')))
        rq['code'] = str(code)
        proc.stdin.write(json.dumps(rq) + '\n'); proc.stdin.flush()
        reply = json.loads(proc.stdout.readline())
        (done if reply.get('ok') else failed).append((n, rq, reply.get('error')))
    proc.stdin.close(); proc.wait()
    files = []
    for n, rq, _ in done:
        variant = rq['variant']; key = variant.split('-')[0]
        stage = vk_reflect.STAGES[rq['stage']]
        refl = json.loads((xl / f'{variant}_b.json').read_text())
        res = json.loads((xl / f'{variant}.res.json').read_text())
        c = Counter(note_class(x) for x in res.get('notes') or [])
        ex = next((x for x in res.get('notes') or [] if note_class(x) in ('tex_2d_combined_unmapped', 'tex_2d_unmapped_other', 'other')), None)
        if c:
            notes[variant] = dict(c, **({'example': ex} if ex else {}))
        r = vk_reflect.reflect((xl / f'{variant}.spv').read_bytes(), res, stage)
        deps = refl.get('deps') or {}
        if VK_DEPS:
            asked = {str(s) for s in res.get('tex_queried') or []}
            deps = {**deps, 'tex': {s: v for s, v in (deps.get('tex') or {}).items() if s in asked}}
        if refl.get('threadgroup_size'):
            r['local'] = tuple(refl['threadgroup_size'])
        shutil.copy2(xl / f'{variant}.spv', out / f'{variant}.spv')
        (out / f'{variant}.vk').write_text(vk_reflect.vk_text(r, stage, refl.get('c1', '')))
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
    (out / 'filled.json').write_text(json.dumps({'done': [n for n, _, _ in done], 'files': sorted(set(files)),
                                                 'failed': [[n, e] for n, _, e in failed], 'notes': notes}, indent=1))
    print(f'filled {len(done)} variants, {len(failed)} failed', flush=True)
    for n, _, e in failed[:20]:
        print(f'  {n}: {e}')
