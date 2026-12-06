"""Container half of native-harmonyos/ksa/ksa_seed.py (python:3.14), from mkw/mkw_seed_in_container.py (git 87c62fe) without
the NVN2 parts (the shared-memory plan, the mesh kernels). Mounts:
  /work          the build's Docker volume (ksa-seed-work), shared by every container of the build
  /in/plan       a plan folder of ksa_seed.py (plan.json, chunk-NNNN.jsonl: one translation request a line), read-only
  /in/xlate      the translator (totk_xlate), read-only;  /in/sc  SPIRV-Cross, read-only
  /tools         native-harmonyos/tools (fill_xlate_nvn1_in_container.py), read-only
  /android       the totk-android checkout (vk_reflect, prepare_shader_seed's CHAIN), read-only
  /out           (some commands) a folder on the PC for small results

  work <services>      take the next chunk nobody took (mkdir under /work/claims), split its requests by shader key into
                       <services> shards and run tools/fill_xlate_nvn1_in_container.py on each shard, unchanged, as a
                       subprocess (one translator each), into /work/seed/ksa327680; write /work/reports/<tag>-<chunk>.json
                       (done, failed, seconds); again until no chunk is left. A shard whose process fails (not a single
                       shader's translation: that is only recorded) writes /work/failed, and every container stops after
                       its current chunk.
  collect <tag>        the reports of one plan (tag) joined -> /out/<tag>-translate.json (counts, failures by error)
  audit <jobs>         the offline audits of the seed (review shaders.md 13): SPIR-V capabilities (by stage), VS Layer /
                       ViewportIndex outputs, BaseVertex / BaseInstance / DrawIndex readers, VS storage-buffer writes and
                       image stores (.vk rw on stage 0), binding kinds and kind-0 (unclassified) bindings, the
                       'Vector access is out of bounds' modules of spirv-val's log -> /out/audit-raw.json
  gbuffer <suffix>     the pixel shaders whose default (<key>-<suffix>) .vv row lists fout:2 among 3 or more colour outputs
                       -> stdout JSON
  check-variants <suffix>  /in/plan/rows.json's variants: in the seed, their .vv row there, their module's SHA-1, and the
                       runtime's choice (vk_shader.c deps_match over the key's rows, a missing answer the default): the
                       variant for its answers, the default variant for none -> stdout JSON
  capfix <list | ->     before spirv-val: OpCapability StorageImageExtendedFormats added to the modules (listed, or every
                       one) that declare an image of an extended format without it (capfix_one) -> stdout JSON
  prune-rows           after spirv-val on the whole seed: the .vv rows of the modules it set aside removed -> stdout JSON
  fill-finish <list>   the device fill's new modules (one .spv name a line), after spirv-val and SSA: a module spirv-val
                       set aside loses its .vv row (a .vv left empty goes); a module no .vv row lists (an earlier row has
                       its answers: the device would never pick it) is removed; for the rest the row's answers and the
                       module's SHA-1 -> stdout JSON {variant: {status: listed / shadowed / invalid, deps, sha1}}
  fill-begin <tag>     before the device fill translates /in/plan's requests into the seed: the .vv of each key they touch
                       and any module of theirs already there copied to /work/journal/<tag>/ (journal.json lists them)
  fill-rollback <tag>  a fill that failed after that: its new modules removed, the overwritten ones and the .vv put back
  fill-commit <tag>    a fill that was packed: its journal removed
  stats                file counts and bytes of the seed folders on the volume -> stdout JSON

A key's requests are always in one shard of one chunk, so one process reads and writes that key's .vv (fill_xlate's
read-modify-write of <seed>/<key>.vv is safe without locks), and the result does not depend on how the work was cut.
"""
import hashlib, json, os, re, shutil, struct, subprocess, sys, time
from collections import Counter
from pathlib import Path

WORK = Path(os.environ.get('KSA_WORK') or '/work')
PLAN = Path('/in/plan')
SEED = Path(os.environ.get('KSA_SEED_DIR') or WORK / 'seed' / 'ksa327680')
CLAIMS, REPORTS, FAILED, JOURNAL = WORK / 'claims', WORK / 'reports', WORK / 'failed', WORK / 'journal'
FILL = '/tools/fill_xlate_nvn1_in_container.py'
XLATE, SPIRV_CROSS = '/in/xlate/totk_xlate', '/in/sc/spirv-cross'
KEY = re.compile(r'^[0-9a-f]{64}$')


def say(*a):
    print(time.strftime('[%H:%M:%S]'), *a, flush=True)


def shards_of(reqs, n):
    """Requests cut into n shards by key: keys heaviest first (code bytes) onto the lightest shard so far."""
    weight = {}
    for rq in reqs:
        k = rq['variant'][:64]
        weight[k] = weight.get(k, 0) + len(rq.get('code_hex', '')) // 2 + 4096
    load, of = [0] * n, {}
    for k in sorted(weight, key=lambda k: (-weight[k], k)):
        i = min(range(n), key=lambda j: (load[j], j))
        of[k] = i; load[i] += weight[k]
    out = [[] for _ in range(n)]
    for rq in reqs:
        out[of[rq['variant'][:64]]].append(rq)
    return [s for s in out if s]


def work(services):
    plan = json.loads((PLAN / 'plan.json').read_text())
    tag = plan['tag']
    for d in (CLAIMS, REPORTS, SEED):
        d.mkdir(parents=True, exist_ok=True)
    if not (SEED / 'sb-align.txt').is_file():   # the alignment the modules are translated with (totk_napi.c reads it)
        (SEED / 'sb-align.txt').write_text((os.environ.get('TOTK_XLATE_SB_ALIGN') or '256') + '\n')
    names = sorted(p.stem for p in PLAN.glob('chunk-*.jsonl'))
    mine = 0
    for name in names:
        if FAILED.exists():
            say('another container failed; stopping'); return 1
        try:
            (CLAIMS / f'{tag}-{name}').mkdir()
        except FileExistsError:
            continue
        t0 = time.monotonic()
        with open(PLAN / f'{name}.jsonl', encoding='utf-8') as f:
            reqs = [json.loads(line) for line in f if line.strip()]
        tmp = Path('/tmp') / name
        shutil.rmtree(tmp, ignore_errors=True)
        procs = []
        for i, shard in enumerate(shards_of(reqs, services)):
            d = tmp / f's{i:02d}'
            (d / 'in').mkdir(parents=True)
            for rq in shard:
                (d / 'in' / f'{rq["variant"]}.json').write_text(json.dumps(rq))
            log = open(d / 'log.txt', 'w')
            procs.append((d, log, subprocess.Popen(['python3', FILL, str(d / 'in'), str(SEED), str(d / 'out'), XLATE, SPIRV_CROSS],
                                                   stdout=log, stderr=subprocess.STDOUT)))
        done, failed = [], []
        for d, log, p in procs:
            p.wait(); log.close()
            f = d / 'out' / 'filled.json'
            if p.returncode or not f.is_file():
                FAILED.write_text(f'{tag}-{name} {d.name} exit {p.returncode}')
                print((d / 'log.txt').read_text(errors='replace')[-3000:], flush=True)
                say(f'{name}/{d.name}: {Path(FILL).name} failed ({p.returncode})')
                return 1
            r = json.loads(f.read_text())
            done += [n[:-len('.json')] for n in r['done']]
            failed += [[n[:-len('.json')], e] for n, e in r['failed']]
        rep = dict(tag=tag, chunk=name, seconds=round(time.monotonic() - t0, 1), requests=len(reqs),
                   done=sorted(done), failed=sorted(failed, key=lambda x: x[0]))
        part = REPORTS / f'{tag}-{name}.partial'
        part.write_text(json.dumps(rep)); os.replace(part, REPORTS / f'{tag}-{name}.json')
        shutil.rmtree(tmp, ignore_errors=True)
        mine += 1
        say(f'{name}: {len(reqs)} requests, {len(done)} translated, {len(failed)} failed, {rep["seconds"]} s')
    say(f'no chunk left ({mine} done here)')
    return 0


def collect(tag):
    plan = json.loads((PLAN / 'plan.json').read_text())
    names = sorted(p.stem for p in PLAN.glob('chunk-*.jsonl'))
    missing = [n for n in names if not (REPORTS / f'{tag}-{n}.json').is_file()]
    reps = [json.loads((REPORTS / f'{tag}-{n}.json').read_text()) for n in names if n not in missing]
    errors = {}
    for r in reps:
        for v, e in r['failed']:
            errors.setdefault((e or '?')[:110], []).append(v)
    out = dict(tag=tag, chunks=len(names), missing=missing, failed_mark=FAILED.read_text() if FAILED.exists() else None,
               requests=sum(r['requests'] for r in reps), translated=sum(len(r['done']) for r in reps),
               failed=sum(len(r['failed']) for r in reps), planned=plan.get('requests'),
               chunk_seconds=dict(sum=round(sum(r['seconds'] for r in reps), 1), max=max((r['seconds'] for r in reps), default=0)),
               errors={e: sorted(v) for e, v in sorted(errors.items(), key=lambda kv: (-len(kv[1]), kv[0]))},
               done=sorted(v for r in reps for v in r['done']))
    Path('/out').mkdir(exist_ok=True)
    (Path('/out') / f'{tag}-translate.json').write_text(json.dumps(out, indent=1))
    print(json.dumps({k: v for k, v in out.items() if k not in ('errors', 'done')}))
    return 0 if not missing and out['failed_mark'] is None else 1


# ---------------------------------------------------------------- the runtime's variant choice (vk_shader.c)

LIMIT = dict(tex=128, img=32, attr=16, fout=8)
DEFAULT = dict(tex='2d', img='', attr='float', fout='float')


def parse_flat(flat):
    """'kind:slot=value;...' -> {kind: {slot: value}} (None for an entry the runtime cannot parse: deps_match fails)"""
    out = {k: {} for k in LIMIT}
    for it in [x for x in flat.split(';') if x]:
        m = re.fullmatch(r'([a-z]+):(-?[0-9]+)=(.*)', it)
        if not m:
            return None
        out.setdefault(m.group(1), {})[int(m.group(2))] = m.group(3)
    return out


def dep_ok(ans, kind, slot, want):
    """vk_shader.c dep_ok: one dependency against the answers, a missing answer the default"""
    if kind not in LIMIT:
        return False
    have = ans[kind].get(slot, DEFAULT[kind]) if 0 <= slot < LIMIT[kind] else DEFAULT[kind]
    if kind == 'tex' and want in ('*', '*_depth'):
        return have.endswith('_depth') == (want == '*_depth')
    return have == want


def deps_match(deps, ans):
    d = parse_flat(deps)
    if d is None:
        return False
    return all(dep_ok(ans, kind, slot, want) for kind, slots in d.items() for slot, want in slots.items())


def choose(rows, ans):
    """the variant the runtime loads for these answers: the first row whose dependencies all match"""
    for r in rows:
        var, _, deps = r.partition('\t')
        if deps_match(deps, ans):
            return var
    return None


def vv_rows(key):
    vv = SEED / f'{key}.vv'
    return [r for r in vv.read_text().splitlines() if r] if vv.is_file() else []


def check_variants(default_suffix):
    rows = json.loads((PLAN / 'rows.json').read_text())
    res = dict(rows=len(rows), missing=[], unlisted=[], not_chosen=[], default_lost=[], same=0, other=[], vv_rows=Counter())
    none = parse_flat('')
    for variant, flat, sha in rows:
        spv = SEED / f'{variant}.spv'
        vr = vv_rows(variant[:64])
        res['vv_rows'][len(vr)] += 1
        if not spv.is_file():
            res['missing'].append(variant); continue
        if not any(r.split('\t', 1)[0] == variant for r in vr):
            res['unlisted'].append(variant)
        ans = parse_flat(flat)
        if ans is None or choose(vr, ans) != variant:
            res['not_chosen'].append(variant)
        dflt = f'{variant[:64]}-{default_suffix}'
        if (SEED / f'{dflt}.spv').is_file() and choose(vr, none) != dflt:
            res['default_lost'].append(variant)
        h = hashlib.sha1(spv.read_bytes()).hexdigest()
        if sha:
            if h == sha:
                res['same'] += 1
            else:
                res['other'].append(variant)
        res.setdefault('sha1', {})[variant] = h
    res['vv_rows'] = {str(k): v for k, v in sorted(res['vv_rows'].items())}
    print(json.dumps(res))
    return 0


def gbuffer(default_suffix):
    keys, sets, ps, any2 = [], Counter(), 0, 0
    for vv in sorted(SEED.glob('*.vv')):
        key = vv.stem
        if not KEY.match(key):
            continue
        rows = [r for r in vv.read_text().splitlines() if r]
        row = next((r for r in rows if r.split('\t', 1)[0] == f'{key}-{default_suffix}'), None)
        vk = SEED / f'{key}-{default_suffix}.vk'
        if row is None or not vk.is_file() or 'stage 1' not in vk.read_text().splitlines()[:3]:
            continue
        ps += 1
        d = parse_flat(row.partition('\t')[2]) or {}
        fout = sorted((d.get('fout') or {}))
        any2 += 2 in fout
        if 2 in fout and len(fout) >= 3:
            keys.append(key); sets[','.join(map(str, fout))] += 1
    print(json.dumps(dict(keys=keys, fout_sets=dict(sets.most_common()), pixel_shaders=ps, fout2_any=any2)))
    return 0


# ---------------------------------------------------------------- the capability fix (before spirv-val)

# SPIR-V image formats that need the StorageImageExtendedFormats capability (SPIR-V spec, Image Format: everything but
# Unknown and the 13 formats of Shader; R64ui / R64i need Int64ImageEXT and are left to spirv-val)
EXT_FORMATS = set(range(6, 21)) | set(range(25, 30)) | set(range(34, 40))
STORAGE_IMAGE_EXTENDED_FORMATS = 49


def capfix_one(path):
    """The translator (Ryujinx 1.3.2 Declarations.cs:314 GetImageFormat) declares a storage image of an extended format
    (Kirby: Rg32ui, R32G32Uint) without OpCapability StorageImageExtendedFormats, which spirv-val refuses ('Operand 8 of
    TypeImage requires one of these capabilities: StorageImageExtendedFormats') and a driver may too. The Maleoon reports
    shaderStorageImageExtendedFormats, which nvn_vk.c enables with every supported feature (VkDeviceCreateInfo pNext f2):
    the capability is added after the module's last OpCapability. -> True when the module was changed"""
    b = path.read_bytes()
    if len(b) < 20 or len(b) % 4 or b[:4] != b'\x03\x02\x23\x07':
        return False
    w = list(struct.unpack(f'<{len(b) // 4}I', b))
    i, last_cap, have, need = 5, None, False, False
    while i < len(w):
        op, n = w[i] & 0xffff, w[i] >> 16
        if n == 0 or i + n > len(w):
            return False
        if op == CAP:
            last_cap = i
            have |= w[i + 1] == STORAGE_IMAGE_EXTENDED_FORMATS
        elif op == 25 and n >= 9 and w[i + 8] in EXT_FORMATS:   # OpTypeImage: its Image Format operand
            need = True
        elif op == FUNCTION:
            break
        i += n
    if have or not need or last_cap is None:
        return False
    at = last_cap + (w[last_cap] >> 16)
    w[at:at] = [(2 << 16) | CAP, STORAGE_IMAGE_EXTENDED_FORMATS]
    tmp = path.with_suffix('.capfix')
    tmp.write_bytes(struct.pack(f'<{len(w)}I', *w)); os.replace(tmp, path)
    return True


def capfix(listing):
    """capfix_one on the modules of a list (one .spv name a line) or, with '-', on every module of the seed"""
    if listing == '-':
        names = sorted(p.name for p in SEED.glob('*.spv'))
    else:
        names = [l.strip() for l in Path(listing).read_text().splitlines() if l.strip().endswith('.spv')]
    fixed = [n for n in names if (SEED / n).is_file() and capfix_one(SEED / n)]
    print(json.dumps(dict(modules=len(names), storage_image_extended_formats=len(fixed), fixed=[n[:-4] for n in fixed])))
    return 0


def prune_rows():
    """after spirv-val on the whole seed: a .vv row whose module spirv_val_par.sh moved to invalid-<version> goes (a .vv left
    empty goes too), so that the pack lists only what it holds (seed_check_ksa.py) -> stdout JSON"""
    out = dict(rows_removed=[], vv_removed=[])
    for vv in sorted(SEED.glob('*.vv')):
        rows = [r for r in vv.read_text().splitlines() if r]
        keep = [r for r in rows if (SEED / f'{r.split(chr(9), 1)[0]}.spv').is_file() and (SEED / f'{r.split(chr(9), 1)[0]}.vk').is_file()]
        if keep == rows:
            continue
        out['rows_removed'] += [r.split('\t', 1)[0] for r in rows if r not in keep]
        if keep:
            vv.write_text('\n'.join(keep) + '\n')
        else:
            vv.unlink(); out['vv_removed'].append(vv.stem)
    print(json.dumps(out))
    return 0


# ---------------------------------------------------------------- the audits

CAP, DECORATE, MEMBER_DECORATE, ENTRY, FUNCTION, BUILTIN = 17, 71, 72, 15, 54, 11
BI = dict(layer=9, viewport_index=10, base_vertex=4424, base_instance=4425, draw_index=4426)


def spv_facts(path):
    """(capabilities, execution model, builtins decorated, size, 64-bit types) of one module, read up to its first
    function. The 64-bit types: vk_shader.c drops a Float64 capability no OpTypeFloat 64 needs (Maleoon has no shaderFloat64)"""
    b = path.read_bytes()
    if len(b) < 20 or len(b) % 4 or b[:4] != b'\x03\x02\x23\x07':
        return None
    w = struct.unpack(f'<{len(b) // 4}I', b)
    caps, model, builtins, wide = set(), None, set(), set()
    i = 5
    while i < len(w):
        op, n = w[i] & 0xffff, w[i] >> 16
        if n == 0:
            break
        if op == CAP:
            caps.add(w[i + 1])
        elif op == ENTRY and model is None:
            model = w[i + 1]
        elif op == DECORATE and n >= 4 and w[i + 2] == BUILTIN:
            builtins.add(w[i + 3])
        elif op == MEMBER_DECORATE and n >= 5 and w[i + 3] == BUILTIN:
            builtins.add(w[i + 4])
        elif op in (21, 22) and n >= 3 and w[i + 2] == 64:   # OpTypeInt / OpTypeFloat 64
            wide.add('int64' if op == 21 else 'float64')
        elif op == FUNCTION:
            break
        i += n
    return sorted(caps), model, sorted(builtins), len(b), sorted(wide)


def vk_facts(path):
    """(stage, [b records as int lists], depth) of one .vk"""
    stage, binds, depth = None, [], 0
    for line in path.read_text(errors='replace').splitlines():
        if line.startswith('stage '):
            stage = int(line[6:])
        elif line.startswith('depth '):
            depth = int(line[6:] or 0)
        elif line.startswith('b '):
            try:
                binds.append([int(x) for x in line[2:].split()])
            except ValueError:
                binds.append(None)
    return stage, binds, depth


def one(stem):
    s = spv_facts(SEED / f'{stem}.spv')
    v = vk_facts(SEED / f'{stem}.vk') if (SEED / f'{stem}.vk').is_file() else (None, [], 0)
    return stem, s, v


def audit(jobs):
    from multiprocessing import Pool
    stems = sorted(p.stem for p in SEED.glob('*.spv'))
    with Pool(jobs) as pool:
        facts = pool.map(one, stems, chunksize=64)
    by_stage, caps, caps_stage, kinds = Counter(), Counter(), {}, Counter()
    hit = {k: [] for k in ('vs_layer', 'vs_viewport_index', 'base_vertex', 'base_instance', 'draw_index', 'vs_storage_writes',
                           'vs_image_stores', 'kind0', 'not_spirv', 'no_vk', 'bad_b', 'frag_depth', 'int64_types', 'float64_types')}
    kind0_dtype, spv_bytes = Counter(), 0
    for stem, s, (stage, binds, depth) in facts:
        if s is None:
            hit['not_spirv'].append(stem); continue
        cs, model, builtins, size, wide = s
        spv_bytes += size
        st = {0: 'vs', 1: 'ps', 5: 'cs'}.get(stage, str(stage))
        if stage is None:
            hit['no_vk'].append(stem)
        by_stage[st] += 1
        for c in cs:
            caps[c] += 1
            caps_stage.setdefault(str(c), Counter())[st] += 1
        if model == 0 and BI['layer'] in builtins:
            hit['vs_layer'].append(stem)
        if model == 0 and BI['viewport_index'] in builtins:
            hit['vs_viewport_index'].append(stem)
        for k in ('base_vertex', 'base_instance', 'draw_index'):
            if BI[k] in builtins:
                hit[k].append(stem)
        if depth:
            hit['frag_depth'].append(stem)
        for t in wide:
            hit[f'{t}_types'].append(stem)
        for b in binds:
            if b is None or len(b) < 10:
                hit['bad_b'].append(stem); continue
            binding, count, dtype, kind, reg, sreg, off, rw = b[:8]
            kinds[f'{st}:{kind}'] += 1
            if kind == 0:
                hit['kind0'].append(f'{stem}:{binding}'); kind0_dtype[dtype] += 1
            if stage == 0 and dtype == 7 and rw:
                hit['vs_storage_writes'].append(stem)
            if stage == 0 and dtype in (3, 5):
                hit['vs_image_stores'].append(stem)
    val = WORK / 'seed' / 'spirv-val.txt'
    txq, invalid = [], 0
    if val.is_file():
        for line in val.read_text(errors='replace').splitlines():
            if line.strip():
                invalid += 1
                if 'Vector access is out of bounds' in line:
                    txq.append(line.split('\t', 1)[0])
    out = dict(modules=len(facts), by_stage=dict(sorted(by_stage.items())), spv_bytes=spv_bytes,
               capabilities={str(k): v for k, v in sorted(caps.items())},
               capabilities_by_stage={k: dict(sorted(v.items())) for k, v in sorted(caps_stage.items(), key=lambda kv: int(kv[0]))},
               binding_kinds=dict(sorted(kinds.items())), kind0_by_dtype={str(k): v for k, v in sorted(kind0_dtype.items())},
               spirv_val_invalid=invalid, txq_out_of_bounds=dict(count=len(txq), modules=txq[:64]),
               **{k: dict(count=len(set(v)), examples=sorted(set(v))[:24]) for k, v in hit.items()})
    Path('/out').mkdir(exist_ok=True)
    (Path('/out') / 'audit-raw.json').write_text(json.dumps(out, indent=1))
    print(f'audit: {len(facts)} modules, {spv_bytes} bytes of SPIR-V')
    return 0


# ---------------------------------------------------------------- the device fill (mkw_seed_in_container.py's)

def fill_finish(listing):
    names = [l.strip()[:-len('.spv')] for l in Path(listing).read_text().splitlines() if l.strip().endswith('.spv')]
    out = {}
    for variant in sorted(set(names)):
        spv, vk, vv = SEED / f'{variant}.spv', SEED / f'{variant}.vk', SEED / f'{variant[:64]}.vv'
        rows = [r for r in vv.read_text().splitlines() if r] if vv.is_file() else []
        row = next((r for r in rows if r.split('\t', 1)[0] == variant), None)
        if not spv.is_file() or not vk.is_file():   # spirv_val_par.sh moved it to invalid-<version>
            keep = [r for r in rows if r.split('\t', 1)[0] != variant]
            if keep != rows:
                if keep:
                    vv.write_text('\n'.join(keep) + '\n')
                else:
                    vv.unlink()
            out[variant] = dict(status='invalid', deps=None, sha1=None)
        elif row is None:   # an earlier row has these answers (fill_xlate did not add one)
            spv.unlink(); vk.unlink()
            out[variant] = dict(status='shadowed', deps=None, sha1=None)
        else:
            out[variant] = dict(status='listed', deps=row.split('\t', 1)[1] if '\t' in row else '',
                                sha1=hashlib.sha1(spv.read_bytes()).hexdigest())
    print(json.dumps(out))
    return 0


def fill_begin(tag):
    """the journal before a fill translates into the seed: every touched .vv and module copied to /work/journal/<tag>/"""
    j = JOURNAL / tag
    if j.exists():
        print(f'journal {j} exists'); return 1
    j.mkdir(parents=True)
    variants = sorted({json.loads(l)['variant'] for p in sorted(PLAN.glob('chunk-*.jsonl')) for l in p.read_text().splitlines() if l.strip()})
    keys = sorted({v[:64] for v in variants})
    rec = dict(tag=tag, keys_vv=[], keys_no_vv=[], existing=[], new=[])
    for k in keys:
        vv = SEED / f'{k}.vv'
        if vv.is_file():
            shutil.copyfile(vv, j / vv.name); rec['keys_vv'].append(k)
        else:
            rec['keys_no_vv'].append(k)
    for v in variants:
        old = [p for p in (SEED / f'{v}.spv', SEED / f'{v}.vk') if p.is_file()]
        for p in old:
            shutil.copyfile(p, j / p.name)
        rec['existing' if old else 'new'].append(v)
    (j / 'journal.json').write_text(json.dumps(rec, indent=1))
    print(json.dumps({k: len(v) if isinstance(v, list) else v for k, v in rec.items()}))
    return 0


def fill_rollback(tag):
    j = JOURNAL / tag
    rec = json.loads((j / 'journal.json').read_text())
    out = dict(tag=tag, removed=0, restored=0, vv_restored=0, vv_removed=0)
    for v in rec['new']:
        for p in (SEED / f'{v}.spv', SEED / f'{v}.vk'):
            if p.is_file():
                p.unlink(); out['removed'] += 1
    for v in rec['existing']:
        for name in (f'{v}.spv', f'{v}.vk'):
            if (j / name).is_file():
                shutil.copyfile(j / name, SEED / name); out['restored'] += 1
            elif (SEED / name).is_file():
                (SEED / name).unlink(); out['removed'] += 1
    for k in rec['keys_vv']:
        shutil.copyfile(j / f'{k}.vv', SEED / f'{k}.vv'); out['vv_restored'] += 1
    for k in rec['keys_no_vv']:
        if (SEED / f'{k}.vv').is_file():
            (SEED / f'{k}.vv').unlink(); out['vv_removed'] += 1
    (j / 'journal.json').rename(j / 'rolled-back.json')
    print(json.dumps(out))
    return 0


def fill_commit(tag):
    shutil.rmtree(JOURNAL / tag, ignore_errors=True)
    print(json.dumps(dict(tag=tag, committed=True)))
    return 0


def stats():
    out = {}
    for d in sorted((WORK / 'seed').iterdir()):
        if d.is_dir():
            c = {}
            for p in d.iterdir():
                e = c.setdefault(p.suffix or p.name, [0, 0]); e[0] += 1; e[1] += p.stat().st_size
            out[d.name] = c
    print(json.dumps(out))
    return 0


def main(argv):
    if argv[:1] == ['work'] and len(argv) == 2:
        return work(int(argv[1]))
    if argv[:1] == ['collect'] and len(argv) == 2:
        return collect(argv[1])
    if argv[:1] == ['check-variants'] and len(argv) == 2:
        return check_variants(argv[1])
    if argv[:1] == ['gbuffer'] and len(argv) == 2:
        return gbuffer(argv[1])
    if argv[:1] == ['audit'] and len(argv) == 2:
        return audit(int(argv[1]))
    if argv == ['stats']:
        return stats()
    if argv[:1] == ['capfix'] and len(argv) == 2:
        return capfix(argv[1])
    if argv == ['prune-rows']:
        return prune_rows()
    if argv[:1] == ['fill-finish'] and len(argv) == 2:
        return fill_finish(argv[1])
    if argv[:1] == ['fill-begin'] and len(argv) == 2:
        return fill_begin(argv[1])
    if argv[:1] == ['fill-rollback'] and len(argv) == 2:
        return fill_rollback(argv[1])
    if argv[:1] == ['fill-commit'] and len(argv) == 2:
        return fill_commit(argv[1])
    print(__doc__); return 2


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]) or 0)
