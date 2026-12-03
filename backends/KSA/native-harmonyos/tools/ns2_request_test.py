"""Table-driven tests of ns2_request.py (docs/design/P2-spill-impl.md 5.2 B1): the sentinel slot's offsets (0, 1, 2, an
error for the rest), the other kinds ns2_kinds names, the .vk spill line and its pairing with the spill binding, the plan
file's format, and apply_smem_plan for P / S / B / a key not in the plan in both modes.
usage (PATH's Python 3.12, or python:3.14 in a container): python -B native-harmonyos/tools/ns2_request_test.py [-v]"""
import copy, os, sys, tempfile, unittest
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import ns2_request as nr   # noqa: E402

KEY_B = 'b' * 64
KEY_S = '5' * 64
KEY_P = 'f' * 64
KEY_X = 'a' * 64   # not in the plan
NOPOOLS = (-1, 32, 32)


def bind(binding, name, dtype, kind=0, count=1, rw=0):
    return dict(binding=binding, count=count, dtype=dtype, kind=kind, reg=-1, sreg=-1, off=0, rw=rw, target=1, int=0, name=name, extent=0)


def refl(*binds):
    return dict(binds=list(binds), unknown=[f'{b["name"]} (binding {b["binding"]}, type {b["dtype"]})' for b in binds if not b['kind']])


def plan_text(rows, first='# smem_plan v1 (test)', header=nr.PLAN_COLUMNS):
    out = [first, '# second comment', '\t'.join(header)]
    for key, cls, declared, shared, smem_max in rows:
        out.append('\t'.join([key, cls, str(declared), '-', '-', str(shared), str(smem_max), '0', '0', '0', '0', '-', '0', 'cbuf', 'why']))
    return '\n'.join(out) + '\n'


GOOD_ROWS = [(KEY_B, 'B', 49152, 49152, 4096), (KEY_S, 'S', 49152, 2048, 0), (KEY_P, 'P', 8192, 8192, 0)]


class Kinds(unittest.TestCase):
    # (cb_slot, cb_offset) of storage buffer cp_s0 -> (kind, rw) or the error
    SENTINEL_CASES = [
        ((0xff, 0), (nr.RB_GMEM, 0)),
        ((0xff, 1), (nr.RB_GMEML, 1)),
        ((0xff, 2), (nr.RB_SPILL, 1)),
        ((0xff, 3), nr.ReflectError),
        ((0xff, 255), nr.ReflectError),
        ((0xff, None), nr.ReflectError),
    ]

    def test_sentinel_offsets(self):
        for (slot, off), want in self.SENTINEL_CASES:
            with self.subTest(slot=slot, off=off):
                r = refl(bind(3, 'cp_s0', nr.STORAGE_BUFFER))
                sb = {'binding': 3, 'slot': 0, 'cb_slot': slot, 'flags': 0}
                if off is not None:
                    sb['cb_offset'] = off
                res = {'sbufs': [sb]}
                if isinstance(want, type):
                    with self.assertRaises(want):
                        nr.ns2_kinds(r, res, NOPOOLS)
                else:
                    nr.ns2_kinds(r, res, NOPOOLS)
                    self.assertEqual((r['binds'][0]['kind'], r['binds'][0]['rw']), want)
                    self.assertEqual(r['unknown'], [])

    def test_sbuf_index_follows_binding_order(self):
        # cp_sN is the N-th sbuf by binding (vk_reflect.py's order), not the N-th in the list
        r = refl(bind(4, 'cp_s0', nr.STORAGE_BUFFER), bind(9, 'cp_s1', nr.STORAGE_BUFFER))
        res = {'sbufs': [{'binding': 9, 'cb_slot': 0xff, 'cb_offset': 2, 'flags': 1},
                         {'binding': 4, 'cb_slot': 0xff, 'cb_offset': 0, 'flags': 0}]}
        nr.ns2_kinds(r, res, NOPOOLS)
        self.assertEqual([b['kind'] for b in r['binds']], [nr.RB_GMEM, nr.RB_SPILL])

    OTHER_CASES = [
        # (binding record, res sbufs, pools) -> (kind, reg, off)
        (bind(1, 'cp_c24', nr.UNIFORM_BUFFER), [], NOPOOLS, (nr.RB_PUSH, -1, 0)),
        (bind(1, 'cp_c23', nr.UNIFORM_BUFFER), [], NOPOOLS, (0, -1, 0)),
        (bind(1, 'cp_s0', nr.STORAGE_BUFFER), [{'binding': 1, 'cb_slot': 0, 'cb_offset': 0x680 // 4}], NOPOOLS, (nr.RB_SBUF, 1, 0x670)),
        (bind(1, 'cp_s0', nr.STORAGE_BUFFER), [{'binding': 1, 'cb_slot': 0, 'cb_offset': 0x7a0 // 4}], NOPOOLS, (nr.RB_SBUF, 3, 0x770)),
        (bind(1, 'cp_s0', nr.STORAGE_BUFFER), [{'binding': 1, 'cb_slot': 0, 'cb_offset': 0x684 // 4}], NOPOOLS, (0, -1, 0)),
        (bind(0, 'pool_t', nr.SAMPLED_IMAGE, count=33068), [], (2, 33068, 4096), (nr.RB_POOLTEX, -1, 0)),
        (bind(0, 'pool_s', nr.SAMPLER, count=4096), [], (2, 33068, 4096), (nr.RB_POOLSAMP, -1, 0)),
        (bind(6, 'bindless_used', nr.STORAGE_BUFFER), [], (2, 33068, 4096), (nr.RB_POOLUSED, -1, 0)),
        (bind(0, 'pool_t', nr.SAMPLED_IMAGE, count=33068), [], NOPOOLS, (0, -1, 0)),
        (bind(2, 'cp_c3', nr.UNIFORM_BUFFER, kind=2), [], NOPOOLS, (2, -1, 0)),   # the reference named it: untouched
    ]

    def test_other_kinds(self):
        for b, sbufs, pools, want in self.OTHER_CASES:
            with self.subTest(name=b['name'], sbufs=sbufs, pools=pools):
                r = refl(copy.deepcopy(b))
                nr.ns2_kinds(r, {'sbufs': sbufs}, pools)
                got = r['binds'][0]
                self.assertEqual((got['kind'], got['reg'], got['off']), want)
                self.assertEqual(bool(r['unknown']), want[0] == 0)

    def test_pools_from_env(self):
        self.assertEqual(nr.pools_from_env({}), (-1, 32, 32))
        self.assertEqual(nr.pools_from_env({'TOTK_XLATE_POOL_SET': '2', 'TOTK_XLATE_POOL_TEX': '33068', 'TOTK_XLATE_POOL_SAMP': '4096'}),
                         (2, 33068, 4096))


class SpillLine(unittest.TestCase):
    def spilled(self, n=1):
        return refl(*[bind(5 + i, f'cp_s{i}', nr.STORAGE_BUFFER, kind=nr.RB_SPILL, rw=1) for i in range(n)])

    CASES = [
        # (spill bindings, res spill, stage) -> line or error
        (0, None, 5, ''),
        (0, 'absent', 5, ''),
        (1, {'slice': 49152, 'left': 0, 'declared': 49152, 'smem_max': 4096, 'abi': 1}, 5, 'spill 49152 0 1\n'),
        (1, {'slice': 16384, 'left': 1024, 'declared': 17408, 'smem_max': 1, 'abi': 1}, 5, 'spill 16384 1024 1\n'),
        (1, None, 5, nr.ReflectError),                                                   # binding without the res key
        (0, {'slice': 49152, 'left': 0, 'abi': 1}, 5, nr.ReflectError),                  # res key without the binding
        (2, {'slice': 49152, 'left': 0, 'abi': 1}, 5, nr.ReflectError),                  # two spill bindings
        (1, {'slice': 49152, 'left': 0, 'abi': 2}, 5, nr.ReflectError),                  # another abi
        (1, {'slice': 49150, 'left': 0, 'abi': 1}, 5, nr.ReflectError),                  # not whole words
        (1, {'slice': 0, 'left': 0, 'abi': 1}, 5, nr.ReflectError),
        (1, {'slice': 49152, 'left': -4, 'abi': 1}, 5, nr.ReflectError),
        (1, {'slice': '49152', 'left': 0, 'abi': 1}, 5, nr.ReflectError),
        (1, {'slice': 49152, 'left': 0, 'abi': True}, 5, nr.ReflectError),
        (1, {'slice': 49152, 'left': 0, 'abi': 1}, 0, nr.ReflectError),                  # not compute
        (1, [49152, 0, 1], 5, nr.ReflectError),
    ]

    def test_cases(self):
        for n, sp, stage, want in self.CASES:
            with self.subTest(n=n, spill=sp, stage=stage):
                res = {} if sp == 'absent' else {'spill': sp}
                if isinstance(want, type):
                    with self.assertRaises(want):
                        nr.spill_line(self.spilled(n), res, stage)
                else:
                    self.assertEqual(nr.spill_line(self.spilled(n), res, stage), want)

    def test_binding_shape(self):
        # the runtime refuses a kind-25 binding that is not one writable storage buffer (vk_spill.h kind_bad): so does the fill
        res = {'spill': {'slice': 49152, 'left': 0, 'declared': 49152, 'smem_max': 4096, 'abi': 1}}
        for dtype, count, rw in ((nr.UNIFORM_BUFFER, 1, 1), (nr.STORAGE_BUFFER, 2, 1), (nr.STORAGE_BUFFER, 1, 0)):
            with self.subTest(dtype=dtype, count=count, rw=rw):
                with self.assertRaises(nr.ReflectError):
                    nr.spill_line(refl(bind(5, 'cp_s0', dtype, kind=nr.RB_SPILL, count=count, rw=rw)), res, 5)

    def test_with_ns2_kinds(self):
        # the translator's spill buffer as res.json lists it (P2-spill-impl.md 4.2) through both steps
        r = refl(bind(0, 'cp_c0', nr.UNIFORM_BUFFER, kind=4), bind(7, 'cp_s1', nr.STORAGE_BUFFER), bind(6, 'cp_s0', nr.STORAGE_BUFFER))
        res = {'sbufs': [{'binding': 6, 'slot': 0, 'cb_slot': 0, 'cb_offset': 0x310 // 4, 'flags': 1},
                         {'binding': 7, 'slot': 1, 'cb_slot': 255, 'cb_offset': 2, 'flags': 1}],
               'spill': {'slice': 49152, 'left': 0, 'declared': 49152, 'smem_max': 4096, 'abi': 1}}
        nr.ns2_kinds(r, res, NOPOOLS)
        self.assertEqual([(b['name'], b['kind'], b['rw']) for b in r['binds']], [('cp_c0', 4, 0), ('cp_s1', nr.RB_SPILL, 1), ('cp_s0', 0, 0)])
        self.assertEqual(nr.spill_line(r, res, 5), 'spill 49152 0 1\n')


class Plan(unittest.TestCase):
    def write(self, text):
        f = tempfile.NamedTemporaryFile('w', suffix='.tsv', delete=False, encoding='utf-8', newline='\n')
        f.write(text); f.close()
        self.addCleanup(os.unlink, f.name)
        return f.name

    def test_load(self):
        plan = nr.load_smem_plan(self.write(plan_text(GOOD_ROWS)))
        self.assertEqual(plan, {KEY_B: dict(declared=49152, shared=49152, smem_max=4096, **{'class': 'B'}),
                                KEY_S: dict(declared=49152, shared=2048, smem_max=0, **{'class': 'S'}),
                                KEY_P: dict(declared=8192, shared=8192, smem_max=0, **{'class': 'P'})})

    BAD = [
        ('first line', plan_text(GOOD_ROWS, first='# smem_plan v2 (test)')),
        ('header', plan_text(GOOD_ROWS, header=nr.PLAN_COLUMNS[:-1])),
        ('short key', plan_text([('b' * 63, 'B', 49152, 49152, 4096)])),
        ('upper key', plan_text([('B' * 64, 'B', 49152, 49152, 4096)])),
        ('twice', plan_text([GOOD_ROWS[0], GOOD_ROWS[0]])),
        ('class', plan_text([(KEY_B, 'Q', 49152, 49152, 4096)])),
        ('B without smem_max', plan_text([(KEY_B, 'B', 49152, 49152, 0)])),
        ('S with smem_max', plan_text([(KEY_S, 'S', 49152, 2048, 4096)])),
        ('S over declared', plan_text([(KEY_S, 'S', 2048, 4096, 0)])),
        ('P with smem_max', plan_text([(KEY_P, 'P', 8192, 8192, 4096)])),
        ('not a number', plan_text([(KEY_B, 'B', 49152, '-', 4096)])),
        ('columns', plan_text(GOOD_ROWS) + 'x\ty\n'),
    ]

    def test_bad(self):
        for what, text in self.BAD:
            with self.subTest(what):
                with self.assertRaises(nr.PlanError):
                    nr.load_smem_plan(self.write(text))

    def test_frozen_plan(self):
        # the MKW plan in the repository loads: 168 keys, all B with smem_max 4096 and shared 49152
        path = Path(__file__).resolve().parents[1] / 'mkw' / 'smem_plan-mkw917504.tsv'
        if not path.is_file():
            self.skipTest(f'{path} not here')
        plan = nr.load_smem_plan(path)
        self.assertEqual(len(plan), 168)
        self.assertEqual({(r['class'], r['shared'], r['smem_max']) for r in plan.values()}, {('B', 49152, 4096)})

    def test_from_env(self):
        path = self.write(plan_text(GOOD_ROWS))
        self.assertEqual(nr.plan_from_env({}), (None, 'seed'))
        plan, mode = nr.plan_from_env({'TOTK_SMEM_PLAN': path, 'TOTK_SMEM_MODE': 'fill'})
        self.assertEqual((len(plan), mode), (3, 'fill'))
        with self.assertRaises(nr.PlanError):
            nr.plan_from_env({'TOTK_SMEM_MODE': 'device'})
        with self.assertRaises(OSError):
            nr.plan_from_env({'TOTK_SMEM_PLAN': path + '.missing'})


class Apply(unittest.TestCase):
    def setUp(self):
        self.plan = {KEY_B: {'class': 'B', 'declared': 49152, 'shared': 49152, 'smem_max': 4096},
                     KEY_S: {'class': 'S', 'declared': 49152, 'shared': 2048, 'smem_max': 0},
                     KEY_P: {'class': 'P', 'declared': 8192, 'shared': 8192, 'smem_max': 0}}

    @staticmethod
    def rq(key, **kw):
        r = dict(variant=f'{key}-b7530f698e76', stage='cs', arch='sm86', local=[64, 1, 1], shared=49152)
        r.update(kw)
        return r

    # (request, mode) -> (class returned, the request's shared / smem_max after: 'absent' when not set)
    CASES = [
        ((KEY_B, {}), 'seed', ('B', 49152, 4096)),
        ((KEY_B, {}), 'fill', ('B', 49152, 4096)),
        ((KEY_B, {'smem_max': 0}), 'seed', ('B', 49152, 4096)),          # the plan wins over a request's own value
        ((KEY_S, {}), 'seed', ('S', 2048, 0)),
        ((KEY_S, {}), 'fill', ('S', 2048, 0)),
        ((KEY_P, {'shared': 8192}), 'seed', ('P', 8192, 0)),
        ((KEY_P, {'shared': 8192}), 'fill', (None, 8192, 'absent')),       # the translator's fallback decides
        ((KEY_X, {}), 'seed', (None, 49152, 'absent')),                    # not planned: the fallback decides
        ((KEY_X, {}), 'fill', (None, 49152, 'absent')),
        ((KEY_B, {'stage': 'ps'}), 'seed', (None, 49152, 'absent')),       # not compute
        ((KEY_B, {'stage_memory': [[0, 1024]]}), 'seed', (None, 49152, 'absent')),   # a task / mesh kernel
        ((KEY_B, {'stage_memory': [[0, 1024]]}), 'fill', (None, 49152, 'absent')),
        ((KEY_B, {'stage_memory': None}), 'seed', ('B', 49152, 4096)),     # null stage memory: none
        ((KEY_S, {'shared': None}), 'seed', ('S', 2048, 0)),
    ]

    def test_cases(self):
        for (key, kw), mode, want in self.CASES:
            with self.subTest(key=key[:4], kw=kw, mode=mode):
                rq = self.rq(key, **kw)
                before = dict(rq)
                got = nr.apply_smem_plan(rq, self.plan, mode)
                self.assertEqual((got, rq.get('shared'), rq.get('smem_max', 'absent')), want)
                self.assertEqual({k: v for k, v in rq.items() if k not in ('shared', 'smem_max')},
                                 {k: v for k, v in before.items() if k not in ('shared', 'smem_max')})

    def test_untouched_requests_are_equal(self):
        for key, mode in ((KEY_X, 'seed'), (KEY_P, 'fill')):
            rq = self.rq(key); before = copy.deepcopy(rq)
            nr.apply_smem_plan(rq, self.plan, mode)
            self.assertEqual(rq, before)

    def test_bad_mode(self):
        with self.assertRaises(nr.PlanError):
            nr.apply_smem_plan(self.rq(KEY_B), self.plan, 'device')


if __name__ == '__main__':
    unittest.main()
