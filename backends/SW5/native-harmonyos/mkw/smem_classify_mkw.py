"""Offline shared-memory classification of NVN2 compute kernels (docs/design/P2-spill.md 5.3.4): which kernels whose
Workgroup storage is over --min bytes become private arrays (P), only get their declaration trimmed (S), or keep their
shared memory in the spill buffer (B), and why. Input: the modules as the seed build translated them WITHOUT the spill
(smem_max 0, or the translator before the spill) and after the SSA pass (tools/spirv_opt_seed.sh), each with its .vk:
smem_private.py needs exactly one Workgroup variable, so the classification must not see spilled modules.

Analyses (5.3.4's table; M3/M4 are P6's):
  M1  the word range of every access into the main shared array, by interval evaluation of its index: constants,
      gl_LocalInvocationID / LocalInvocationIndex by the workgroup size, + - *, shifts and divisions by constants, And
      with a constant, UMod, min / max / clamp (GLSL.std.450), Select, Phi, Function / Private variables through their
      stores and call arguments. WorkgroupId, buffer loads, shared loads and loop-carried values are unbounded (no loop
      trip-count analysis in this version: none of MKW's 168 kernels indexes the array by a counted loop variable).
      proven = 4 * (largest word) + 4 when every access is bounded and never negative, else none.
  M2  per-thread ownership (generalised): every index as an affine form a.lid + U + K + D.(anything), U the uniform
      terms all accesses share, K a constant; proven when no two threads of the workgroup can reach the same word:
      contiguous slots (no D terms: the thread differences avoid the K differences) or interleaved ones (mod D).
      Uniformity is by data only (control dependence is not tracked): M2 is a verdict, not a licence; P still needs
      smem_private.analyse.
  M5  the translator's fixed shapes: narrow-store compare-and-swap helpers (HelperFunctionManager
      dmsh_shared_store8/16: atomics on the array), byte addresses >> 2 (the AStride scaling is inside the address).
  M6  OpControlBarrier (count, scopes, semantics), atomics on Workgroup pointers, Workgroup variables, barriers at the
      entry function's top level or not, early returns before a barrier and what the runtime's barrier rewrite does
      with the module (overlay/android/gfx/vk_shader.c spirv_barrier_safe_returns, ported: 0 nothing to do, 1/2
      rewritten, -1 nested barriers after an early return, left as is and RED "may hang this GPU"), subgroup operations
      (lavapipe's subgroup is not 32 wide: the differential test of such a kernel is partial evidence).
  M7  one row a key: class, bytes, slot, the counts above, the bindings the kernel uses (.vk kinds of the bindings the
      SPIR-V still declares, BDA, set 2, images, Float64) and the reason.
Rules (5.3.4): P when smem_private.analyse accepts the module and its slot is at most --p-max-slot (96) bytes; S when
M1 proves at most 4,096 bytes; B otherwise (smem_max 4096; shared trimmed to the proven bytes when 4 KB < proven <
declared). Every variant of a key is classified; a key whose variants disagree is B and flagged.

Plan file (--tsv; the interface of tools/ns2_request.py apply_smem_plan, docs/design/P2-spill-impl.md):
  '# smem_plan v1 ...' comment lines, then a header line, then one row a key (sorted):
  key  class  declared  proven  slot  shared  smem_max  barriers  nested  early_return  rt_barrier  subgroup  atomics
  bindings  reason
  shared / smem_max are what the request gets (S: shared = proven, smem_max 0; B: smem_max 4096, shared trimmed when
  proven; P: smem_max 0, shared as declared); '-' where a value does not apply.
--json: everything per variant, and the totals.

usage: python -B smem_classify_mkw.py <folder of .spv + .vk> [--min 4097] [--keys k48.txt] [--map shader_map.tsv]
           [--tsv smem_plan.tsv] [--json detail.json] [--p-max-slot 96]
Pure Python (3.12 on the PC, or python:3.14), no spirv-tools; no times in the output (reruns are byte-identical)."""
import argparse, json, math, sys
from itertools import product
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / 'tools' / 'mesh_selftest'))
import smem_private as sp   # noqa: E402  (parse, analyse, Refused)

PLAN_VERSION = 1
S_MAX = 4096                 # S: proven bytes at most this; B: the smem_max a B request gets
SC = dict(UniformConstant=0, Input=1, Uniform=2, Output=3, Workgroup=4, CrossWorkgroup=5, Private=6, Function=7, StorageBuffer=12,
          PhysicalStorageBuffer=5349)
SC_NAME = {v: k for k, v in SC.items()}
BUILTIN = dict(NumWorkgroups=24, WorkgroupSize=25, WorkgroupId=26, LocalInvocationId=27, GlobalInvocationId=28,
               LocalInvocationIndex=29, SubgroupSize=36, SubgroupLocalInvocationId=41)
BUILTIN_NAME = {v: k for k, v in BUILTIN.items()}
KIND = {0: 'unknown', 1: 'support', 2: 'cbuf', 3: 'c1', 4: 'drv0', 5: 'drv2', 6: 'sbuf', 7: 'sbuf_ubo', 8: 'ubo_ptr', 9: 'tex', 10: 'tbuf',
        11: 'img', 12: 'samp', 13: 'texsamp', 14: 'alpha', 15: 'push', 16: 'gmem', 17: 'gmeml', 18: 'pooltex', 19: 'poolsamp',
        20: 'poolused', 21: 'mesh_in', 22: 'mesh_vtx', 23: 'mesh_idx', 24: 'mesh_par', 25: 'spill'}   # vk_int.h RB_*
# instructions without a result id, and those with a result id but no result type (the rest: type x[1], result x[2])
NO_RESULT = {0, 2, 3, 4, 5, 6, 8, 10, 14, 15, 16, 17, 39, 56, 62, 63, 64, 71, 72, 74, 75, 99, 218, 219, 220, 221, 224, 225, 228, 246, 247,
             249, 250, 251, 252, 253, 254, 255, 256, 257, 259, 317, 330, 331, 332, 4416, 5380, 5632, 5633}
RESULT_ONLY = {7, 11, 73, 248, 322, 327} | set(range(19, 39))
ATOMICS = set(range(227, 243)) | {4417, 5614, 5615, 6035}      # OpAtomic* (227 load .. 242 xor), FAdd/FMin/FMax EXT
SUBGROUP_OPS = dict(zip(range(333, 367), ('Elect', 'All', 'Any', 'AllEqual', 'Broadcast', 'BroadcastFirst', 'Ballot', 'InverseBallot',
    'BallotBitExtract', 'BallotBitCount', 'BallotFindLSB', 'BallotFindMSB', 'Shuffle', 'ShuffleXor', 'ShuffleUp', 'ShuffleDown', 'IAdd',
    'FAdd', 'IMul', 'FMul', 'SMin', 'UMin', 'FMin', 'SMax', 'UMax', 'FMax', 'BitwiseAnd', 'BitwiseOr', 'BitwiseXor', 'LogicalAnd',
    'LogicalOr', 'LogicalXor', 'QuadBroadcast', 'QuadSwap')))
GLSL_UMIN, GLSL_SMIN, GLSL_UMAX, GLSL_SMAX, GLSL_UCLAMP, GLSL_SCLAMP = 38, 39, 41, 42, 44, 45
LIMIT = 1 << 32


def op(x):
    return x[0] & 0xffff


def result_of(x):
    o = op(x)
    if o in NO_RESULT or len(x) < 2:
        return None
    if o in RESULT_ONLY:
        return x[1]
    return x[2] if len(x) >= 3 else None


class Module:
    """The facts of one module the analyses need."""

    def __init__(self, b):
        self.head, self.ins = sp.parse(b)
        self.version = self.head[1]
        self.defs, self.where = {}, {}          # result id -> instruction, -> (its index, its function)
        self.ints, self.floats, self.ptrs, self.vars, self.consts = {}, set(), {}, {}, {}
        self.deco, self.names, self.caps = {}, {}, set()
        self.stores, self.calls, self.params = {}, {}, {}   # var -> [stored ids]; function -> [call]; param -> (function, i)
        self.local, self.entry, self.glsl, self.f64 = None, None, None, False
        fn, nparam = None, 0
        for k, x in enumerate(self.ins):
            o = op(x)
            r = result_of(x)
            if r is not None:
                self.defs[r] = x; self.where[r] = (k, fn)
            if o == 17:
                self.caps.add(x[1])
            elif o == 11 and sp_string(x[2:]) == 'GLSL.std.450':
                self.glsl = x[1]
            elif o == 15 and x[1] == 5:
                self.entry = x[2]
            elif o == 16 and x[2] == 17:
                self.local = tuple(x[3:6])
            elif o == 5:
                self.names[x[1]] = sp_string(x[2:])
            elif o == 71:
                self.deco.setdefault(x[1], {})[x[2]] = x[3] if len(x) > 3 else True
            elif o == 21:
                self.ints[x[1]] = (x[2], x[3])
            elif o == 22:
                self.floats.add(x[1])
                if x[2] == 64:
                    self.f64 = True
            elif o == 32:
                self.ptrs[x[1]] = (x[2], x[3])
            elif o == 43:
                w, s = self.ints.get(x[1], (0, 0))
                if w == 32:
                    v = x[3]
                    self.consts[x[2]] = v - (1 << 32) if s and v >= 1 << 31 else v
                elif x[1] in self.floats and len(x) == 4:
                    self.consts[x[2]] = x[3]   # a 32-bit float constant's bits (seen through bitcasts only)
            elif o == 46 and x[1] in self.ints:
                self.consts[x[2]] = 0
            elif o == 59:
                self.vars[x[2]] = (x[1], x[3], x[4] if len(x) > 4 else None, fn)
            elif o == 54:
                fn, nparam = x[2], 0
            elif o == 55:
                self.params[x[2]] = (fn, nparam); nparam += 1
            elif o == 56:
                fn = None
            elif o == 62:
                self.stores.setdefault(x[1], []).append(x[2])
            elif o == 57:   # OpFunctionCall: type, result, function, arguments
                self.calls.setdefault(x[3], []).append(x)
        wg = self.deco_ids(11, BUILTIN['WorkgroupSize'])
        if wg:   # a WorkgroupSize constant overrides LocalSize (smem_private.py a107)
            c = self.defs.get(wg[0])
            if c and op(c) == 44 and all(m in self.consts for m in c[3:6]):
                self.local = tuple(self.consts[m] for m in c[3:6])
        if self.local is None:
            self.local = (1, 1, 1)

    def deco_ids(self, deco, value=None):
        return [i for i, d in self.deco.items() if deco in d and (value is None or d[deco] == value)]

    def builtin(self, var):
        return self.deco.get(var, {}).get(11)

    def storage(self, ptr_id):
        """storage class of a pointer value (a variable, an access chain into one, a function parameter)"""
        seen = 0
        while ptr_id in self.defs and seen < 64:
            x = self.defs[ptr_id]; o = op(x); seen += 1
            if o == 59:
                return x[3]
            if o in (65, 66, 67, 70):   # access chains
                ptr_id = x[3]; continue
            if o in (124, 83):
                ptr_id = x[3]; continue
            if o == 55:
                p = self.ptrs.get(x[1])
                return p[0] if p else None
            return None
        return None

    def base_var(self, ptr_id):
        seen = 0
        while ptr_id in self.defs and seen < 64:
            x = self.defs[ptr_id]; o = op(x); seen += 1
            if o == 59:
                return ptr_id
            if o in (65, 66, 67, 70, 124, 83):
                ptr_id = x[3]; continue
            return None
        return None

    def type_size(self, t, seen=0):
        x = self.defs.get(t)
        if x is None or seen > 32:
            return 0
        o = op(x)
        if o == 20:
            return 4
        if o in (21, 22):
            return x[2] // 8
        if o in (23, 24):
            return self.type_size(x[2], seen + 1) * x[3]
        if o == 28:
            return self.type_size(x[2], seen + 1) * self.consts.get(x[3], 0)
        if o == 30:
            return sum(self.type_size(m, seen + 1) for m in x[2:])
        return 0


def sp_string(words):
    b = b''.join(w.to_bytes(4, 'little') for w in words)
    return b.split(b'\0', 1)[0].decode('utf-8', 'replace')


# ---------------------------------------------------------------- M1: interval evaluation

class Ranges:
    def __init__(self, m):
        self.m, self.memo, self.busy = m, {}, set()

    def builtin_component(self, var, c):
        b = self.m.builtin(var)
        if b == BUILTIN['LocalInvocationId'] and 0 <= c < 3:
            return (0, self.m.local[c] - 1, None)
        if b == BUILTIN['LocalInvocationIndex']:
            return (0, math.prod(self.m.local) - 1, None)
        if b == BUILTIN['SubgroupLocalInvocationId']:
            return (0, 127, None)
        if b == BUILTIN['SubgroupSize']:
            return (1, 128, None)
        return unb(BUILTIN_NAME.get(b, f'builtin {b}'))

    def stored(self, var, depth):
        """the union of the values stored to a Function / Private variable (and its initializer); for a function
        parameter, of those stored to the variables the calls pass"""
        m = self.m
        if var in m.params:
            f, i = m.params[var]
            args = [c[4 + i] for c in m.calls.get(f, []) if len(c) > 4 + i]
            if not args:
                return unb('function parameter without callers')
            return union([self.stored(a, depth + 1) for a in args])
        v = m.vars.get(var)
        if v is None:
            return unb('pointer of unknown origin')
        vals = list(m.stores.get(var, []))
        if v[2] is not None:
            vals.append(v[2])
        if not vals:
            return unb('variable never stored')
        return union([self.get(s, depth + 1) for s in vals])

    def get(self, i, depth=0):
        if i in self.memo:
            return self.memo[i]
        if i in self.busy or depth > 200:
            return unb('loop-carried value')
        self.busy.add(i)
        try:
            r = self.compute(i, depth)
        finally:
            self.busy.discard(i)
        if r[0] is not None and (r[0] < -(1 << 31) or r[1] >= LIMIT):
            r = unb('32-bit overflow')
        self.memo[i] = r
        return r

    def compute(self, i, depth):
        m = self.m
        if i in m.consts:
            v = m.consts[i]
            return (v, v, None)
        x = m.defs.get(i)
        if x is None:
            return unb('no definition')
        o = op(x)
        g = lambda j: self.get(j, depth + 1)
        if o in (124, 83, 113, 114):   # Bitcast, CopyObject, UConvert, SConvert: the bits (the translator keeps registers as
            return g(x[3])             # floats: an integer often goes int -> float -> int through bitcasts)
        if o in (128, 130):   # IAdd, ISub
            a, b = g(x[3]), g(x[4])
            if a[0] is None or b[0] is None:
                return unb_of(a, b)
            return (a[0] + b[0], a[1] + b[1], None) if o == 128 else (a[0] - b[1], a[1] - b[0], None)
        if o == 132:   # IMul
            a, b = g(x[3]), g(x[4])
            if a[0] is None or b[0] is None:
                return unb_of(a, b)
            p = [a[0] * b[0], a[0] * b[1], a[1] * b[0], a[1] * b[1]]
            return (min(p), max(p), None)
        if o in (194, 195, 196):   # ShiftRightLogical, ShiftRightArithmetic, ShiftLeftLogical by a constant
            a, s = g(x[3]), m.consts.get(x[4])
            if s is None or not 0 <= s < 32:
                return unb('shift by a variable')
            if a[0] is None:
                return a
            if o == 196:
                return (a[0] << s, a[1] << s, None)
            if o == 194 and a[0] < 0:
                return unb('logical shift of a value that may be negative')
            return (a[0] >> s, a[1] >> s, None)
        if o == 199:   # BitwiseAnd
            a, b = g(x[3]), g(x[4])
            cs = [c for c in (m.consts.get(x[3]), m.consts.get(x[4])) if c is not None and c >= 0]
            if cs:
                hi = min(cs)
                other = b if m.consts.get(x[3]) is not None and m.consts.get(x[3]) >= 0 else a
                if other[0] is not None and other[0] >= 0:
                    hi = min(hi, other[1])
                return (0, hi, None)
            if a[0] is not None and b[0] is not None and a[0] >= 0 and b[0] >= 0:
                return (0, min(a[1], b[1]), None)
            return unb_of(a, b) if a[0] is None or b[0] is None else unb('And of values that may be negative')
        if o in (197, 198):   # BitwiseOr, BitwiseXor
            a, b = g(x[3]), g(x[4])
            if a[0] is not None and b[0] is not None and a[0] >= 0 and b[0] >= 0:
                return (0, (1 << max(a[1], b[1]).bit_length()) - 1, None)
            return unb_of(a, b) if a[0] is None or b[0] is None else unb('Or of values that may be negative')
        if o in (137, 139, 140):   # UMod, SRem, SMod by a constant
            a, c = g(x[3]), m.consts.get(x[4])
            if c is None or c <= 0:
                return unb('modulo by a variable')
            if a[0] is not None and a[0] >= 0:
                return (0, min(a[1], c - 1), None)
            return (0, c - 1, None) if o in (137, 140) else (-(c - 1), c - 1, None)
        if o in (134, 135):   # UDiv, SDiv by a constant
            a, c = g(x[3]), m.consts.get(x[4])
            if c is None or c <= 0:
                return unb('division by a variable')
            if a[0] is None:
                return a
            if a[0] < 0:
                return unb('division of a value that may be negative')
            return (a[0] // c, a[1] // c, None)
        if o == 169:   # Select
            return union([g(x[4]), g(x[5])])
        if o == 245:   # Phi
            return union([g(v) for v in x[3::2]])
        if o == 12 and x[3] == m.glsl:
            n, a = x[4], [g(v) for v in x[5:]]
            if n == GLSL_UMIN and len(a) == 2:
                his = [r[1] for r in a if r[0] is not None and r[0] >= 0]
                if his:
                    lo = min(r[0] for r in a) if all(r[0] is not None and r[0] >= 0 for r in a) else 0
                    return (lo, min(his), None)
                return unb_of(*a)
            if n == GLSL_SMIN and len(a) == 2:
                if all(r[0] is not None for r in a):
                    return (min(r[0] for r in a), min(r[1] for r in a), None)
                return unb_of(*a)
            if n in (GLSL_UMAX, GLSL_SMAX) and len(a) == 2:
                if all(r[0] is not None for r in a) and (n == GLSL_SMAX or all(r[0] >= 0 for r in a)):
                    return (max(r[0] for r in a), max(r[1] for r in a), None)
                return unb_of(*a)
            if n in (GLSL_UCLAMP, GLSL_SCLAMP) and len(a) == 3:
                lo_r, hi_r = a[1], a[2]
                if hi_r[0] is not None and lo_r[0] is not None and (n == GLSL_SCLAMP or lo_r[0] >= 0):
                    return (lo_r[0], hi_r[1], None)
                return unb('clamp to a variable')
            return unb(f'GLSL.std.450 {n}')
        if o == 61:   # Load
            p = x[3]
            px = m.defs.get(p)
            if px is not None and op(px) in (65, 66) and len(px) == 5 and m.builtin(px[3]) is not None and px[4] in m.consts:
                return self.builtin_component(px[3], m.consts[px[4]])
            if p in m.vars and m.builtin(p) is not None:
                b = m.builtin(p)
                if b in (BUILTIN['LocalInvocationIndex'], BUILTIN['SubgroupLocalInvocationId'], BUILTIN['SubgroupSize']):
                    return self.builtin_component(p, 0)
                return unb(BUILTIN_NAME.get(b, f'builtin {b}'))
            sc = m.storage(p)
            if sc in (SC['Function'], SC['Private']) and (p in m.vars or p in m.params):
                return self.stored(p, depth)
            if sc in (SC['Function'], SC['Private']):
                return unb('load through a pointer into an aggregate variable')
            return unb({SC['Uniform']: 'buffer load', SC['StorageBuffer']: 'buffer load', SC['Workgroup']: 'shared-memory load',
                        SC['PhysicalStorageBuffer']: 'global-memory load', SC['UniformConstant']: 'image or constant load'}.get(sc, f'load from storage class {sc}'))
        if o == 81 and len(x) == 5:   # CompositeExtract of a builtin vector
            src = m.defs.get(x[3])
            if src is not None and op(src) == 61 and src[3] in m.vars and m.builtin(src[3]) is not None:
                return self.builtin_component(src[3], x[4])
            return unb('composite extract')
        return unb(f'op {o}')


def unb(why):
    return (None, None, frozenset([why]))


def unb_of(*rs):
    return (None, None, frozenset().union(*[r[2] for r in rs if r[0] is None and r[2]]))


def union(rs):
    if not rs:
        return unb('no value')
    if any(r[0] is None for r in rs):
        return unb_of(*rs)
    return (min(r[0] for r in rs), max(r[1] for r in rs), None)


# ---------------------------------------------------------------- M2: polynomial forms and ownership

class Poly:
    """index -> a polynomial {monomial: coefficient}, a monomial a sorted tuple of atoms (() the constant). Atoms:
    ('lid', c) gl_LocalInvocationID.c, ('wg', c) WorkgroupId.c, ('u', id) a uniform opaque value (constants, workgroup
    builtins, uniform-buffer loads at uniform indexes, by data only), ('i', id) a loop counter (Phi of a uniform start
    and itself plus a constant), ('v', id) anything else (varying)."""

    def __init__(self, m):
        self.m, self.memo, self.umemo, self.busy, self.ubusy = m, {}, {}, set(), set()

    def uniform(self, i, depth=0):
        if i in self.umemo:
            return self.umemo[i]
        if i in self.ubusy or depth > 200:
            return False
        self.ubusy.add(i)
        try:
            r = self._uniform(i, depth)
        finally:
            self.ubusy.discard(i)
        self.umemo[i] = r
        return r

    def _uniform(self, i, depth):
        m = self.m
        if i in m.consts:
            return True
        x = m.defs.get(i)
        if x is None:
            return False
        o = op(x)
        u = lambda j: self.uniform(j, depth + 1)
        if o == 61:
            p = x[3]; px = m.defs.get(p)
            var = m.base_var(p)
            if var is not None and m.builtin(var) is not None:
                return m.builtin(var) in (BUILTIN['WorkgroupId'], BUILTIN['NumWorkgroups'], BUILTIN['WorkgroupSize'])
            if var is not None and m.vars[var][1] == SC['Uniform'] and 2 in m.deco.get(m.ptrs.get(m.vars[var][0], (0, 0))[1], {}):
                # a uniform buffer (Block, not BufferBlock): uniform when every index of the chain is
                return px is None or op(px) == 59 or all(u(j) for j in px[4:])
            if var is not None and m.vars[var][1] in (SC['Function'], SC['Private']):
                vals = m.stores.get(var, [])
                return bool(vals) and all(u(s) for s in vals)
            return False
        if o in (124, 83, 113, 114, 128, 130, 132, 134, 135, 137, 139, 140, 194, 195, 196, 197, 198, 199, 169, 170, 171, 172, 173, 174, 175,
                 176, 177, 178, 179, 180, 181, 164, 165, 166, 167, 168, 81):
            ids = x[3:] if o != 81 else x[3:4]
            return all(u(j) for j in ids if j in m.defs or j in m.consts)
        if o == 245:
            return all(u(v) for v in x[3::2])
        if o == 12 and x[3] == m.glsl:
            return all(u(v) for v in x[5:])
        return False

    def get(self, i, depth=0):
        if i in self.memo:
            return self.memo[i]
        if i in self.busy or depth > 200:
            return {(('v', i),): 1}
        self.busy.add(i)
        try:
            r = self.compute(i, depth)
        finally:
            self.busy.discard(i)
        self.memo[i] = r
        return r

    def atom(self, i):
        return {(self.canon(i),): 1}

    def canon(self, i):
        """the atom of an opaque value; a load of a uniform buffer through constant indexes is named by its place, so
        two loads of the same word (uniform buffers are read-only) are one atom"""
        m = self.m
        x = m.defs.get(i)
        if x is not None and op(x) == 61:
            px = m.defs.get(x[3])
            if px is not None and op(px) in (65, 66) and all(j in m.consts for j in px[4:]):
                var = px[3]
                if var in m.vars and m.vars[var][1] == SC['Uniform'] and 2 in m.deco.get(m.ptrs.get(m.vars[var][0], (0, 0))[1], {}):
                    return ('u', f'cb{m.deco.get(var, {}).get(33, var)}' + ''.join(f'[{m.consts[j]}]' for j in px[4:]))
        return ('u' if self.uniform(i) else 'v', i)

    def counter(self, i, x):
        """a loop counter: Phi(start, itself + constant) with a uniform start"""
        m = self.m
        if len(x) != 7:
            return False
        strip = lambda e: strip(m.defs[e][3]) if e in m.defs and op(m.defs[e]) in (124, 83) else e
        for a, b in ((x[3], x[5]), (x[5], x[3])):
            d = m.defs.get(strip(b))
            if d is not None and op(d) == 128 and self.uniform(a):
                s = [strip(d[3]), strip(d[4])]
                if i in s and any(v in m.consts for v in s):
                    return True
        return False

    def compute(self, i, depth):
        m = self.m
        if i in m.consts:
            return {(): m.consts[i]}
        x = m.defs.get(i)
        if x is None:
            return self.atom(i)
        o = op(x)
        g = lambda j: self.get(j, depth + 1)
        if o in (124, 83, 113, 114):   # the bits (see Ranges)
            return g(x[3])
        if o in (128, 130):
            return padd(g(x[3]), g(x[4]), 1 if o == 128 else -1)
        if o == 132:
            r = pmul(g(x[3]), g(x[4]))
            return r if r is not None else self.atom(i)
        if o == 196 and m.consts.get(x[4]) is not None and 0 <= m.consts[x[4]] < 31:
            return pscale(g(x[3]), 1 << m.consts[x[4]])
        if o in (194, 195) and m.consts.get(x[4]) is not None and 0 < m.consts[x[4]] < 31:
            # (sum of terms) >> s on the terms when every non-constant coefficient is a multiple of 2^s (a byte address
            # >> 2; the AStride scaling is inside it): the constant is floored. Assumes the sum is not negative.
            a, d = g(x[3]), 1 << m.consts[x[4]]
            if all(mono == () or c % d == 0 for mono, c in a.items()):
                return {mono: c // d for mono, c in a.items()}
            return self.atom(i)
        if o == 245 and self.counter(i, x):
            return {(('i', i),): 1}
        if o == 61:
            p = x[3]; px = m.defs.get(p)
            if px is not None and op(px) in (65, 66) and len(px) == 5 and m.builtin(px[3]) is not None and px[4] in m.consts:
                return self.builtin_atom(px[3], m.consts[px[4]], i)
            if p in m.vars and m.builtin(p) == BUILTIN['LocalInvocationIndex']:
                lx, ly, _ = m.local
                return {(('lid', 0),): 1, (('lid', 1),): lx, (('lid', 2),): lx * ly}
            if p in m.vars and m.vars[p][1] in (SC['Function'], SC['Private']):
                vals = set(m.stores.get(p, []))
                if len(vals) == 1:
                    return g(vals.pop())
            return self.atom(i)
        if o == 81 and len(x) == 5:
            src = m.defs.get(x[3])
            if src is not None and op(src) == 61 and src[3] in m.vars and m.builtin(src[3]) is not None:
                return self.builtin_atom(src[3], x[4], i)
        return self.atom(i)

    def builtin_atom(self, var, c, i):
        b = self.m.builtin(var)
        if b == BUILTIN['LocalInvocationId']:
            return {(('lid', c),): 1}
        if b == BUILTIN['WorkgroupId']:
            return {(('wg', c),): 1}
        return self.atom(i)


def padd(a, b, sign):
    out = dict(a)
    for k, v in b.items():
        out[k] = out.get(k, 0) + sign * v
    return {k: v for k, v in out.items() if v or k == ()}


def pscale(a, c):
    return {k: v * c for k, v in a.items()}


def pmul(a, b):
    if len(a) * len(b) > 256:
        return None
    out = {}
    for ka, va in a.items():
        for kb, vb in b.items():
            k = tuple(sorted(ka + kb))
            if len(k) > 3:
                return None
            out[k] = out.get(k, 0) + va * vb
    return {k: v for k, v in out.items() if v or k == ()}


def pstr(p):
    """a polynomial for the reason text: atoms as lid.x, wg.x, u<id>, i<id>, v<id>"""
    name = lambda a: f'{a[0]}.{"xyz"[a[1]]}' if a[0] in ('lid', 'wg') else a[1] if isinstance(a[1], str) else f'{a[0]}{a[1]}'
    terms = []
    for mono, c in sorted(p.items(), key=lambda kv: (len(kv[0]), str(kv[0]))):
        if not mono:
            if c:
                terms.append(str(c))
            continue
        body = '*'.join(name(a) for a in mono)
        terms.append(body if c == 1 else f'{c}*{body}')
    return ' + '.join(terms) or '0'


def thread_split(form):
    """({lid component: coefficient polynomial}, the rest); None when a monomial has two thread atoms"""
    thread, rest = {}, {}
    for mono, c in form.items():
        lids = [a for a in mono if a[0] == 'lid']
        if not lids:
            rest[mono] = rest.get(mono, 0) + c
        elif len(lids) == 1:
            other = tuple(a for a in mono if a[0] != 'lid')
            t = thread.setdefault(lids[0][1], {})
            t[other] = t.get(other, 0) + c
        else:
            return None
    return {k: v for k, v in thread.items() if any(v.values())}, rest


def ownership(m, forms):
    """(verdict 'owned' | 'shared' | 'candidate', layout, slot bytes or None, reason). forms: the polynomial of every
    access's word index. 'candidate': per-thread runs at a uniform stride that is not a constant (P' material: it needs
    a loop-bound proof that this version does not make)."""
    lx, ly, lz = m.local
    split = [thread_split(f) for f in forms]
    if any(s is None for s in split):
        return 'shared', '-', None, 'an index with a product of thread numbers'
    strides = {tuple(sorted((c, tuple(sorted(p.items()))) for c, p in s[0].items())) for s in split}
    if len(strides) != 1:
        desc = sorted({'; '.join(f'lid.{"xyz"[c]}*({pstr(p)})' for c, p in sorted(s[0].items())) or 'none' for s in split})
        return 'shared', '-', None, 'accesses with different thread strides: ' + ' | '.join(desc[:4])
    thread = split[0][0]
    if not thread:
        return 'shared', '-', None, 'no access is indexed by the thread number'
    rests = [s[1] for s in split]
    monos = set().union(*[set(r) for r in rests]) - {()}
    common = {k for k in monos if all(a[0] in ('u', 'wg') for a in k) and len({r.get(k, 0) for r in rests}) == 1}
    rest_monos = monos - common
    if any(any(a[0] not in ('u', 'wg') for a in mono) for p in thread.values() for mono in p):
        return 'shared', '-', None, 'a thread stride that varies between threads'
    symbolic = any(mono != () for p in thread.values() for mono in p)
    K = sorted({r.get((), 0) for r in rests})
    if symbolic:
        stride = '; '.join(f'lid.{"xyz"[c]}*({pstr(p)})' for c, p in sorted(thread.items()))
        offs = sorted({pstr({k: v for k, v in r.items() if k not in common and k != ()}) for r in rests})
        counters = sum(1 for mono in rest_monos if any(a[0] == 'i' for a in mono))
        others = sum(1 for mono in rest_monos if any(a[0] == 'v' for a in mono))
        return 'candidate', 'symbolic', None, (f'per-thread runs at the uniform stride {stride}; offsets {", ".join(offs)} + [{K[0]}, {K[-1]}] '
                                               f'({counters} loop counter(s), {others} other value(s)): owned if every offset stays below the stride, '
                                               "which needs loop-bound and value-range proofs this version does not make (P' material, B in P2)")
    a = tuple(thread.get(c, {}).get((), 0) for c in range(3))
    T = [a[0] * x + a[1] * y + a[2] * z for x, y, z in product(range(lx), range(ly), range(lz))]
    if len(set(T)) != len(T):
        return 'shared', '-', None, 'two threads get the same thread term'
    D = 0
    for r in rests:
        for k in rest_monos:
            D = math.gcd(D, abs(r.get(k, 0)))
    kd = {p - q for p in K for q in K}
    ts = sorted(set(T))
    if len(ts) > 1024:
        return 'shared', '-', None, 'workgroup too large for the pairwise check'
    td = {p - q for p in ts for q in ts if p != q}
    if D == 0:
        slot = (K[-1] - K[0] + 1) * 4
        if td & kd:
            return 'shared', 'contiguous', slot, f'slots of {slot} bytes overlap between threads'
        return 'owned', 'contiguous', slot, f'a {slot}-byte slot a thread, thread stride {a} words'
    if {t % D for t in td} & {k % D for k in kd}:
        varying = sum(1 for k in rest_monos if any(at[0] == 'v' for at in k))
        return 'shared', 'interleaved', None, (f'{varying} data-dependent term(s) in the addresses; ' if varying else '') + f'threads can meet mod {D} words'
    return 'owned', 'interleaved', None, f'interleaved: thread terms never meet mod {D} words'


# ---------------------------------------------------------------- M6: barriers as the runtime sees them

def barrier_rewrite(m):
    """overlay/android/gfx/vk_shader.c spirv_barrier_safe_returns, its decision only: (result, barriers in the entry
    function, nested, early returns). 0: nothing to do, 2: the barrier hoisted in front of the early return's construct,
    1: the exit paths given the barriers, -1: nested barriers after an early return (left as is, may hang Maleoon)."""
    ins = m.ins
    fbeg = next((k for k, x in enumerate(ins) if op(x) == 54 and x[2] == m.entry), None)
    if fbeg is None:
        return 0, 0, False, 0
    fend = next(k for k in range(fbeg, len(ins)) if op(ins[k]) == 56)
    MAXB = 64
    bar, ret, stack, nested = [], [], [], False
    for k in range(fbeg, fend):
        x = ins[k]; o = op(x)
        if o == 248:
            while stack and stack[-1] == x[1]:
                stack.pop()
        if o in (247, 246):
            stack.append(x[1])
        if o == 224:
            if stack:
                nested = True
            if len(bar) < MAXB:
                bar.append(k)
            else:
                nested = True
        if o == 253 and stack:
            ret.append(k)
    early = sum(1 for r in ret if bar and r < bar[-1])
    if not early:
        return 0, len(bar), nested, 0
    if nested:
        return -1, len(bar), nested, early
    if len(bar) == 1:
        hdr, hdr_depth, st = None, -1, []
        for k in range(fbeg, ret[0]):
            x = ins[k]; o = op(x)
            if o == 248:
                while st and st[-1] == x[1]:
                    st.pop()
            if o == 247:
                hdr, hdr_depth = k, len(st)
            if o in (247, 246):
                st.append(x[1])
        ok = hdr is not None and hdr_depth == 0
        for k in range(hdr or 0, bar[0]):
            if not ok:
                break
            x = ins[k]; o = op(x)
            if o == 62 and m.storage(x[1]) != SC['Function']:
                ok = False
            if o == 99 or 227 <= o <= 242 or o in (224, 225):
                ok = False
        if ok:
            return 2, len(bar), nested, early
    return 1, len(bar), nested, early


# ---------------------------------------------------------------- one module

def classify_module(spv, vk_text, p_max_slot):
    b = spv.read_bytes()
    m = Module(b)
    head, ins = m.head, m.ins
    wg_vars = [(v, m.type_size(m.ptrs.get(info[0], (0, 0))[1])) for v, info in m.vars.items() if info[1] == SC['Workgroup']]
    declared = sum(s for _, s in wg_vars)
    main = max(wg_vars, key=lambda t: (m.names.get(t[0], '') != 'hmma_scratch', t[1]))[0] if wg_vars else None
    row = dict(module=spv.name[:-4], version=f'{m.version >> 16 & 0xff}.{m.version >> 8 & 0xff}', local='x'.join(map(str, m.local)),
               declared=declared, wg_vars=len(wg_vars), wg_var_bytes=[s for _, s in sorted(wg_vars)])
    # accesses into the main array (access chains with their pointer's uses)
    chains = [x for x in ins if op(x) in (65, 66) and len(x) >= 4 and x[3] == main]
    uses = {'load': 0, 'store': 0, 'atomic': 0, 'other': 0}
    chain_ids = {x[2] for x in chains}
    wg_atomics, cas_funcs = 0, set()
    fn = None
    for x in ins:
        o = op(x)
        if o == 54:
            fn = x[2]
        if o in ATOMICS and len(x) > 3:
            ptr = x[3] if o not in (228,) else x[1]
            if m.storage(ptr) == SC['Workgroup']:
                wg_atomics += 1
                if o in (230, 231):
                    cas_funcs.add(fn)
        if o == 61 and x[3] in chain_ids:
            uses['load'] += 1
        elif o == 62 and x[1] in chain_ids:
            uses['store'] += 1
        elif o in ATOMICS and chain_ids.intersection(x[3:4] if o != 228 else x[1:2]):
            uses['atomic'] += 1
        elif o not in (65, 66, 61, 62) and chain_ids.intersection(x[1:]):
            uses['other'] += 1
    multi = sum(1 for x in chains if len(x) != 5)
    # M1
    R, A = Ranges(m), Poly(m)
    lo = hi = None; bounded = bool(chains) and not multi; why = set()
    byte_form = 0
    for x in chains:
        if len(x) != 5:
            continue
        r = R.get(x[4])
        if r[0] is None:
            bounded = False; why |= set(r[2] or ())
        elif r[0] < 0:
            bounded = False; why.add('an index that may be negative')
        else:
            lo = r[0] if lo is None else min(lo, r[0]); hi = r[1] if hi is None else max(hi, r[1])
        d = m.defs.get(x[4])
        while d is not None and op(d) in (124, 83):
            d = m.defs.get(d[3])
        if d is not None and op(d) == 194 and m.consts.get(d[4]) == 2:
            byte_form += 1
    proven = 4 * hi + 4 if bounded and hi is not None else None
    # M2
    forms = [A.get(x[4]) for x in chains if len(x) == 5]
    owned, layout, m2_slot, m2_why = ownership(m, forms) if forms else ('shared', '-', None, 'no access')
    # P (smem_private.analyse, the prototype the --smem pass runs)
    try:
        _, _, slot, _, _ = sp.analyse(head, ins)
        p_ok, p_why = True, f'smem_private accepts it: {slot}-byte slot a thread'
    except sp.Refused as e:
        slot, p_ok, p_why = None, False, f'smem_private refuses it: {e}'
    # M6
    rt, nbar_entry, nested, early = barrier_rewrite(m)
    bars = [x for x in ins if op(x) == 224]
    sem = sorted({m.consts.get(x[3], -1) for x in bars})
    scopes = sorted({m.consts.get(x[1], -1) for x in bars})
    sub_ops = sorted({SUBGROUP_OPS[op(x)] for x in ins if op(x) in SUBGROUP_OPS})
    funcs = sum(1 for x in ins if op(x) == 54)
    callee_bars = len(bars) - nbar_entry
    cas_named = sorted(m.names.get(f, '') for f in cas_funcs)
    # M7 bindings: the .vk kinds of the bindings the SPIR-V still declares
    bound = {m.deco[v][33]: v for v in m.vars if 33 in m.deco.get(v, {}) and m.deco[v].get(34, 0) != 2}
    kinds = {}
    for line in vk_text.splitlines():
        if line.startswith('b '):
            f = [int(t) for t in line.split()[1:]]
            if f[0] in bound:
                k = KIND.get(f[3], f'kind{f[3]}') + ('(rw)' if f[3] == 6 and len(f) > 7 and f[7] else '')
                kinds[k] = kinds.get(k, 0) + 1
    images = [x for x in ins if op(x) == 25]
    row.update(
        chains=len(chains), multi_index_chains=multi, uses=uses, byte_address_indexes=byte_form,
        word_range=[lo, hi] if bounded else None, proven=proven, unbounded_by=sorted(why),
        m2=dict(owned=owned, layout=layout, slot=m2_slot, why=m2_why),
        p=dict(ok=p_ok, slot=slot, why=p_why),
        barriers=len(bars), barriers_entry=nbar_entry, barriers_in_callees=callee_bars, barrier_semantics=sem, barrier_scopes=scopes,
        barriers_nested=nested, early_returns_before_barrier=early, runtime_barrier_rewrite=rt,
        wg_atomics=wg_atomics, cas_helpers=cas_named or sorted(f'%{f}' for f in cas_funcs), subgroup_ops=sub_ops,
        functions=funcs, bindings=dict(sorted(kinds.items())), bda=5347 in m.caps, set2=any(d.get(34) == 2 for d in m.deco.values()),
        images=dict(sampled=sum(1 for x in images if x[7] == 1), storage=sum(1 for x in images if x[7] == 2)),
        float64=m.f64, float64_capability=10 in m.caps, int64=11 in m.caps,
        subgroup_capabilities=sorted(c for c in m.caps if 61 <= c <= 68 or c in (4423, 4431)))
    # the rules
    if p_ok and slot is not None and slot <= p_max_slot:
        cls, reason = 'P', p_why
        shared, smem_max = declared, 0
    elif proven is not None and proven <= S_MAX:
        cls, reason = 'S', f'M1 proves words [{lo}, {hi}]: {proven} bytes'
        shared, smem_max = proven, 0
    else:
        parts = []
        if p_ok:
            parts.append(f'P refused: slot {slot} B > {p_max_slot} B')
        else:
            parts.append(p_why.replace('smem_private refuses it: ', 'not P (') + ')')
        parts.append('not S (' + (f'proven {proven} B > {S_MAX} B' if proven is not None else 'range unbounded: ' + ', '.join(sorted(why))) + ')')
        parts.append(f'M2 {owned}: {m2_why}')
        cls, reason = 'B', '; '.join(parts)
        shared = proven if proven is not None and S_MAX < proven < declared else declared
        smem_max = S_MAX
    row.update(cls=cls, shared=shared, smem_max=smem_max, reason=reason)
    return row


def table(path):
    out = {}
    if path and Path(path).is_file():
        for line in Path(path).read_text(encoding='utf-8', errors='replace').splitlines():
            c = line.split('\t')
            if len(c) >= 5 and len(c[3]) == 16:
                out.setdefault(c[3], c[4])
    return out


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('folder', type=Path)
    ap.add_argument('--min', type=int, default=S_MAX + 1, help='classify modules with at least this many Workgroup bytes')
    ap.add_argument('--keys', type=Path, help='only these keys (one a line, 16 or 64 hex); missing ones are reported')
    ap.add_argument('--map', help='shader_map.tsv (the source column)')
    ap.add_argument('--tsv', type=Path)
    ap.add_argument('--json', type=Path)
    ap.add_argument('--p-max-slot', type=int, default=96)
    a = ap.parse_args(argv)
    want = {k.strip()[:16] for k in a.keys.read_text().split()} if a.keys else None
    src = table(a.map)
    rows, skipped = [], []
    for spv in sorted(a.folder.glob('*.spv')):
        key = spv.name.split('-')[0]
        if want is not None and key[:16] not in want:
            continue
        vk = spv.with_suffix('.vk')
        vk_text = vk.read_text(errors='replace') if vk.is_file() else ''
        if not any(l.strip() == 'stage 5' for l in vk_text.splitlines()) or any(l.startswith('mesh ') for l in vk_text.splitlines()):
            skipped.append(spv.name); continue   # not a plain compute kernel (a task / mesh kernel is the wrapper's)
        try:
            r = classify_module(spv, vk_text, a.p_max_slot)
        except sp.Refused as e:
            skipped.append(f'{spv.name}: {e}'); continue
        if r['declared'] < a.min:
            continue
        r['key'] = key; r['source'] = src.get(key[:16], '')
        rows.append(r)
    by_key = {}
    for r in rows:
        by_key.setdefault(r['key'], []).append(r)
    plan = []
    for key in sorted(by_key):
        vs = by_key[key]
        classes = {v['cls'] for v in vs}
        r = dict(vs[0])
        if len(classes) > 1:   # variants disagree: the safe class
            r.update(cls='B', smem_max=S_MAX, shared=max(v['declared'] for v in vs), reason='variants disagree (' + ', '.join(sorted(classes)) + ')')
        plan.append(r)
    missing = sorted(want - {k[:16] for k in by_key}) if want is not None else []
    dash = lambda v: '-' if v is None else str(v)
    cols = ['key', 'class', 'declared', 'proven', 'slot', 'shared', 'smem_max', 'barriers', 'nested', 'early_return', 'rt_barrier',
            'subgroup', 'atomics', 'bindings', 'reason']
    lines = [f'# smem_plan v{PLAN_VERSION} (native-harmonyos/mkw/smem_classify_mkw.py; docs/design/P2-spill.md 5.3.4): one row a 64-hex key',
             f'# P: private array (smem_max 0, then smem_private.rewrite); S: shared = proven, smem_max 0; B: smem_max {S_MAX}, shared trimmed when proven',
             '\t'.join(cols)]
    for r in plan:
        lines.append('\t'.join([r['key'], r['cls'], str(r['declared']), dash(r['proven']), dash(r['p']['slot']), str(r['shared']), str(r['smem_max']),
                                str(r['barriers']), str(int(r['barriers_nested'])), str(r['early_returns_before_barrier']), str(r['runtime_barrier_rewrite']),
                                ','.join(r['subgroup_ops']) or '-', str(r['wg_atomics']),
                                ','.join(f'{k}x{n}' if n > 1 else k for k, n in r['bindings'].items()) or '-', r['reason']]))
    count = lambda f: dict(sorted({str(k): sum(1 for r in plan if f(r) == k) for k in {f(r) for r in plan}}.items()))
    totals = dict(modules=len(rows), keys=len(plan), skipped=len(skipped), keys_missing=missing,
                  classes=count(lambda r: r['cls']), declared=count(lambda r: r['declared']), local=count(lambda r: r['local']),
                  wg_vars=count(lambda r: r['wg_vars']), with_barriers=sum(1 for r in plan if r['barriers']),
                  barriers_nested=sum(1 for r in plan if r['barriers_nested']), early_returns=sum(1 for r in plan if r['early_returns_before_barrier']),
                  runtime_barrier_rewrite=count(lambda r: r['runtime_barrier_rewrite']), wg_atomics=sum(1 for r in plan if r['wg_atomics']),
                  subgroup=sum(1 for r in plan if r['subgroup_ops']), subgroup_ops=sorted({o for r in plan for o in r['subgroup_ops']}),
                  bda=sum(1 for r in plan if r['bda']), set2=sum(1 for r in plan if r['set2']), float64=sum(1 for r in plan if r['float64']),
                  storage_images=sum(1 for r in plan if r['images']['storage']), proven=count(lambda r: r['proven']),
                  unbounded_by=count(lambda r: ', '.join(r['unbounded_by'])), m2=count(lambda r: r['m2']['owned'] + ': ' + r['m2']['why']),
                  p=count(lambda r: r['p']['why']), bindings=count(lambda r: ','.join(f'{k}x{n}' if n > 1 else k for k, n in r['bindings'].items())),
                  version=count(lambda r: r['version']), barrier_semantics=count(lambda r: ','.join(map(str, r['barrier_semantics']))),
                  sources=count(lambda r: r['source'].split('#')[0]))
    if a.tsv:
        a.tsv.write_bytes(('\n'.join(lines) + '\n').encode('utf-8'))
    if a.json:
        a.json.write_bytes(json.dumps(dict(totals=totals, keys=plan, skipped=skipped), indent=1, sort_keys=True).encode('utf-8'))
    print(json.dumps({k: v for k, v in totals.items() if k not in ('unbounded_by', 'bindings', 'p', 'm2')}, sort_keys=True))
    return 0 if not missing else 1


if __name__ == '__main__':
    sys.exit(main())
