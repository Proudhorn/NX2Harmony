"""What every Switch 2 (NVN2, arch sm86) translation entry shares (docs/design/P2-spill.md 5.3.5, 5.3.7;
docs/design/P2-spill-impl.md 4): the HarmonyOS replay's binding kinds for what the reference's reflection leaves unknown
(ns2_kinds), the shared-memory plan a request goes through before the translator (load_smem_plan, apply_smem_plan) and
the .vk "spill" line (spill_line). The seed build (mkw_seed_in_container.py -> fill_xlate_in_container.py), its
--variants pass and the device fill (fill_shaders_ohos.py -> fill_xlate_in_container.py) all come through
fill_xlate_in_container.py, so the plan is applied in that one place.

Importable in the containers (/tools, /repo/native-harmonyos/tools: beside fill_xlate_in_container.py and smem_gate.py)
and on the PC (ns2_request_test.py); it does not import the reference's vk_reflect.py, whose descriptor types it repeats
(fill_xlate_in_container.py checks they agree).

Environment (fill_xlate_in_container.py; P2-spill-impl.md 4.7):
  TOTK_SMEM_PLAN   the plan file inside the container (unset: no plan, every request as it came)
  TOTK_SMEM_MODE   seed (default) or fill: the device fill leaves a P key's request alone, so the translator's fallback
                   (TOTK_XLATE_SMEM_MAX) spills it, because that path runs no private-array pass (P2-spill.md 5.3.5)
  TOTK_XLATE_POOL_SET / _TEX / _SAMP   the bindless pools (prepare_xlate_ns2.py), as before"""
import os, re

# vk_reflect.py's descriptor types (android/vk_reflect.py: SAMPLER .. STORAGE_BUFFER)
SAMPLER, COMBINED, SAMPLED_IMAGE, STORAGE_IMAGE, UNIFORM_TEXEL, STORAGE_TEXEL, UNIFORM_BUFFER, STORAGE_BUFFER = range(8)

# overlay android/gfx/vk_int.h RB_* (the .vk "b" line's kind; keep in step). 1..14 are the reference's own (vk_reflect.py RB)
RB_SBUF = 6
RB_PUSH, RB_GMEM, RB_GMEML = 15, 16, 17
RB_POOLTEX, RB_POOLSAMP, RB_POOLUSED = 18, 19, 20
RB_MESH_IN, RB_MESH_VTX, RB_MESH_IDX, RB_MESH_PAR = 21, 22, 23, 24
RB_SPILL = 25
RB_LAST = RB_SPILL   # the runtime refuses a module with a larger kind (P2-spill.md 5.3.8)

# Storage buffers the translator reserves under the sentinel constant buffer slot 0xff (GlobalToStorage.GmemMapCbSlot): offset
# 0 the memory pool table (TryGenerateRawStorageOp), 1 its write log (GmemLogCbOffset), 2 the shared memory spill
# (SharedSpillCbOffset, P2-spill.md 5.3.6 item 5). offset -> (kind, rw). Any other offset is an error, not a guess: before
# P2 every non-zero offset was taken for the write log, which would have bound the spill to the 8 KB log (P2-spill.md 5.3.7)
SENTINEL_SLOT = 0xff
SENTINEL = {0: (RB_GMEM, 0), 1: (RB_GMEML, 1), 2: (RB_SPILL, 1)}

SPILL_ABI = 1          # the slice formula the translator and the runtime agree on (P2-spill-impl.md 4.5)
PLAN_VERSION = 1
PLAN_COLUMNS = ('key', 'class', 'declared', 'proven', 'slot', 'shared', 'smem_max', 'barriers', 'nested', 'early_return',
                'rt_barrier', 'subgroup', 'atomics', 'bindings', 'reason')
MODES = ('seed', 'fill')
KEY = re.compile(r'^[0-9a-f]{64}$')


class ReflectError(ValueError):
    """A reflection the replay would bind wrongly: the variant is refused, not written."""


class PlanError(ValueError):
    """A plan file that is not smem_plan v1 (P2-spill-impl.md 4.6)."""


def pools_from_env(env=None):
    """(set, texture pool length, sampler pool length) of the translator's bindless pools; set -1: none"""
    env = os.environ if env is None else env
    return (int(env.get('TOTK_XLATE_POOL_SET', '-1')), int(env.get('TOTK_XLATE_POOL_TEX', '32')),
            int(env.get('TOTK_XLATE_POOL_SAMP', '32')))


def ns2_kinds(r, res, pools=None):
    """Switch 2 (requests with arch sm86): the bindings vk_reflect.reflect(...) left unknown (kind 0), named with the
    HarmonyOS replay's kinds: the push constants, which NVN2 keeps in c[24] (the translator maps compute's c[0] push words
    there too, InstEmitAmpere AMapC0); the storage buffers under the sentinel slot 0xff (SENTINEL); a task or mesh kernel's
    storage buffers (c0's task / mesh tables); the bindless pools. r is changed in place; ReflectError for a sentinel buffer
    at an offset this does not know."""
    pool_set, pool_tex, pool_samp = pools_from_env() if pools is None else pools
    sbufs = sorted(res.get('sbufs') or [], key=lambda b: b['binding'])   # as the reference's vk_reflect.py indexes them
    named = set()
    for b in r['binds']:
        if b['kind']:
            continue
        m = re.match(r'^[a-z]+_c(\d+)$', b['name']); ms = re.match(r'^[a-z]+_s(\d+)$', b['name'])
        if m and int(m.group(1)) == 24 and b['dtype'] == UNIFORM_BUFFER:
            b['kind'] = RB_PUSH
        elif ms and b['dtype'] == STORAGE_BUFFER:
            i = int(ms.group(1)); sb = sbufs[i] if i < len(sbufs) else None
            if sb and sb.get('cb_slot') == SENTINEL_SLOT:
                off = sb.get('cb_offset')
                if off not in SENTINEL:
                    raise ReflectError(f'{b["name"]} (binding {b["binding"]}): a storage buffer under the sentinel slot 0xff at '
                                       f'offset {off}; known: 0 memory pool table, 1 its write log, 2 shared memory spill')
                kind, rw = SENTINEL[off]
                b.update(kind=kind, rw=rw)
            elif sb and sb.get('cb_slot') == 0 and 0x670 <= sb.get('cb_offset', 0) * 4 < 0x870 and (sb['cb_offset'] * 4 - 0x670) % 16 == 0:
                # an NVN2 task or mesh kernel translated as compute (oot/oot_mesh.py, mkw/mkw_mesh.py): the addresses of its
                # storage buffers are in c0's task table (0x670) or mesh table (0x770), 16 slots of 16 bytes (nxnative
                # dmsh_abi.h DMSH_C0_SSBO_TS / DMSH_C0_SSBO_MS). The reference's reflection knows the vertex, compute and pixel
                # tables only, so these had no kind and the replay would bind zeros. The slot, and the table's base in off:
                # the replay takes the stage from the program, and off lets the seed be audited (a task kernel reads 0x670
                # only, a mesh kernel 0x770)
                off = sb['cb_offset'] * 4; table = 0x670 if off < 0x770 else 0x770
                b.update(kind=RB_SBUF, reg=(off - table) // 16, off=table)
        # bindless pools (prepare_xlate_ns2.py, TOTK_XLATE_POOL_*): whole-pool arrays in descriptor set 2, told apart by their
        # lengths; the binding is the class (0 samplers, 1 2D, 2 2D array, 3 3D, 4 cube, 5 cube array textures)
        if pool_set >= 0 and b['count'] == pool_tex and b['dtype'] == SAMPLED_IMAGE:
            b['kind'] = RB_POOLTEX
        elif pool_set >= 0 and b['count'] == pool_samp and b['dtype'] == SAMPLER:
            b['kind'] = RB_POOLSAMP
        elif pool_set >= 0 and b['name'] == 'bindless_used':   # the usage bitmap (binding 6 of the bindless set)
            b['kind'] = RB_POOLUSED
        if b['kind']:
            named.add(b['name'])
    r['unknown'] = [u for u in r.get('unknown', []) if u.split(' ', 1)[0] not in named]


def spill_line(r, res, stage):
    """The .vk "spill <slice> <left> <abi>" line of a module the translator spilled (res.json "spill", P2-spill-impl.md 4.2:
    the key is there only when it spilled; null is taken as absent too), or ''. Checks what the runtime's loader checks
    (P2-spill.md 5.3.8) so that a module it would refuse never reaches a seed: a compute module, abi 1, a positive slice of
    whole words, and exactly one kind-RB_SPILL binding when it spilled (one writable storage buffer), none otherwise. Run
    after ns2_kinds, for every request (fill_xlate_in_container.py: a spill in a request that is not sm86 fails too)."""
    sp = res.get('spill')
    n = sum(1 for b in r['binds'] if b['kind'] == RB_SPILL)
    if sp is None:
        if n:
            raise ReflectError(f'{n} shared memory spill binding(s) but no "spill" in res.json')
        return ''
    if not isinstance(sp, dict):
        raise ReflectError(f'res.json spill {sp!r}: not an object')
    slice_, left, abi = sp.get('slice'), sp.get('left'), sp.get('abi')
    if not all(isinstance(v, int) and not isinstance(v, bool) for v in (slice_, left, abi)):
        raise ReflectError(f'res.json spill {sp!r}: slice, left, abi not integers')
    if abi != SPILL_ABI:
        raise ReflectError(f'res.json spill abi {abi}; this reflection knows abi {SPILL_ABI}')
    if slice_ <= 0 or slice_ % 4 or left < 0:
        raise ReflectError(f'res.json spill slice {slice_}, left {left}: not a positive whole-word slice and a byte count')
    if stage != 5:
        raise ReflectError(f'res.json spill on stage {stage}: only compute modules spill')
    if n != 1:
        raise ReflectError(f'res.json spill with {n} shared memory spill bindings (one expected: sentinel slot 0xff offset 2)')
    b = next(b for b in r['binds'] if b['kind'] == RB_SPILL)
    if (b['dtype'], b['count'], b['rw']) != (STORAGE_BUFFER, 1, 1):   # vk_spill.h vk_spill_line kind_bad
        raise ReflectError(f'shared memory spill binding {b["binding"]}: dtype {b["dtype"]}, count {b["count"]}, rw {b["rw"]} '
                           f'(one writable storage buffer expected)')
    return f'spill {slice_} {left} {abi}\n'


# ---------------------------------------------------------------- the shared-memory plan (smem_plan.tsv v1)

def load_smem_plan(path):
    """smem_plan v1 (mkw/smem_classify_mkw.py --tsv; P2-spill-impl.md 4.6) -> {key64: {'class', 'declared', 'shared',
    'smem_max'}}. Only key, class, shared and smem_max decide anything (declared is kept for the gate); the other columns
    are the classifier's audit. PlanError for anything that is not that format: a plan read wrong would spill the wrong
    kernels or none, silently."""
    with open(path, encoding='utf-8') as f:
        lines = f.read().splitlines()
    if not lines or not lines[0].startswith(f'# smem_plan v{PLAN_VERSION} '):
        raise PlanError(f'{path}: the first line is not "# smem_plan v{PLAN_VERSION} ..."')
    body = [l for l in lines if l and not l.startswith('#')]
    if not body or tuple(body[0].split('\t')) != PLAN_COLUMNS:
        raise PlanError(f'{path}: the header is not {" ".join(PLAN_COLUMNS)}')
    plan = {}
    for n, line in enumerate(body[1:], 2):
        c = line.split('\t')
        if len(c) != len(PLAN_COLUMNS):
            raise PlanError(f'{path}: row {n} has {len(c)} columns, not {len(PLAN_COLUMNS)}')
        row = dict(zip(PLAN_COLUMNS, c))
        key, cls = row['key'], row['class']
        if not KEY.match(key):
            raise PlanError(f'{path}: row {n}: key {key!r} is not 64 lowercase hex digits')
        if key in plan:
            raise PlanError(f'{path}: row {n}: key {key[:16]} twice')
        try:
            declared, shared, smem_max = int(row['declared']), int(row['shared']), int(row['smem_max'])
        except ValueError:
            raise PlanError(f'{path}: row {n} ({key[:16]}): declared / shared / smem_max not integers') from None
        ok = {'P': smem_max == 0 and shared > 0, 'S': smem_max == 0 and 0 < shared <= declared,
              'B': smem_max > 0 and 0 < shared <= declared}.get(cls)
        if ok is None:
            raise PlanError(f'{path}: row {n} ({key[:16]}): class {cls!r} (P, S or B)')
        if not ok:
            raise PlanError(f'{path}: row {n} ({key[:16]}): class {cls} with declared {declared}, shared {shared}, smem_max {smem_max}')
        plan[key] = {'class': cls, 'declared': declared, 'shared': shared, 'smem_max': smem_max}
    return plan


def apply_smem_plan(rq, plan, mode='seed'):
    """A translation request through the plan, in place (P2-spill.md 5.3.4 step 4, 5.3.5). Only compute requests that are
    not task / mesh kernels (no stage_memory: those keep their stage memory in Workgroup storage) and whose key
    (variant[:64]) the plan has:
      S  shared = the plan's (the proven bytes), smem_max 0
      B  smem_max = the plan's (4096), shared = the plan's (trimmed when proven)
      P  seed: smem_max 0 (the private-array pass runs on the module later); fill: left alone, so the translator's
         fallback (TOTK_XLATE_SMEM_MAX) spills it as B (correct, not the fastest; the next seed build makes it P)
    -> the class applied ('S', 'B', 'P'), or None when the request was left as it came (not planned, or P in fill mode)."""
    if mode not in MODES:
        raise PlanError(f'mode {mode!r} (seed or fill)')
    if rq.get('stage') != 'cs' or rq.get('stage_memory') is not None:
        return None
    row = plan.get(str(rq.get('variant', ''))[:64])
    if row is None:
        return None
    cls = row['class']
    if cls == 'S':
        rq['shared'] = row['shared']; rq['smem_max'] = 0
    elif cls == 'B':
        rq['shared'] = row['shared']; rq['smem_max'] = row['smem_max']
    elif mode == 'seed':   # P
        rq['smem_max'] = 0
    else:
        return None
    return cls


def plan_from_env(env=None):
    """(plan or None, mode) from TOTK_SMEM_PLAN / TOTK_SMEM_MODE; PlanError when they are wrong"""
    env = os.environ if env is None else env
    mode = env.get('TOTK_SMEM_MODE') or 'seed'
    if mode not in MODES:
        raise PlanError(f'TOTK_SMEM_MODE={mode!r} (seed or fill)')
    path = env.get('TOTK_SMEM_PLAN')
    return (load_smem_plan(path) if path else None), mode
