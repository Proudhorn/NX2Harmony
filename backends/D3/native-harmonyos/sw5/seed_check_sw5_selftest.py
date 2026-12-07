"""Reverse controls for seed_check_sw5.py (review of track p3): the built seed (its seed.vkpack hard-linked, nothing copied
out of the pack) checked as it is, then with one protection removed at a time; every break must give a finding. The
breaks are in copies of what the check reads beside the pack: seed-report.json (the switches, the translator), the
image-table list (sw5196608-img-handle-cs.tsv) and the failures list.

usage: python -B native-harmonyos/sw5/seed_check_sw5_selftest.py [<build>]     (default <prep>/seed-build)
       the work folder is <build>/../p3/seedcheck-controls (same drive: hard links); exit 0: every control as expected"""
import sys
sys.dont_write_bytecode = True
import json, os, shutil, subprocess   # noqa: E402
from pathlib import Path   # noqa: E402

HERE = Path(__file__).resolve().parent
VERSION = 'sw5196608'
PREP = Path(os.environ['SW5_PREP']) if os.environ.get('SW5_PREP') else HERE.parents[1] / 'prepared' / 'sw5'


def rows(p):
    return [l for l in p.read_text(encoding='utf-8').splitlines() if l and not l.startswith('#')]


def main():
    build = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else PREP / 'seed-build'
    work = build.parent / 'p3' / 'seedcheck-controls'
    shutil.rmtree(work, ignore_errors=True)
    img = HERE / f'{VERSION}-img-handle-cs.tsv'
    fail = HERE / f'{VERSION}-xlate-failures.tsv'
    rep0 = json.loads((build / 'seed-report.json').read_text(encoding='utf-8'))
    img_rows, fail_rows = rows(img), rows(fail)
    k0 = [r for r in img_rows if r.split('\t')[2] == 'in-seed-kind0']
    aside = [r for r in img_rows if r.split('\t')[2] == 'set-aside']
    # a default compute variant in the pack that the list does not name (from the keys list: stage cs, not in either list)
    named = {r.split('\t')[0][:64] for r in img_rows}
    other_cs = next(l.split('\t')[0] for l in (build / 'inventory' / 'keys.tsv').read_text(encoding='utf-8').splitlines()
                    if not l.startswith('#') and l.split('\t')[1] == 'cs' and l.split('\t')[0] not in named)

    def case(name, report=True, edit_report=None, img_text=None, fail_text=None):
        b = work / name
        (b / 'shaders' / VERSION).mkdir(parents=True)
        (b / 'inventory').mkdir()
        os.link(build / 'shaders' / VERSION / 'seed.vkpack', b / 'shaders' / VERSION / 'seed.vkpack')
        shutil.copy2(build / 'shaders' / VERSION / 'sb-align.txt', b / 'shaders' / VERSION / 'sb-align.txt')
        shutil.copy2(build / 'inventory' / 'keys.tsv', b / 'inventory' / 'keys.tsv')
        if report:
            r = json.loads(json.dumps(rep0))
            if edit_report:
                edit_report(r)
            (b / 'seed-report.json').write_text(json.dumps(r, indent=1), encoding='utf-8')
        it, ft = b / 'img.tsv', b / 'failures.tsv'
        it.write_text(img_text if img_text is not None else img.read_text(encoding='utf-8'), encoding='utf-8')
        ft.write_text(fail_text if fail_text is not None else fail.read_text(encoding='utf-8'), encoding='utf-8')
        env = dict(os.environ, SW5_IMG_HANDLE_TSV=str(it), SW5_FAILURES_TSV=str(ft))
        r = subprocess.run([sys.executable, '-B', str(HERE / 'seed_check_sw5.py'), str(b / 'shaders' / VERSION)],
                           capture_output=True, text=True, errors='replace', env=env)
        out = r.stdout.splitlines()
        n = next((int(l.split()[0]) for l in out if l.endswith('finding(s)')), None)
        first = next((l.strip() for l in out[out.index(f'{n} finding(s)') + 1:]), '') if n else ''
        return r.returncode, n, first

    def drop_switch(r):
        r['identity']['xlate_env'].pop('TOTK_XLATE_COMBINED_TEX', None)

    def gates_off(r):
        for k in ('TOTK_XLATE_COMBINED_TEX', 'TOTK_XLATE_REG_OFFSET'):
            r['identity']['xlate_env'].pop(k, None)

    def other_xlate(r):
        r['identity']['translator_sha256'] = 'a728ad55' + '0' * 56
    head = [l for l in img.read_text(encoding='utf-8').splitlines() if l.startswith('#')]
    fhead = [l for l in fail.read_text(encoding='utf-8').splitlines() if l.startswith('#')]
    cases = [
        ('clean', {}, 0),
        ('no-seed-report', dict(report=False), 1),
        ('switch-combined-off', dict(edit_report=drop_switch), 1),
        ('both-switches-off', dict(edit_report=gates_off), 1),
        ('other-translator', dict(edit_report=other_xlate), 1),
        ('kind0-not-listed', dict(img_text='\n'.join(head + [r for r in img_rows if r != k0[0]]) + '\n'), 1),
        ('kind0-listed-not-there', dict(img_text='\n'.join(head + img_rows + [f'{other_cs}-b7530f698e76\tcs\tin-seed-kind0\t0\t1']) + '\n'), 1),
        ('set-aside-not-in-failures', dict(fail_text='\n'.join(fhead + [r for r in fail_rows if r.split('\t')[0] != aside[0].split('\t')[0]]) + '\n'), 1),
    ]
    bad = 0
    for name, kw, want in cases:
        code, n, first = case(name, **kw)
        ok = (code == 0 and n == 0) if want == 0 else (code == 1 and n and n > 0)
        bad += not ok
        print(f'{"ok  " if ok else "BAD "} {name}: exit {code}, {n} finding(s){"; first: " + first[:150] if first else ""}')
    shutil.rmtree(work, ignore_errors=True)
    print(f'{len(cases)} cases, {bad} unexpected')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
