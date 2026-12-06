"""Container half of native-harmonyos/mkw/mkw_seed.py (python:3.14). Mounts:
  /work          the build's Docker volume (mkw-seed-work), shared by every container of the build
  /in/plan       a plan folder of mkw_seed.py (plan.json, chunk-NNNN.jsonl: one translation request a line), read-only
  /in/xlate      the translator (totk_xlate), read-only;  /in/sc  SPIRV-Cross, read-only
  /tools         native-harmonyos/tools (fill_xlate_in_container.py, ns2_request.py), read-only
  /android       the totk-android checkout (vk_reflect, prepare_shader_seed's CHAIN), read-only
  /in/smem       the shared-memory plan (smem_plan.tsv: mkw_seed.py SMEM_PLAN, TOTK_SMEM_PLAN), read-only
  /out           (some commands) a folder on the PC for small results

  work <services>      take the next chunk nobody took (mkdir under /work/claims), split its requests by shader key into
                       <services> shards and run tools/fill_xlate_in_container.py on each shard, unchanged, as a
                       subprocess (one translator each), into /work/seed/mkw917504; write /work/reports/<tag>-<chunk>.json
                       (done, failed, seconds, the requests by the plan class applied); again until no chunk is left. A
                       shard whose process fails (not a single shader's translation: that is only recorded) writes
                       /work/failed, and every container stops after its current chunk.
  collect <tag>        the reports of one plan (tag) joined -> /out/<tag>-translate.json (counts, failures by error, the
                       requests by plan class)
  check-variants       /in/plan/rows.json's variants: in the seed, their .vv row there, their module's SHA-1 -> stdout JSON
  install <dir>        copy <dir>'s .spv/.vk/.vv into the seed (the wrapped mesh kernels); refused before the SSA pass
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
import hashlib, json, os, shutil, subprocess, sys, time
from pathlib import Path

# MKW_WORK / MKW_SEED_DIR: another work root and seed folder (mkw_mesh.py: its kernels' folder on the PC, not the volume)
WORK = Path(os.environ.get('MKW_WORK') or '/work')
PLAN = Path('/in/plan')
SEED = Path(os.environ.get('MKW_SEED_DIR') or WORK / 'seed' / 'mkw917504')
CLAIMS, REPORTS, FAILED, JOURNAL = WORK / 'claims', WORK / 'reports', WORK / 'failed', WORK / 'journal'
FILL = '/tools/fill_xlate_in_container.py'
XLATE, SPIRV_CROSS = '/in/xlate/totk_xlate', '/in/sc/spirv-cross'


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
    if not (SEED / 'sb-align.txt').is_file():
        (SEED / 'sb-align.txt').write_text('256\n')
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
        done, failed, planned = [], [], {}
        for d, log, p in procs:
            p.wait(); log.close()
            f = d / 'out' / 'filled.json'
            if p.returncode or not f.is_file():
                FAILED.write_text(f'{tag}-{name} {d.name} exit {p.returncode}')
                print((d / 'log.txt').read_text(errors='replace')[-3000:], flush=True)
                say(f'{name}/{d.name}: fill_xlate_in_container.py failed ({p.returncode})')
                return 1
            r = json.loads(f.read_text())
            done += [n[:-len('.json')] for n in r['done']]
            failed += [[n[:-len('.json')], e] for n, e in r['failed']]
            for c, k in ((r.get('smem_plan') or {}).get('requests') or {}).items():
                planned[c] = planned.get(c, 0) + k
        rep = dict(tag=tag, chunk=name, seconds=round(time.monotonic() - t0, 1), requests=len(reqs),
                   done=sorted(done), failed=sorted(failed, key=lambda x: x[0]))
        if planned:
            rep['smem_plan'] = planned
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
    planned = {}
    for r in reps:
        for c, k in (r.get('smem_plan') or {}).items():
            planned[c] = planned.get(c, 0) + k
    if planned:   # the requests by the plan class fill_xlate_in_container.py applied ('-': not planned)
        out['smem_plan'] = {c: planned[c] for c in sorted(planned)}
    Path('/out').mkdir(exist_ok=True)
    (Path('/out') / f'{tag}-translate.json').write_text(json.dumps(out, indent=1))
    print(json.dumps({k: v for k, v in out.items() if k not in ('errors', 'done')}))
    return 0 if not missing and out['failed_mark'] is None else 1


def check_variants():
    rows = json.loads((PLAN / 'rows.json').read_text())
    res = dict(rows=len(rows), missing=[], unlisted=[], same=0, other=[], vv={})
    for variant, flat, sha in rows:
        spv = SEED / f'{variant}.spv'
        vv = SEED / f'{variant[:64]}.vv'
        res['vv'][variant[:64]] = vv.read_text().splitlines() if vv.is_file() else None
        if not spv.is_file():
            res['missing'].append(variant); continue
        if f'{variant}\t{flat}' not in (vv.read_text().splitlines() if vv.is_file() else []):
            res['unlisted'].append(variant)
        if sha:
            if hashlib.sha1(spv.read_bytes()).hexdigest() == sha:
                res['same'] += 1
            else:
                res['other'].append(variant)
        res.setdefault('sha1', {})[variant] = hashlib.sha1(spv.read_bytes()).hexdigest()
    print(json.dumps(res))
    return 0


def install(src):
    if not (WORK / 'seed' / '.ssa-done').is_file():
        print('refused: the SSA pass has not finished (/work/seed/.ssa-done)'); return 1
    files = sorted(p for p in Path(src).iterdir() if p.suffix in ('.spv', '.vk', '.vv'))
    for p in files:
        shutil.copyfile(p, SEED / p.name)
    print(json.dumps(dict(installed=len(files), modules=sum(1 for p in files if p.suffix == '.spv'))))
    return 0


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
        elif row is None:   # an earlier row has these answers (fill_xlate_in_container.py did not add one)
            spv.unlink(); vk.unlink()
            out[variant] = dict(status='shadowed', deps=None, sha1=None)
        else:
            out[variant] = dict(status='listed', deps=row.split('\t', 1)[1] if '\t' in row else '',
                                sha1=hashlib.sha1(spv.read_bytes()).hexdigest())
    print(json.dumps(out))
    return 0


def fill_begin(tag):
    """E3's journal before it translates into the seed (mkw_seed.py fill): the .vv of every key the plan's requests touch
    and any module of theirs already there are copied to /work/journal/<tag>/, the rest recorded as absent, so that a fill
    that fails later (translation, spirv-val / SSA, the gate, the pack) is undone by fill-rollback and the volume's seed is
    again the one packed last (P2-spill.md 5.3.5 layer 3: nothing that did not pass the gate is packed later by accident)"""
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
    """undo a fill from its journal: the new modules removed, the ones it overwrote and every touched .vv put back (a key
    without a .vv before has none again) -> stdout JSON counts"""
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
    """a fill that was packed: its journal is no longer needed"""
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
    if argv == ['check-variants']:
        return check_variants()
    if argv[:1] == ['install'] and len(argv) == 2:
        return install(argv[1])
    if argv == ['stats']:
        return stats()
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
