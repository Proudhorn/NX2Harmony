"""Container half of native-harmonyos/sw5/sw5_seed.py (python:3.14). Kirby's ksa/ksa_seed_in_container.py (mounted at /ksa,
read-only) does everything it has, on the seed folder /work/seed/sw5196608 (its KSA_SEED_DIR); this file adds what SW5's
seed needs. Mounts as Kirby's (/work the volume, /in/plan, /in/xlate, /in/sc, /tools, /android, /out) and /sw5 (this folder).

  work <services>      Kirby's work, with sw5/fill_xlate_sw5_in_container.py (the NVN1 fill plus the translator's notes by
                       class); each chunk's report also holds the notes
  collect <tag>        Kirby's collect plus the notes: totals by class, the variants with each class, examples, and for
                       every variant with an unmapped texture handle (classes tex_2d_unmapped_other, tex_2d_combined_unmapped)
                       its example note (sw5_seed.py --classify reads the handle from it)
  kind0 <suffix>       every default module's bindings of kind 0 (.vk "b" lines: binding, vk descriptor type) -> stdout JSON
  texbuf <suffix> <slots>   the default rows' texture dependencies (the slots the translator queried: TOTK_VK_DEPS=queried)
                       by stage and slot; the keys whose default row lists one of <slots> (comma-separated), with those slots
                       -> stdout JSON
  intinputs <suffix>   every default vertex module's input locations used as an integer (ksa_seed.py spirv_int_inputs, all
                       locations) -> stdout JSON {scanned, keys: {key: [locations]}}
  pairs <suffix>       the single-stage pairing count: each default pixel module's input locations (Input variables with a
                       Location, no BuiltIn) against the default vertex modules' output locations -> /out/pairs.json, stdout
  audit, gbuffer, check-variants, capfix, prune-rows, fill-finish, fill-begin, fill-rollback, fill-commit, stats: Kirby's
"""
import hashlib, json, os, shutil, struct, subprocess, sys, time
from collections import Counter, defaultdict
from pathlib import Path

os.environ.setdefault('KSA_SEED_DIR', '/work/seed/sw5196608')
sys.dont_write_bytecode = True
sys.path.insert(0, '/ksa')
import ksa_seed_in_container as K   # noqa: E402

SEED, PLAN, CLAIMS, REPORTS, FAILED = K.SEED, K.PLAN, K.CLAIMS, K.REPORTS, K.FAILED
FILL = '/sw5/fill_xlate_sw5_in_container.py'
XLATE, SPIRV_CROSS = K.XLATE, K.SPIRV_CROSS
say = K.say


def work(services):
    """Kirby's work with this folder's fill script: the notes come along in each report"""
    plan = json.loads((PLAN / 'plan.json').read_text())
    tag = plan['tag']
    for d in (CLAIMS, REPORTS, SEED):
        d.mkdir(parents=True, exist_ok=True)
    if not (SEED / 'sb-align.txt').is_file():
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
        for i, shard in enumerate(K.shards_of(reqs, services)):
            d = tmp / f's{i:02d}'
            (d / 'in').mkdir(parents=True)
            for rq in shard:
                (d / 'in' / f'{rq["variant"]}.json').write_text(json.dumps(rq))
            log = open(d / 'log.txt', 'w')
            procs.append((d, log, subprocess.Popen(['python3', FILL, str(d / 'in'), str(SEED), str(d / 'out'), XLATE, SPIRV_CROSS],
                                                   stdout=log, stderr=subprocess.STDOUT)))
        done, failed, notes = [], [], {}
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
            notes.update(r.get('notes') or {})
        rep = dict(tag=tag, chunk=name, seconds=round(time.monotonic() - t0, 1), requests=len(reqs),
                   done=sorted(done), failed=sorted(failed, key=lambda x: x[0]), notes=notes)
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
    errors, totals, variants_with, examples, unmapped = {}, Counter(), Counter(), defaultdict(list), {}
    for r in reps:
        for v, e in r['failed']:
            errors.setdefault((e or '?')[:110], []).append(v)
        for v, c in (r.get('notes') or {}).items():
            for k, n in c.items():
                if k == 'example':
                    continue
                totals[k] += n; variants_with[k] += 1
                if len(examples[k]) < 12:
                    examples[k].append([v, c.get('example')])
            if 'tex_2d_unmapped_other' in c or 'tex_2d_combined_unmapped' in c:
                unmapped[v] = c.get('example')
    out = dict(tag=tag, chunks=len(names), missing=missing, failed_mark=FAILED.read_text() if FAILED.exists() else None,
               requests=sum(r['requests'] for r in reps), translated=sum(len(r['done']) for r in reps),
               failed=sum(len(r['failed']) for r in reps), planned=plan.get('requests'),
               chunk_seconds=dict(sum=round(sum(r['seconds'] for r in reps), 1), max=max((r['seconds'] for r in reps), default=0)),
               errors={e: sorted(v) for e, v in sorted(errors.items(), key=lambda kv: (-len(kv[1]), kv[0]))},
               notes_total=dict(sorted(totals.items())), notes_variants=dict(sorted(variants_with.items())),
               notes_examples=dict(examples), unmapped_examples=dict(sorted(unmapped.items())), done=sorted(v for r in reps for v in r['done']))
    Path('/out').mkdir(exist_ok=True)
    (Path('/out') / f'{tag}-translate.json').write_text(json.dumps(out, indent=1))
    print(json.dumps({k: v for k, v in out.items() if k not in ('errors', 'done', 'notes_examples', 'unmapped_examples')}))
    return 0 if not missing and out['failed_mark'] is None else 1


def default_modules(suffix):
    """(key, stage) of every default variant on the volume, with its .vv row's deps"""
    out = []
    for vv in sorted(SEED.glob('*.vv')):
        key = vv.stem
        if not K.KEY.match(key):
            continue
        rows = [r for r in vv.read_text().splitlines() if r]
        row = next((r for r in rows if r.split('\t', 1)[0] == f'{key}-{suffix}'), None)
        vk = SEED / f'{key}-{suffix}.vk'
        if row is None or not vk.is_file():
            continue
        stage = next((int(l[6:]) for l in vk.read_text().splitlines()[:4] if l.startswith('stage ')), None)
        out.append((key, stage, row.partition('\t')[2]))
    return out


def kind0(suffix):
    """the default modules' bindings the reflection gave kind 0 (vk_reflect.py: a descriptor it could not decode; the
    runtime binds a dummy there)"""
    out = {}
    for vk in sorted(SEED.glob(f'*-{suffix}.vk')):
        hits = []
        for line in vk.read_text(errors='replace').splitlines():
            f = line.split()
            if f[:1] == ['b'] and len(f) >= 5 and f[4] == '0':
                hits.append([int(f[1]), int(f[3])])
        if hits:
            out[vk.stem] = hits
    print(json.dumps(out))
    return 0


def texbuf(suffix, slots):
    cand = {int(s) for s in slots.split(',') if s}
    keys, by_stage, sets, values = [], defaultdict(Counter), Counter(), Counter()
    for key, stage, deps in default_modules(suffix):
        d = K.parse_flat(deps) or {}
        tex = d.get('tex') or {}
        st = {0: 'vs', 1: 'ps', 5: 'cs'}.get(stage, str(stage))
        for s, v in tex.items():
            by_stage[st][s] += 1; values[f'{s}={v}'] += 1
        hit = sorted(s for s in tex if s in cand)
        if hit:
            keys.append([key, st, hit]); sets[','.join(map(str, hit))] += 1
    print(json.dumps(dict(keys=keys, slots_by_stage={k: dict(sorted(v.items())) for k, v in sorted(by_stage.items())},
                          slot_sets=dict(sets.most_common()), values=dict(values.most_common(40)))))
    return 0


def spirv_int_inputs(words):
    """ksa_seed.py spirv_int_inputs (Kirby's S6b), unchanged: the input locations whose loaded bits a module uses as an
    integer (OpBitcast to an integer type, or a float-to-int conversion)"""
    n, i = len(words), 5
    loc, builtin, var_sc, var_type, ptr, scalar, vec_of, insts = {}, set(), {}, {}, {}, {}, {}, []
    while i < n:
        wc, op = words[i] >> 16, words[i] & 0xffff
        if wc == 0:
            break
        a = words[i + 1:i + wc]
        if op == 71 and len(a) >= 2:
            if a[1] == 30 and len(a) >= 3:
                loc[a[0]] = a[2]
            elif a[1] == 11:
                builtin.add(a[0])
        elif op == 21:
            scalar[a[0]] = 'i'
        elif op == 22:
            scalar[a[0]] = 'f'
        elif op == 23:
            vec_of[a[0]] = a[1]
        elif op == 32:
            ptr[a[0]] = a[2]
        elif op == 59:
            var_sc[a[1]] = a[2]; var_type[a[1]] = a[0]
        else:
            insts.append((op, a))
        i += wc
    owner = {v: loc[v] for v, sc in var_sc.items() if sc == 1 and v in loc and v not in builtin}
    out = set()
    for op, a in insts:
        if len(a) < 3 or a[2] not in owner:
            continue
        if op in (65, 66, 61, 81, 79, 83):
            owner[a[1]] = owner[a[2]]
        elif op == 124 and scalar.get(vec_of.get(a[0], a[0])) == 'i':
            out.add(owner[a[2]])
        elif op in (109, 110):
            out.add(owner[a[2]])
    return out


def words_of(p):
    b = p.read_bytes()
    return struct.unpack(f'<{len(b) // 4}I', b) if len(b) >= 20 and len(b) % 4 == 0 and b[:4] == b'\x03\x02\x23\x07' else None


def intinputs(suffix):
    scanned, keys = 0, {}
    for key, stage, _ in default_modules(suffix):
        if stage != 0:
            continue
        w = words_of(SEED / f'{key}-{suffix}.spv')
        if w is None:
            continue
        scanned += 1
        locs = spirv_int_inputs(w)
        if locs:
            keys[key] = sorted(locs)
    print(json.dumps(dict(scanned=scanned, keys=keys)))
    return 0


def io_locations(words):
    """(model, input locations, output locations) of a module: OpVariable Input (1) / Output (3) with a Location
    decoration and no BuiltIn, read up to the first function"""
    n, i, model = len(words), 5, None
    loc, builtin, var_sc = {}, set(), {}
    while i < n:
        wc, op = words[i] >> 16, words[i] & 0xffff
        if wc == 0 or i + wc > n:
            break
        a = words[i + 1:i + wc]
        if op == 15 and model is None:
            model = a[0]
        elif op == 71 and len(a) >= 2:
            if a[1] == 30 and len(a) >= 3:
                loc[a[0]] = a[2]
            elif a[1] == 11:
                builtin.add(a[0])
        elif op == 59 and len(a) >= 3:
            var_sc[a[1]] = a[2]
        elif op == 54:
            break
        i += wc
    ins = {loc[v] for v, sc in var_sc.items() if sc == 1 and v in loc and v not in builtin}
    outs = {loc[v] for v, sc in var_sc.items() if sc == 3 and v in loc and v not in builtin}
    return model, ins, outs


def pairs(suffix):
    vs_sets, ps_sets, ps_keys = Counter(), Counter(), defaultdict(list)
    out_count = Counter()
    for key, stage, _ in default_modules(suffix):
        if stage not in (0, 1):
            continue
        w = words_of(SEED / f'{key}-{suffix}.spv')
        if w is None:
            continue
        model, ins, outs = io_locations(w)
        if stage == 0:
            vs_sets[frozenset(outs)] += 1
            for l in outs:
                out_count[l] += 1
        else:
            ps_sets[frozenset(ins)] += 1; ps_keys[frozenset(ins)].append(key)
    written = set(out_count)
    never = Counter()
    reading_unwritten, no_cover, examples_unwritten, examples_cover = 0, 0, [], []
    cover_count = {}
    for s, n in ps_sets.items():
        miss = s - written
        for l in miss:
            never[l] += n
        if miss:
            reading_unwritten += n
            if len(examples_unwritten) < 12:
                examples_unwritten.append([ps_keys[s][0][:16], sorted(s), sorted(miss)])
        covers = sum(m for vset, m in vs_sets.items() if s <= vset)
        cover_count[','.join(map(str, sorted(s)))] = covers
        if not covers:
            no_cover += n
            if len(examples_cover) < 12:
                examples_cover.append([ps_keys[s][0][:16], sorted(s), n])
    res = dict(vs=sum(vs_sets.values()), ps=sum(ps_sets.values()), vs_output_sets=len(vs_sets), ps_input_sets=len(ps_sets),
               vs_outputs_by_location={str(k): v for k, v in sorted(out_count.items())},
               ps_inputs_by_location={str(k): v for k, v in sorted(Counter(l for s, n in ps_sets.items() for l in s for _ in range(n)).items())},
               locations_never_written=sorted(never), ps_reading_unwritten=reading_unwritten, ps_without_cover=no_cover,
               unwritten_by_location={str(k): v for k, v in sorted(never.items())},
               unwritten_examples=examples_unwritten, no_cover_examples=examples_cover,
               ps_input_sets_covered_by={k: v for k, v in sorted(cover_count.items(), key=lambda kv: kv[1])[:40]})
    Path('/out').mkdir(exist_ok=True)
    (Path('/out') / 'pairs.json').write_text(json.dumps(res, indent=1))
    print(json.dumps({k: v for k, v in res.items() if not k.endswith('examples') and k != 'ps_input_sets_covered_by'}))
    return 0


def main(argv):
    if argv[:1] == ['work'] and len(argv) == 2:
        return work(int(argv[1]))
    if argv[:1] == ['collect'] and len(argv) == 2:
        return collect(argv[1])
    if argv[:1] == ['kind0'] and len(argv) == 2:
        return kind0(argv[1])
    if argv[:1] == ['texbuf'] and len(argv) == 3:
        return texbuf(argv[1], argv[2])
    if argv[:1] == ['intinputs'] and len(argv) == 2:
        return intinputs(argv[1])
    if argv[:1] == ['pairs'] and len(argv) == 2:
        return pairs(argv[1])
    return K.main(argv)


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]) or 0)
