"""barrier_exit.py (MKW P2 T4, docs/design/P2-spill-impl.md 9; R6): an early return in front of a workgroup barrier that
sits in branches or loops, made a live flag, so that every invocation of the workgroup reaches the SAME OpControlBarrier
as often as the others. Offline, on the seed's SPIR-V after the SSA pass (tools/spirv_opt_seed.sh); run only by the
MKW seed pipeline (mkw/mkw_seed.py check(), on the modules with a spill line).

Why: Maleoon waits at a workgroup barrier for invocations that have returned (Maxwell and Adreno count them as arrived),
and the GPU is reset (device lost). The runtime's rewrite (overlay/android/gfx/vk_shader.c spirv_barrier_safe_returns)
handles barriers at the top level of the entry function only; with a barrier in branches or loops after an early return
it gives -1, logs "barriers inside branches or loops after an early return" and, for a spilled kernel, the dispatch is
skipped (vk_spill.inc; a spilled barrier kernel runs only with this step's marker, below). Copying the barrier onto the exit path does not help on Maleoon (the OoT
archive: every invocation must reach the same instruction). Mario Kart World's 84 skinning kernels with a barrier (F1 of
P2-spill-impl.md 3) all have this form:

    gid = WorkGroupID.x * 64 + LocalInvocationID.x
    if (gid >= c3[0]) return;                      // the early return: the last workgroup of a skeleton is partly empty
    ... the bone's matrix into the spill buffer (its own 12 words) ...
    if (gid != 0) {                                // non-uniform: bone 0 never takes the loop
        if (c3[1] != 0) {                          // uniform
            parent = c6[...]
            do { barrier(); read the parent's 12 words, compute, write the bone's own 12 words } while (++i < c3[1]);
        }
    }
    ... the outputs (storage buffers) ...

so bone 0 of workgroup 0 also leaves the barrier loop to the others.

The rewrite (on the entry function; P is "this invocation does the work"):
  1. the early return becomes a branch to a new block J, and the code between the early return's selection and the
     outermost construct around the barrier (R1) becomes that selection's live arm: alive = !cond, R1 runs as before for
     live invocations only; the values R1 hands on reach J through phis (OpConstantNull from the exit edge);
  2. the selections around the barrier: one with a uniform condition (built only from constants, loads from uniform
     buffers at constant indices or the workgroup built-ins, and the barrier loop's counter) is kept, every invocation
     takes the same arm; one with a non-uniform condition is flattened: every invocation runs its arm (the other arm must
     be empty), P becomes P && cond inside it, and the merge block's phis become OpSelect(cond, arm value, header value);
  3. every block from the outermost construct to its merge: the instructions the uniform conditions need (the control
     slice) stay unguarded at the top of the block, everything else runs under 'if (P)' (a selection of its own; values
     used after it reach the join through phis, OpConstantNull from the bypass edge); the barrier stays where it was, so
     each invocation executes it; the single-block barrier loop becomes header (phis, control, barrier) -> guarded body ->
     latch (the original conditional back edge);
  4. the code after the outermost construct to the end of the function (R2) runs under 'if (alive)'; the function's
     OpReturn moves into a new last block.
A live invocation executes the same instructions on the same values in the same order as before (only branches and
phis are added, the control slice moves up within its block, or is copied into J where R1 uses it too); a dead one
executes no load, store, call, image or atomic operation outside the control slice, so it writes nothing and reads
nothing but uniform words; and every invocation runs the barrier loop with the same, uniform, trip count. Everything
else is refused with the reason: more than one barrier, not exactly one early return (a block of a lone OpReturn behind
a top-level selection) and one return at the end (the blocks are put in regions by the control flow graph, not by their
layout: any other OpReturn ahead of the end of the barrier constructs is refused), a loop around the barrier with more
than one block or a non-uniform exit, another loop or an OpSwitch on the barrier's path, a non-empty other arm of a
selection around the barrier, an arm that leaves the barrier constructs, an OpKill / OpUnreachable / OpReturnValue in
the entry function, a pointer or image value that would have to cross a guard, an opcode it does not know.

After the rewrite the module is parsed again: vk_shader.c's analysis must find no early return (0), the function must
end in one OpReturn, and every construct around the barrier must have a uniform condition (verify_uniform_path).

transform() is what the seed gets (and what the single-module and --scan modes run): the rewrite, spirv-val, the seed's
SSA pass again (SSA_PASSES, tools/spirv_opt_seed.sh's rule: kept when it validates and is smaller), the marker
OpModuleProcessed "barrier_exit 1 rewritten" (the runtime runs a spilled barrier kernel only with a marker: vk_spill.h
vk_spill_bexit_take), spirv-val, the checks above, tools/barrier_uniform.py (written apart from this pass: no barrier
depends on a branch that may differ in a workgroup; the invocations the early return ended do no memory access), and the
SSA pass once more, which must leave it as it is (a later --check or --resume does not change the seed). A failure of
any of them refuses the module (left as it is; the runtime skips its dispatches).

usage:
  barrier_exit.py IN.spv OUT.spv          one module (exit 0 rewritten, 3 nothing to do, 2 refused with the reason)
  barrier_exit.py --scan DIR [--spill-only] [--list FILE]   what --seed would do, nothing written
  barrier_exit.py --seed DIR [--list FILE] [--spill-only] [--keep DIR] [--log FILE] [--json FILE] [--jobs N] [--require-all]
      the seed step, in place (originals to --keep, replaced there whenever a module is rewritten again). Candidates
      (a .spv with a .vk): with --spill-only every compute module with a spill line and a barrier, else also the others
      whose barrier analysis gives -1. Each one ends as
        bexit       rewritten (now, or before: its original in --keep must give this module again);
        uniform     a spilled module whose barriers barrier_uniform.py finds uniform as they are: marked "barrier_exit 1
                    uniform" (a spilled kernel with a barrier and no marker is not run; no original kept: it is the
                    module without the marker);
        refused     an early return ahead of a nested barrier the pass refuses (left as it is);
        unverified  a spilled module with a barrier barrier_uniform.py does not find uniform (left as it is);
        stale       marked by another version of the pass, or its original in --keep no longer gives it (an error);
      and the modules without a spill line with an early return ahead of a nested barrier are listed as 'other'
      (--spill-only; left as they are, the runtime logs them red). --require-all: refused and unverified are errors too
      (the whole seed's step: every spilled barrier kernel must run). Exit 0, or 1 on an error; the last line of stdout
      is the summary, --json the counts and the lists."""
import argparse
import hashlib
import json
import os
import struct
import subprocess
import sys
import tempfile
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import barrier_uniform as BU   # noqa: E402  (the independent check)


class Refused(Exception):
    pass


# ---------------------------------------------------------------- opcodes
OpUndef, OpExtInst, OpEntryPoint, OpTypeBool, OpTypeStruct, OpTypePointer = 1, 12, 15, 20, 30, 32
OpConstantTrue, OpConstantFalse, OpConstant, OpConstantComposite, OpConstantNull = 41, 42, 43, 44, 46
OpFunction, OpFunctionParameter, OpFunctionEnd, OpFunctionCall, OpVariable = 54, 55, 56, 57, 59
OpLoad, OpStore, OpAccessChain, OpInBoundsAccessChain, OpDecorate = 61, 62, 65, 66, 71
OpLogicalNot, OpLogicalAnd, OpSelect = 168, 167, 169
OpControlBarrier, OpPhi, OpLoopMerge, OpSelectionMerge, OpLabel = 224, 245, 246, 247, 248
OpBranch, OpBranchConditional, OpSwitch, OpKill, OpReturn, OpReturnValue, OpUnreachable = 249, 250, 251, 252, 253, 254, 255
TERMINATORS = {OpBranch, OpBranchConditional, OpSwitch, OpKill, OpReturn, OpReturnValue, OpUnreachable}
CONSTANTS = {OpConstantTrue, OpConstantFalse, OpConstant, OpConstantComposite, OpConstantNull, OpUndef}
UNIFORM_BLOCK, BUFFER_BLOCK, BUILTIN = 2, 3, 11
SC_UNIFORM, SC_INPUT, SC_PUSH = 2, 1, 9
WORKGROUP_BUILTINS = {24, 25, 26}           # NumWorkgroups, WorkgroupSize, WorkgroupId: the same in a whole workgroup

# Instructions of a function body: (result type, result id) first and every later word a value id
TYPED_ALL_IDS = ({80, 83, 86, 100, 103, 104, 106, 107} | set(range(109, 117)) | {124} | set(range(126, 153)) |
                 set(range(154, 161)) | set(range(164, 206)) | set(range(227, 228)) | set(range(229, 243)))
# pure: no memory access, no side effect (the control slice may only hold these, uniform loads and the loop counter)
PURE = ({80, 81, 83, 124} | set(range(126, 149)) | set(range(154, 161)) | set(range(164, 206)) | {79, 82})
IMAGE_FIXED = {87: 2, 88: 2, 89: 3, 90: 3, 91: 2, 92: 2, 93: 3, 94: 3, 95: 2, 96: 3, 97: 3, 98: 2}   # sampling, fetch, read
NO_RESULT_IDS = {OpStore: None, OpControlBarrier: None, 225: None, 228: None, 99: None}


def op(x):
    return x[0] & 0xffff


def make(opcode, *words):
    return [(len(words) + 1) << 16 | opcode, *words]


def typed(x):
    """(type, result) at x[1], x[2]"""
    o = op(x)
    return (o in TYPED_ALL_IDS or o in IMAGE_FIXED or o in (OpExtInst, OpFunctionCall, OpVariable, OpLoad, OpAccessChain,
            OpInBoundsAccessChain, 68, 79, 81, 82, OpPhi, OpUndef, OpFunctionParameter, OpFunction) or o in CONSTANTS)


def value_positions(x):
    """the word positions of x that are value ids (not labels, not literals); Refused for an instruction it does not know"""
    o, n = op(x), len(x)
    if o == OpPhi:
        return list(range(3, n, 2))
    if o in (OpLoad,):
        if n > 4 and x[4] & ~7:
            raise Refused(f'a load with memory operands {x[4]:#x}')
        return [3]
    if o == OpStore:
        if n > 3 and x[3] & ~7:
            raise Refused(f'a store with memory operands {x[3]:#x}')
        return [1, 2]
    if o in (OpAccessChain, OpInBoundsAccessChain, OpFunctionCall):
        return list(range(3, n))
    if o in (68, 81):                       # OpArrayLength, OpCompositeExtract: one id, then literals
        return [3]
    if o in (79, 82):                       # OpVectorShuffle, OpCompositeInsert: two ids, then literals
        return [3, 4]
    if o == OpExtInst:
        return [3] + list(range(5, n))
    if o == OpVariable:
        return list(range(4, n))
    if o in IMAGE_FIXED:
        k = 3 + IMAGE_FIXED[o]
        return list(range(3, k)) + list(range(k + 1, n))
    if o == 99:                             # OpImageWrite: image, coordinate, texel, [operands]
        return [1, 2, 3] + list(range(5, n))
    if o in TYPED_ALL_IDS:
        return list(range(3, n))
    if o == OpControlBarrier:
        return [1, 2, 3]
    if o == 225:                            # OpMemoryBarrier
        return [1, 2]
    if o == 228:                            # OpAtomicStore
        return [1, 2, 3, 4]
    if o == OpBranchConditional:
        return [1]
    if o == OpReturnValue:
        return [1]
    if o in (OpBranch, OpReturn, OpSelectionMerge, OpLoopMerge, OpLabel, OpKill, OpUnreachable, OpUndef):
        return []
    raise Refused(f'opcode {o} in the entry function')


def label_positions(x):
    o = op(x)
    if o == OpPhi:
        return list(range(4, len(x), 2))
    if o == OpBranch:
        return [1]
    if o == OpBranchConditional:
        return [2, 3]
    if o == OpSelectionMerge:
        return [1]
    if o == OpLoopMerge:
        return [1, 2]
    return []


def side_effects(x):
    """an instruction that writes memory, or may"""
    o = op(x)
    return o in (OpStore, OpFunctionCall, 99, 225, OpControlBarrier) or 227 <= o <= 242


# ---------------------------------------------------------------- parsing
def parse(b):
    n = len(b) // 4
    if len(b) % 4 or n < 5:
        raise Refused('not a SPIR-V module')
    w = list(struct.unpack(f'<{n}I', b))
    if w[0] != 0x07230203:
        raise Refused('not a SPIR-V module')
    ins, i = [], 5
    while i < n:
        ln = w[i] >> 16
        if not ln or i + ln > n:
            raise Refused('a broken instruction')
        ins.append(w[i:i + ln])
        i += ln
    return w[:5], ins


def runtime_check(b):
    """vk_shader.c spirv_barrier_safe_returns' analysis (TOTK_OHOS): 0 nothing to do (no OpReturn inside a construct
    ahead of the last barrier, or no barrier), -1 such returns and a barrier inside a construct (left as it is, logged
    red; a spilled kernel's dispatches skipped), 1 the runtime rewrites it"""
    w = struct.unpack(f'<{len(b) // 4}I', b)
    if len(w) < 5 or w[0] != 0x07230203:
        return 0
    entry, compute, i = None, False, 5
    while i < len(w):
        o, n = w[i] & 0xffff, w[i] >> 16
        if not n or i + n > len(w):
            return 0
        if o == OpEntryPoint and n >= 3 and w[i + 1] == 5:
            compute, entry = True, w[i + 2]
        if o == OpFunction:
            break
        i += n
    if not compute:
        return 0
    fb = fe = None
    i = 5
    while i < len(w):
        o, n = w[i] & 0xffff, w[i] >> 16
        if o == OpFunction and w[i + 2] == entry:
            fb = i
        if o == OpFunctionEnd and fb is not None and fe is None:
            fe = i
            break
        i += n
    if fb is None or fe is None:
        return 0
    stack, bars, rets, nested = [], [], [], False
    i = fb
    while i < fe:
        o, n = w[i] & 0xffff, w[i] >> 16
        if o == OpLabel:
            while stack and stack[-1] == w[i + 1]:
                stack.pop()
        if o in (OpLoopMerge, OpSelectionMerge) and len(stack) < 64:
            stack.append(w[i + 1])
        if o == OpControlBarrier:
            if stack or len(bars) >= 64:
                nested = True
            bars.append(i)
        if o == OpReturn and stack and len(rets) < 64:
            rets.append(i)
        i += n
    early = sum(1 for r in rets if bars and r < bars[-1])
    return 0 if not early else (-1 if nested else 1)


class Block:
    __slots__ = ('label', 'phis', 'body', 'merge', 'term')

    def __init__(self, label, phis=None, body=None, merge=None, term=None):
        self.label, self.phis, self.body, self.merge, self.term = label, phis or [], body or [], merge, term

    def all(self):
        return self.phis + self.body + ([self.merge] if self.merge else []) + [self.term]

    def succ(self):
        return [self.term[p] for p in label_positions(self.term)]


class Module:
    def __init__(self, b):
        self.head, ins = parse(b)
        self.bound = self.head[3]
        first = next((k for k, x in enumerate(ins) if op(x) == OpFunction), len(ins))
        self.globals = ins[:first]
        self.gdef = {}
        for x in self.globals:
            o = op(x)
            if o in CONSTANTS or o == OpVariable:
                self.gdef[x[2]] = x
            elif o in (OpTypeBool, OpTypeStruct, OpTypePointer) or 19 <= o <= 39:
                self.gdef[x[1]] = x
        entries = [x for x in self.globals if op(x) == OpEntryPoint]
        if len(entries) != 1 or entries[0][1] != 5:
            raise Refused('not one GLCompute entry point')
        self.entry = entries[0][2]
        self.deco = {}
        for x in self.globals:
            if op(x) == OpDecorate:
                self.deco.setdefault(x[1], []).append(tuple(x[2:]))
        # functions: [OpFunction, params..., blocks..., OpFunctionEnd]
        self.funcs, cur = [], None
        for x in ins[first:]:
            if op(x) == OpFunction:
                cur = [x]
            elif op(x) == OpFunctionEnd:
                cur.append(x)
                self.funcs.append(cur)
                cur = None
            elif cur is None:
                raise Refused('an instruction outside a function')
            else:
                cur.append(x)
        fi = [k for k, f in enumerate(self.funcs) if f[0][2] == self.entry]
        if len(fi) != 1:
            raise Refused('no entry function')
        self.fi = fi[0]
        f = self.funcs[self.fi]
        self.fhead = [x for x in f if op(x) in (OpFunction, OpFunctionParameter)]
        if len(self.fhead) != 1:
            raise Refused('an entry function with parameters')
        self.blocks, b = [], None
        for x in f[1:-1]:
            o = op(x)
            if o == OpLabel:
                b = Block(x[1])
            elif b is None:
                raise Refused('an instruction outside a block')
            elif o == OpPhi:
                if b.body:
                    raise Refused('a phi after other instructions')
                b.phis.append(x)
            elif o in (OpSelectionMerge, OpLoopMerge):
                b.merge = x
            elif o in TERMINATORS:
                b.term = x
                self.blocks.append(b)
                b = None
            else:
                if b.merge is not None:
                    raise Refused('an instruction after a merge instruction')
                b.body.append(x)
        if b is not None:
            raise Refused('a block without a terminator')
        self.nulls = {}           # type -> OpConstantNull id (added)
        self.extra = []           # new global instructions
        self.bool = next((x[1] for x in self.globals if op(x) == OpTypeBool), None)
        if self.bool is None:
            raise Refused('no OpTypeBool')

    def fresh(self):
        self.bound += 1
        return self.bound - 1

    def null(self, t):
        if t not in self.nulls:
            d = self.gdef.get(t)
            if d is None or op(d) == OpTypePointer or op(d) in (25, 26, 27):   # pointers, images, samplers, sampled images
                raise Refused(f'a value of type %{t} would cross a guard')
            self.nulls[t] = self.fresh()
            self.extra.append(make(OpConstantNull, t, self.nulls[t]))
        return self.nulls[t]

    def serialize(self):
        out = list(self.globals) + self.extra
        for k, f in enumerate(self.funcs):
            if k != self.fi:
                out += f
                continue
            out += self.fhead
            for b in self.blocks:
                out.append(make(OpLabel, b.label))
                out += b.all()
            out.append(make(OpFunctionEnd))
        head = self.head[:3] + [self.bound] + self.head[4:]
        flat = head + [w for x in out for w in x]
        return struct.pack(f'<{len(flat)}I', *flat)


# ---------------------------------------------------------------- the analysis
def reach(byl, starts, stop):
    seen, todo = [], list(starts)
    while todo:
        b = todo.pop()
        if b in stop or b in seen:
            continue
        seen.append(b)
        todo += byl[b].succ()
    return set(seen)


def walk_chain(blocks, target):
    """the structured constructs (kind, header, merge, continue) around block 'target' in layout order, outermost first,
    the way vk_shader.c counts them (a construct ends at the label of its merge block); a loop header holding the barrier
    counts its own loop. Also the stack depth at every block's label."""
    stack, depth, chain = [], {}, None
    for b in blocks:
        while stack and stack[-1][2] == b.label:
            stack.pop()
        depth[b.label] = len(stack)
        if b.label == target:
            chain = list(stack)
            if b.merge is not None and op(b.merge) == OpLoopMerge:
                chain.append(('loop', b.label, b.merge[1], b.merge[2]))
        if b.merge is not None:
            stack.append(('loop' if op(b.merge) == OpLoopMerge else 'sel', b.label, b.merge[1],
                          b.merge[2] if op(b.merge) == OpLoopMerge else None))
    return chain, depth


class Pass:
    def __init__(self, m):
        self.m = m
        self.byl = {b.label: b for b in m.blocks}
        self.tag = {}             # id(instruction) -> 'ctl' | 'post' | 'sel'
        self.info = {}

    # -- definitions
    def defs(self):
        d = {}
        for b in self.m.blocks:
            for x in b.phis + b.body:
                if typed(x):
                    d[x[2]] = (b.label, x)
        return d

    def preds(self):
        p = {b.label: [] for b in self.m.blocks}
        for b in self.m.blocks:
            for s in b.succ():
                p[s].append(b.label)
        return p

    def var_uniform(self, v):
        """a global variable whose loads are the same in the whole workgroup (and in bounds at a constant index)"""
        x = self.m.gdef.get(v)
        if x is None or op(x) != OpVariable:
            return False
        sc = x[3]
        if sc == SC_PUSH:
            return True
        if sc == SC_INPUT:
            return any(d[0] == BUILTIN and d[1] in WORKGROUP_BUILTINS for d in self.m.deco.get(v, []))
        if sc == SC_UNIFORM:
            pt = self.m.gdef.get(x[1])
            st = self.m.gdef.get(pt[3]) if pt is not None else None
            ds = self.m.deco.get(st[1], []) if st is not None else []
            return any(d[0] == UNIFORM_BLOCK for d in ds) and not any(d[0] == BUFFER_BLOCK for d in ds)
        return False

    def const(self, v):
        x = self.m.gdef.get(v)
        return x is not None and op(x) in (OpConstant, OpConstantNull, OpConstantTrue, OpConstantFalse)

    def control_slice(self, roots, loops, where, region):
        """the instructions the uniform conditions (roots) are computed from, each checked: uniform and safe for an
        invocation that does no work -> list of (block, instruction). loops: the chain's loop headers (their phis may be
        counters)."""
        out, seen, todo = [], set(), list(roots)
        while todo:
            v = todo.pop()
            if v in seen:
                continue
            seen.add(v)
            if v in self.m.gdef:
                if op(self.m.gdef[v]) in CONSTANTS:
                    continue
                raise Refused(f'%{v} (a global variable) in a barrier condition')
            if v not in where:
                raise Refused(f'%{v}: no definition in the entry function')
            bl, x = where[v]
            if region[bl] in ('R1', 'R2', 'RB'):
                raise Refused(f'%{v}, computed where not every invocation runs, in a barrier condition')
            o = op(x)
            if o == OpPhi:
                if bl not in loops:
                    raise Refused(f'%{v}: a phi outside the barrier loop\'s header in a barrier condition')
                todo += x[3::2]
            elif o == OpLoad:
                p = x[3]
                if p in self.m.gdef:
                    if not self.var_uniform(p):
                        raise Refused(f'%{v}: a load that is not uniform in a barrier condition')
                else:
                    pl = where.get(p)
                    if pl is None or op(pl[1]) not in (OpAccessChain, OpInBoundsAccessChain):
                        raise Refused(f'%{v}: a load through %{p} in a barrier condition')
                    ac = pl[1]
                    if not self.var_uniform(ac[3]) or not all(self.const(i) for i in ac[4:]):
                        raise Refused(f'%{v}: a load that is not uniform (or not at a constant index) in a barrier condition')
                    if region[pl[0]] in ('R1', 'R2', 'RB'):
                        raise Refused(f'%{p}, computed where not every invocation runs, in a barrier condition')
                    if p not in seen:
                        seen.add(p)
                        out.append(pl)
            elif o in PURE:
                todo += [x[k] for k in value_positions(x)]
            else:
                raise Refused(f'%{v} (opcode {o}) in a barrier condition')
            out.append((bl, x))
        return out

    # -- the whole rewrite
    def run(self):
        m, blocks = self.m, self.m.blocks
        byl = self.byl
        # the barrier(s): one, in the entry function
        bars = [(b.label, x) for b in blocks for x in b.body if op(x) == OpControlBarrier]
        for k, f in enumerate(m.funcs):
            if k != m.fi and any(op(x) == OpControlBarrier for x in f):
                raise Refused('a barrier in a called function')
        if len(bars) != 1:
            raise Refused(f'{len(bars)} barriers in the entry function')
        bar_label, bar = bars[0]
        order = {b.label: k for k, b in enumerate(blocks)}
        for b in blocks:
            if op(b.term) in (OpKill, OpUnreachable, OpReturnValue, OpSwitch):
                raise Refused(f'opcode {op(b.term)} ends a block of the entry function')
            for x in b.all():
                value_positions(x)          # refuses opcodes it does not know
        # the early return: a block of a lone OpReturn ahead of the barrier, behind a top-level selection
        rets = [b for b in blocks if op(b.term) == OpReturn and order[b.label] < order[bar_label]]
        if len(rets) != 1:
            raise Refused(f'{len(rets)} returns ahead of the barrier')
        rb = rets[0]
        preds = self.preds()
        if rb.phis or rb.body or rb.merge or len(preds[rb.label]) != 1:
            raise Refused('the early return is not a block of a lone OpReturn with one predecessor')
        h0 = byl[preds[rb.label][0]]
        if h0.merge is None or op(h0.merge) != OpSelectionMerge or op(h0.term) != OpBranchConditional:
            raise Refused('the early return is not behind a selection')
        m0 = h0.merge[1]
        if sorted(h0.term[2:4]) != sorted([rb.label, m0]) or preds[m0] != [h0.label]:
            raise Refused('the early return\'s selection has another arm')
        chain, depth = walk_chain(blocks, bar_label)
        if depth[h0.label] != 0:
            raise Refused('the early return is nested')
        if not chain:
            raise Refused('the barrier is at the top level (the runtime handles it)')
        hs = byl[chain[0][1]]
        if depth[hs.label] != 0 or order[hs.label] < order[m0]:
            raise Refused('the outermost construct around the barrier is not at the top level after the early return')
        if chain[0][0] != 'sel':
            raise Refused('the outermost construct around the barrier is a loop')
        ms = chain[0][2]
        # the regions
        r1 = reach(byl, [m0], {hs.label}) | {hs.label}
        spine = reach(byl, hs.succ(), {ms})
        r2 = reach(byl, [ms], set())
        r0 = reach(byl, [blocks[0].label], {rb.label, m0})
        parts = [r0, {rb.label}, r1, spine, r2]
        if sum(len(p) for p in parts) != len(blocks) or set().union(*parts) != set(byl):
            raise Refused('the entry function is not early return / R1 / barrier constructs / R2 in sequence')
        region = {}
        for name, p in zip(('R0', 'RB', 'R1', 'SP', 'R2'), parts):
            for lb in p:
                region[lb] = name
        region[hs.label] = 'HS'
        if bar_label not in spine:
            raise Refused('the barrier is not inside the construct')
        # every OpReturn by the control flow graph (the layout says nothing about where a block runs): the early return,
        # and one in R2; another one in R0, R1 or the barrier constructs (a live invocation leaving early, which the
        # flattening would make wrong: the condition a flattened selection leaves it is OpConstantNull) is refused
        stray = [lb for lb in r0 | r1 | spine if op(byl[lb].term) == OpReturn]
        if stray:
            raise Refused(f'{len(stray)} more return(s) ahead of the end of the barrier constructs (%{min(stray)})')
        r2_returns = [lb for lb in r2 if op(byl[lb].term) == OpReturn]
        if len(r2_returns) != 1:
            raise Refused(f'{len(r2_returns)} returns after the barrier constructs')
        # the chain: selections (kept when uniform, else flattened) and the barrier's loop (one block, innermost)
        where = self.defs()
        loops = {c[1] for c in chain if c[0] == 'loop'}
        roots, arms = [], []
        for k, (kind, hl, ml, cl) in enumerate(chain):
            h = byl[hl]
            if kind == 'loop':
                if k != len(chain) - 1 or hl != bar_label or cl != hl:
                    raise Refused('the loop around the barrier has more than one block')
                if op(h.term) != OpBranchConditional or sorted(h.term[2:4]) != sorted([hl, ml]):
                    raise Refused('the barrier loop does not end in a conditional back edge')
                roots.append(h.term[1])
                arms.append(({hl}, hl, None))
                continue
            if op(h.term) != OpBranchConditional:
                raise Refused('a construct around the barrier that is not an if')
            t, f = h.term[2], h.term[3]
            at = reach(byl, [t], {ml}) if t != ml else set()
            af = reach(byl, [f], {ml}) if f != ml else set()
            inner = chain[k + 1][1] if k + 1 < len(chain) else bar_label
            if inner in at and inner not in af:
                arm, other, ent, oth = at, af, t, f
            elif inner in af and inner not in at:
                arm, other, ent, oth = af, at, f, t
            else:
                raise Refused('the barrier is in both arms of a selection')
            if not (arm | other) <= spine:   # a branch past the construct's own merge (to an outer merge, or beyond)
                raise Refused('an arm of a selection around the barrier leaves the barrier constructs')
            if other:
                e = byl[oth]
                if len(other) != 1 or e.phis or e.body or e.merge or op(e.term) != OpBranch or e.term[1] != ml:
                    raise Refused('a selection around the barrier has a non-empty other arm')
            arms.append((arm, ent, oth))
        # other loops / switches on the barrier's path: an invocation that does no work must still leave them
        for lb in spine:
            b = byl[lb]
            if b.merge is not None and op(b.merge) == OpLoopMerge and lb not in loops:
                raise Refused('another loop inside the barrier constructs')
        # uniform conditions: try each selection; a non-uniform one is flattened
        flat = []
        for k, (kind, hl, ml, cl) in enumerate(chain):
            if kind == 'loop':
                continue
            try:
                self.control_slice([byl[hl].term[1]], loops, where, region)
                flat.append(False)
            except Refused:
                flat.append(True)
                continue
            roots.append(byl[hl].term[1])
        ctl = self.control_slice(roots, loops, where, region)
        for bl, x in ctl:
            if region[bl] in ('SP', 'HS'):
                self.tag[id(x)] = 'ctl'
            if side_effects(x):
                raise Refused('a side effect in a barrier condition')
        self.info.update(early_return=rb.label, barrier_block=bar_label, constructs=[c[0] for c in chain],
                         flattened=sum(flat), kept=len(flat) - sum(flat), control=len(ctl))

        # 1. alive, in the early return's header
        alive = m.fresh()
        cond = h0.term[1]
        if h0.term[2] == rb.label:
            h0.body.append(make(OpLogicalNot, m.bool, alive, cond))
        else:
            alive = cond
        # 2. flatten the non-uniform selections; the predicate of every block of the barrier constructs
        P = alive
        pred_of = {lb: alive for lb in spine}
        sel_k = 0
        for k, (kind, hl, ml, cl) in enumerate(chain):
            arm, ent, other = arms[k]
            if kind == 'loop':
                for lb in arm:
                    pred_of[lb] = P
                continue
            h = byl[hl]
            fl = flat[sel_k]
            sel_k += 1
            if fl:
                c = h.term[1]
                c2 = c
                if ent != h.term[2]:
                    c2 = m.fresh()
                    x = make(OpLogicalNot, m.bool, c2, c)
                    h.body.append(x)
                    self.tag[id(x)] = 'post'
                pn = m.fresh()
                x = make(OpLogicalAnd, m.bool, pn, P, c2)
                h.body.append(x)
                self.tag[id(x)] = 'post'
                h.merge, h.term = None, make(OpBranch, ent)
                mb = byl[ml]
                pr = [p for p in preds[ml]]
                hside = {hl, other}
                exits = [p for p in pr if p not in hside]
                if len(exits) != 1 or len(pr) != 2:
                    raise Refused('the merge of a flattened selection is not reached from its header and one arm exit')
                for ph in mb.phis:
                    inc = dict(zip(ph[4::2], ph[3::2]))
                    va = inc[exits[0]]
                    vh = inc[hl] if hl in inc else inc[other]
                    tt = m.gdef.get(ph[1])
                    if tt is None or op(tt) not in (21, 22, OpTypeBool):   # scalars (a vector would need a vector condition in SPIR-V 1.3)
                        raise Refused('a merge phi of a type OpSelect with one condition cannot take')
                    x = make(OpSelect, ph[1], ph[2], c2, va, vh)
                    self.tag[id(x)] = 'sel'
                    mb.body.insert(len([y for y in mb.body if self.tag.get(id(y)) == 'sel']), x)
                mb.phis = []
                if other != ml:
                    blocks.remove(byl[other])
                    del byl[other]
                    spine.discard(other)
                preds = self.preds()
                P = pn
            for lb in arm:
                pred_of[lb] = P
        self.info['guards'] = 0
        self.info['phis'] = 0
        # 3. guard the blocks of the barrier constructs (layout order; new blocks go right after their origin)
        for lb in [b.label for b in blocks if b.label in spine]:
            self.guard_block(byl[lb], pred_of[lb], loops)
        # 4. the early return's selection takes R1 as its live arm; J (the split header) after it
        self.guard_r1(h0, rb, m0, hs, r1)
        # 5. R2 under alive
        self.guard_r2(byl[ms], alive, r2, r2_returns[0])
        return self.info

    # -- guards
    def crossing(self, inside, skip=()):
        """the values defined by the instructions 'inside' (a list) that something else in the function uses, in order"""
        ins_ids = {id(x) for x in inside}
        defined = {x[2]: x for x in inside if typed(x)}
        used = set()
        for b in self.m.blocks:
            for x in b.all():
                if id(x) in ins_ids or id(x) in skip:
                    continue
                for p in value_positions(x):
                    if x[p] in defined:
                        used.add(x[p])
        return [x for x in inside if typed(x) and x[2] in used]

    def replace(self, mapping, inside):
        ins_ids = {id(x) for x in inside}
        for b in self.m.blocks:
            for x in b.all():
                if id(x) in ins_ids:
                    continue
                for p in value_positions(x):
                    if x[p] in mapping:
                        x[p] = mapping[x[p]]

    def join_phis(self, inside, g_label, bypass_label):
        """phis for the values of 'inside' used elsewhere: (the value from g_label, OpConstantNull from bypass_label)"""
        m = self.m
        phis, mapping = [], {}
        for x in self.crossing(inside):
            if op(x) in (OpAccessChain, OpInBoundsAccessChain, OpVariable, 86, 100):
                raise Refused(f'a pointer or image value (%{x[2]}, opcode {op(x)}) would cross a guard')
            v = m.fresh()
            mapping[x[2]] = v
            phis.append(make(OpPhi, x[1], v, x[2], g_label, m.null(x[1]), bypass_label))
        self.replace(mapping, inside)
        self.info['phis'] = self.info.get('phis', 0) + len(phis)
        return phis

    def rename_parent(self, labels, old, new):
        for lb in labels:
            b = self.byl.get(lb)
            if b is None:
                continue
            for ph in b.phis:
                for k in range(4, len(ph), 2):
                    if ph[k] == old:
                        ph[k] = new

    def insert_after(self, origin, new_blocks):
        k = self.m.blocks.index(origin)
        self.m.blocks[k + 1:k + 1] = new_blocks
        for b in new_blocks:
            self.byl[b.label] = b

    def guard_block(self, b, P, loops):
        m = self.m
        sels = [x for x in b.body if self.tag.get(id(x)) == 'sel']
        ctl = [x for x in b.body if self.tag.get(id(x)) == 'ctl']
        post = [x for x in b.body if self.tag.get(id(x)) == 'post']
        rest = [x for x in b.body if id(x) not in self.tag]
        seq, run = [], []
        for x in rest:
            if op(x) in (OpControlBarrier, 225):     # barriers (and memory barriers: no write) are run by every invocation
                if op(x) == 225 and run:
                    run.append(x)
                    continue
                if run:
                    seq.append(('run', run))
                    run = []
                seq.append(('bar', x))
            else:
                run.append(x)
        if run:
            seq.append(('run', run))
        merge, term, old_succ = b.merge, b.term, b.succ()
        runs = [r for kind, r in seq if kind == 'run']
        # the join phis first, while every instruction of the function is still in its block (the uses after a run: later
        # runs, the post instructions, the terminator, other blocks)
        if b.label in loops:
            # header: phis, control, barrier | 'if (P)' body | latch: the conditional back edge
            fences = []
            while seq and seq[0][0] == 'bar':
                fences.append(seq.pop(0)[1])
            if not any(op(x) == OpControlBarrier for x in fences):
                raise Refused('the barrier loop does work ahead of the barrier')
            if any(kind == 'bar' for kind, _ in seq) or len(runs) > 1:
                raise Refused('work between two barriers of the loop')
            latch = Block(m.fresh(), term=term)
            new = []
            if runs:
                x_blk, g, j = Block(m.fresh()), Block(m.fresh()), Block(m.fresh())
                j.phis = self.join_phis(runs[0], g.label, x_blk.label)
            b.body = sels + ctl + fences
            b.merge = make(OpLoopMerge, merge[1], latch.label, *merge[3:])
            if runs:
                b.term = make(OpBranch, x_blk.label)
                x_blk.merge, x_blk.term = make(OpSelectionMerge, j.label, 0), make(OpBranchConditional, P, g.label, j.label)
                g.body, g.term = runs[0], make(OpBranch, j.label)
                j.body, j.term = post, make(OpBranch, latch.label)
                new = [x_blk, g, j, latch]
                self.info['guards'] += 1
            else:
                b.term = make(OpBranch, latch.label)
                latch.body = post
                new = [latch]
            # the back edge now leaves the latch; the loop's merge is entered from it
            for ph in b.phis:
                for k in range(4, len(ph), 2):
                    if ph[k] == b.label:
                        ph[k] = latch.label
            self.rename_parent([merge[1]], b.label, latch.label)
            self.insert_after(b, new)
            return
        gj, bypass = [], b.label
        for r in runs:
            g, j = Block(m.fresh()), Block(m.fresh())
            j.phis = self.join_phis(r, g.label, bypass)
            gj.append((g, j))
            bypass = j.label
        b.body = sels + ctl
        cur, new, k = b, [], 0
        for kind, item in seq:
            if kind == 'bar':
                cur.body.append(item)
                continue
            g, j = gj[k]
            k += 1
            cur.merge, cur.term = make(OpSelectionMerge, j.label, 0), make(OpBranchConditional, P, g.label, j.label)
            g.body, g.term = item, make(OpBranch, j.label)
            new += [g, j]
            cur = j
            self.info['guards'] += 1
        cur.body += post
        cur.merge, cur.term = merge, term
        if cur is not b:
            self.rename_parent(old_succ, b.label, cur.label)
            self.insert_after(b, new)

    def guard_r1(self, h0, rb, m0, hs, r1):
        m = self.m
        ctl = [x for x in hs.body if self.tag.get(id(x)) == 'ctl']
        post = [x for x in hs.body if self.tag.get(id(x)) == 'post']
        if any(self.tag.get(id(x)) == 'sel' for x in hs.body):
            raise Refused('a flattened merge at the outermost header')
        # hs's control slice moves to J, which every invocation runs. Where R1 itself uses one of its values (hs's own
        # work), that instruction (and the slice it needs) stays in hs as well and J gets a copy under a new id: moving it
        # would leave the use ahead of its definition
        ctl_ids = {x[2] for x in ctl if typed(x)}
        by_id = {x[2]: x for x in ctl if typed(x)}
        r1_rest = [x for x in hs.body if id(x) not in self.tag] + [x for lb in r1 if lb != hs.label for x in self.byl[lb].all()]
        need = {x[p] for x in r1_rest for p in value_positions(x) if x[p] in ctl_ids}
        todo = list(need)
        while todo:
            y = by_id[todo.pop()]
            for p in value_positions(y):
                if y[p] in ctl_ids and y[p] not in need:
                    need.add(y[p])
                    todo.append(y[p])
        dup = {v: m.fresh() for v in sorted(need)}
        j_ctl = []
        for x in ctl:
            y = list(x) if typed(x) and x[2] in dup else x
            if y is not x:
                y[2] = dup[x[2]]
            for p in value_positions(y):
                if y[p] in dup:
                    y[p] = dup[y[p]]
            j_ctl.append(y)
        j = Block(m.fresh())
        hs.body = [x for x in hs.body if id(x) not in self.tag or (typed(x) and x[2] in need and self.tag[id(x)] == 'ctl')]
        j.merge, j.term = hs.merge, hs.term
        old_succ = hs.succ()
        hs.merge, hs.term = None, make(OpBranch, j.label)
        j.body = j_ctl + post
        h0.merge = make(OpSelectionMerge, j.label, *h0.merge[2:])
        rb.term = make(OpBranch, j.label)
        inside = [x for lb in r1 for x in self.byl[lb].all()]          # their branches use R1's values too
        self.insert_after(hs, [j])
        if dup:   # every use after R1 takes J's copy
            self.replace(dup, inside)
        j.phis = self.join_phis(inside, hs.label, rb.label)
        self.rename_parent(old_succ, hs.label, j.label)
        self.info['r1_phis'] = len(j.phis)
        self.info['r1_copies'] = len(dup)

    def guard_r2(self, ms, alive, r2, ret_label):
        m = self.m
        sels = [x for x in ms.body if self.tag.get(id(x)) == 'sel']
        rest = [x for x in ms.body if id(x) not in self.tag]
        if any(self.tag.get(id(x)) in ('ctl', 'post') for x in ms.body):
            raise Refused('control instructions after the barrier constructs')
        end = Block(m.fresh(), term=make(OpReturn))
        r2a = Block(m.fresh(), body=rest, merge=ms.merge, term=ms.term)
        old_succ = ms.succ()
        ms.body = sels
        ms.merge, ms.term = make(OpSelectionMerge, end.label, 0), make(OpBranchConditional, alive, r2a.label, end.label)
        self.insert_after(ms, [r2a])
        self.rename_parent(old_succ, ms.label, r2a.label)
        rblk = r2a if ret_label == ms.label else self.byl[ret_label]
        rblk.term = make(OpBranch, end.label)
        self.m.blocks.append(end)
        self.byl[end.label] = end
        # nothing follows R2: no value of it is used elsewhere


def verify_uniform_path(b):
    """the rewritten module: no early return ahead of the barrier (vk_shader.c's analysis gives 0), and every construct
    around the barrier a selection with a uniform condition or the barrier's single-block loop with a uniform exit"""
    if runtime_check(b) != 0:
        return 'vk_shader.c still finds an early return ahead of a nested barrier'
    m = Module(b)
    p = Pass(m)
    bars = [bb.label for bb in m.blocks for x in bb.body if op(x) == OpControlBarrier]
    if len(bars) != 1:
        return f'{len(bars)} barriers'
    order = {bb.label: k for k, bb in enumerate(m.blocks)}
    if any(op(bb.term) == OpReturn and order[bb.label] < order[bars[0]] for bb in m.blocks):
        return 'a return ahead of the barrier'
    ends = [bb.label for bb in m.blocks if op(bb.term) in (OpReturn, OpReturnValue, OpKill, OpUnreachable)]
    if len(ends) != 1:   # the early return and the end were the only two; every invocation now runs to the one end
        return f'{len(ends)} blocks end the function (one expected)'
    chain, _ = walk_chain(m.blocks, bars[0])
    where = p.defs()
    region = {bb.label: 'SP' for bb in m.blocks}
    loops = {c[1] for c in chain if c[0] == 'loop'}
    conds = []
    for kind, hl, ml, cl in chain:
        t = p.byl[cl if kind == 'loop' else hl].term          # a loop exits at its continue target (the latch)
        if op(t) != OpBranchConditional:
            return f'a construct around the barrier without a conditional branch (%{hl})'
        conds.append(t[1])
    try:
        p.control_slice(conds, loops, where, region)
    except Refused as e:
        return f'a construct around the barrier has a condition that is not uniform: {e}'
    return None


def rewrite(b):
    """the pass alone: (the rewritten module, what was done) or None when there is nothing to do; Refused with the
    reason. The seed gets transform(), which validates and checks it further"""
    if runtime_check(b) != -1:
        return None
    m = Module(b)
    info = Pass(m).run()
    out = m.serialize()
    bad = verify_uniform_path(out)
    if bad:
        raise Refused(f'self-check: {bad}')
    info['bytes'] = (len(b), len(out))
    return out, info


# ---------------------------------------------------------------- the marker, spirv-val, the SSA pass
OpModuleProcessed = 330
MARK = 'barrier_exit 1 '      # + 'rewritten' | 'uniform': overlay/android/gfx/vk_spill.h VK_SPILL_BEXIT_MARK reads it
PREAMBLE = {17, 10, 11, 14, 15, 16, 331, 2, 3, 4, 5, 6, 7, OpModuleProcessed}   # the layout's sections 1-7 (to the debug ones)
# tools/spirv_opt_seed.sh's passes in its order (barrier_exit_test.py checks that the two agree)
SSA_PASSES = ['--eliminate-local-single-block', '--eliminate-local-single-store', '--eliminate-local-multi-store',
              '--eliminate-dead-code-aggressive', '--merge-blocks', '--simplify-instructions', '--eliminate-dead-code-aggressive']


def string_words(s):
    b = s.encode() + b'\0'
    b += b'\0' * (-len(b) % 4)
    return list(struct.unpack(f'<{len(b) // 4}I', b))


def marker(b):
    """the text after 'barrier_exit ' of the module's OpModuleProcessed marker ('1 rewritten', '1 uniform', or a newer
    version's), or None"""
    n = len(b) // 4
    w = struct.unpack(f'<{n}I', b[:4 * n])
    i = 5
    while i < n:
        o, ln = w[i] & 0xffff, w[i] >> 16
        if not ln or i + ln > n or o == 54:
            break
        if o == OpModuleProcessed:
            s = struct.pack(f'<{ln - 1}I', *w[i + 1:i + ln]).split(b'\0', 1)[0].decode(errors='replace')
            if s.startswith('barrier_exit '):
                return s[len('barrier_exit '):]
        i += ln
    return None


def add_marker(b, what):
    """b with OpModuleProcessed "barrier_exit 1 <what>" after its last debug instruction (a valid place by the layout)"""
    n = len(b) // 4
    w = list(struct.unpack(f'<{n}I', b))
    i = 5
    while i < n and (w[i] & 0xffff) in PREAMBLE:
        i += w[i] >> 16
    w[i:i] = make(OpModuleProcessed, *string_words(MARK + what))
    return struct.pack(f'<{len(w)}I', *w)


def spirv_env(b):
    return 'vulkan1.3' if struct.unpack_from('<I', b, 4)[0] > 0x10300 else 'vulkan1.1'


def spirv_tool(args, data):
    """spirv-val / spirv-opt on data, in a temporary folder (never the seed's folder) -> (exit code, its output, messages);
    RuntimeError when the tool is missing (an error of the step, not a refusal)"""
    with tempfile.TemporaryDirectory(prefix='bexit-') as td:
        src, dst = Path(td) / 'in.spv', Path(td) / 'out.spv'
        src.write_bytes(data)
        try:
            r = subprocess.run([str(src) if x == '{in}' else str(dst) if x == '{out}' else x for x in args], capture_output=True, text=True)
        except FileNotFoundError as e:
            raise RuntimeError(f'{args[0]} is not installed') from e
        return r.returncode, (dst.read_bytes() if dst.is_file() else None), (r.stdout + r.stderr).strip()


def validate(b):
    """None, or spirv-val's complaint"""
    code, _, msg = spirv_tool(['spirv-val', '--target-env', spirv_env(b), '{in}'], b)
    return None if code == 0 else (msg.replace('\n', ' ')[:300] or f'exit {code}')


def ssa(b):
    """tools/spirv_opt_seed.sh on one module: the passes' result when it validates and is smaller, else b as it is"""
    code, out, _ = spirv_tool(['spirv-opt', f'--target-env={spirv_env(b)}', *SSA_PASSES, '{in}', '-o', '{out}'], b)
    if code or out is None or len(out) >= len(b) or validate(out):
        return b
    return out


def checks(out, before=None):
    """the problems of a module the seed is to get: rewritten (before given: the module the pass started from) or marked
    uniform as it is (before None)"""
    probs = []
    rt = runtime_check(out)
    if rt != 0:
        probs.append(f"vk_shader.c's analysis gives {rt}")
    try:
        bad = verify_uniform_path(out) if before is not None else None
    except Refused as e:
        bad = f'not parsed again ({e})'
    if bad:
        probs.append(f'self-check: {bad}')
    probs += [f'barrier_uniform: {p}' for p in BU.barrier_problems(out)]
    if before is not None:
        probs += [f'barrier_uniform: {p}' for p in BU.dead_guard_problems(out, before)]
    return probs


def transform(b):
    """what the seed gets for b (the module docstring): (the module, what was done), None when there is nothing to do;
    Refused with the reason"""
    r = rewrite(b)
    if r is None:
        return None
    out, info = r
    bad = validate(out)
    if bad:
        raise Refused(f'spirv-val after the rewrite: {bad}')
    opt = ssa(out)
    info['ssa'] = len(out) - len(opt)
    out = add_marker(opt, 'rewritten')
    bad = validate(out)
    if bad:
        raise Refused(f'spirv-val with the marker: {bad}')
    probs = checks(out, b)
    if probs:
        raise Refused('; '.join(probs[:3]))
    if ssa(out) != out:
        raise Refused('the SSA pass changes it again (a later --check would change the seed)')
    info['bytes'] = (len(b), len(out))
    return out, info


def mark_uniform(b):
    """a spilled module with a barrier, as it is: (b marked 'uniform', '') or (None, why not)"""
    probs = checks(b)
    if probs:
        return None, '; '.join(probs[:2])
    out = add_marker(b, 'uniform')
    bad = validate(out)
    return (None, f'spirv-val with the marker: {bad}') if bad else (out, '')


def describe(info):
    return (f'{info["constructs"]} flattened {info["flattened"]} kept {info["kept"]} guards {info["guards"]} phis {info["phis"]} '
            f'(R1 {info.get("r1_phis")}, copies {info.get("r1_copies")}) ssa -{info.get("ssa")} bytes {info["bytes"][0]} -> {info["bytes"][1]}')


# ---------------------------------------------------------------- the seed step
STATUSES = ('bexit', 'uniform', 'refused', 'unverified', 'stale', 'error')
UNIFORM_TEXT = 'every barrier uniform as it is (barrier_uniform.py): marked'   # also when marked before: the same log again


def has_barrier_compute(b):
    w = struct.unpack(f'<{len(b) // 4}I', b)
    i, comp, bar = 5, False, False
    while i < len(w):
        o, n = w[i] & 0xffff, w[i] >> 16
        if not n:
            break
        comp |= o == OpEntryPoint and w[i + 1] == 5
        bar |= o == OpControlBarrier
        i += n
    return comp and bar


def put(p, data):
    """p's new contents in one rename (the temporary beside it is no .spv: pack_shader_seed.py never takes it, and the
    next run of the step removes one left behind)"""
    tmp = p.with_name(f'.{p.name}.bexit-tmp')
    tmp.write_bytes(data)
    os.replace(tmp, p)


def settle(args):
    """one candidate -> (status, name, text); the module (and its original, to keep) written unless dry"""
    path, keep, spill, dry = args
    p = Path(path)
    b = p.read_bytes()
    k = Path(keep) / p.name if keep else None
    kept = k.read_bytes() if k is not None and k.is_file() else None
    try:
        mk = marker(b)
        if mk == '1 rewritten':   # an earlier run (--check again, --resume): the same module again from its original
            if kept is None:
                probs = checks(b)
                return ('bexit', p.name, 'rewritten before (no original kept): checked again') if not probs else \
                    ('stale', p.name, 'marked rewritten, but: ' + '; '.join(probs[:2]))
            try:
                r = transform(kept)
            except Refused as e:
                return 'stale', p.name, f'marked rewritten, but its original in --keep is refused now: {e}'
            if r is not None and r[0] == b:
                return 'bexit', p.name, describe(r[1])
            return 'stale', p.name, 'marked rewritten, but its original in --keep gives another module now (another version of the pass)'
        if mk == '1 uniform':
            probs = checks(b)
            if kept is not None and add_marker(kept, 'uniform') != b:
                probs.append('its original in --keep is not this module without the marker')
            return ('uniform', p.name, UNIFORM_TEXT) if not probs else ('stale', p.name, '; '.join(probs[:2]))
        if mk is not None:
            return 'stale', p.name, f'marker "barrier_exit {mk}" of another version of the pass'
        if runtime_check(b) == -1:
            r = transform(b)
            if not dry:
                if k is not None:
                    put(k, b)
                put(p, r[0])
            return 'bexit', p.name, describe(r[1])
        if not spill:
            return 'none', p.name, ''
        if kept is not None:
            return 'stale', p.name, 'no marker, but an original in --keep: rewritten by a pass without markers (build the seed again)'
        out, why = mark_uniform(b)
        if out is None:
            return 'unverified', p.name, why
        if not dry:   # no original kept: it is this module without the marker (and a kept one left by a fill that was
            put(p, out)   # rolled back would make the same variant 'stale' next time)
        return 'uniform', p.name, UNIFORM_TEXT
    except Refused as e:
        return 'refused', p.name, str(e)
    except (RuntimeError, OSError, ValueError, struct.error) as e:
        return 'error', p.name, f'{type(e).__name__}: {e}'


def candidates(folder, names, spill_only):
    """(path, spilled) of the modules the step settles, and the paths of the others with an early return ahead of a
    nested barrier (no spill line, --spill-only: left as they are)"""
    todo, other = [], []
    for name in names:
        p = folder / name
        vk = p.with_suffix('.vk')
        if not name.endswith('.spv') or not p.is_file() or not vk.is_file():
            continue
        b = p.read_bytes()
        if not has_barrier_compute(b):
            continue
        if any(l.startswith('spill ') for l in vk.read_text(errors='replace').splitlines()):
            todo.append((str(p), True))
        elif runtime_check(b) == -1 or marker(b) is not None:
            if spill_only:
                other.append(str(p))
            else:
                todo.append((str(p), False))
    return todo, other


def sha256(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def seed(a):
    folder = Path(a.scan or a.seed)
    dry = bool(a.scan)
    names = ([l.strip() for l in Path(a.list).read_text().splitlines() if l.strip()] if a.list
             else sorted(p.name for p in folder.glob('*.spv')))
    if not dry:   # what a run killed half way left behind (never packed: no .spv / .vk / .vv name)
        for f in list(folder.glob('.*.bexit-tmp')) + list(folder.glob('*.spv.bexit')):
            f.unlink()
    todo, other = candidates(folder, names, a.spill_only)
    if a.keep and not dry:
        Path(a.keep).mkdir(parents=True, exist_ok=True)
    jobs = a.jobs or os.cpu_count() or 1
    with ProcessPoolExecutor(max_workers=max(1, min(jobs, len(todo) or 1))) as pool:
        results = [r for r in pool.map(settle, [(p, a.keep, s, dry) for p, s in todo]) if r[0] != 'none']
    results.sort(key=lambda r: r[1])
    count = {k: sum(1 for r in results if r[0] == k) for k in STATUSES}
    errors = count['stale'] + count['error'] + (count['refused'] + count['unverified'] if a.require_all else 0)
    summary = (f'{len(results)} candidates: {count["bexit"]} rewritten, {count["uniform"]} uniform as they are (marked), '
               f'{count["refused"]} refused, {count["unverified"]} unverified, {count["stale"]} stale, {count["error"]} errors; '
               f'{len(other)} others with a nested barrier after an early return left as they are (no spill line)')
    lines = [f'{s}\t{n}\t{t}' for s, n, t in results] + [f'other\t{Path(p).name}\tno spill line: left as it is' for p in sorted(other)]
    if a.log:
        Path(a.log).write_text('\n'.join(lines + [summary]) + '\n')
    if a.json:
        r = subprocess.run(['spirv-opt', '--version'], capture_output=True, text=True)
        Path(a.json).write_text(json.dumps(dict(
            summary=summary, code=1 if errors else 0, require_all=a.require_all, candidates=len(results), counts=count,
            others=len(other), modules={k: [n for s, n, _ in results if s == k] for k in STATUSES},
            reasons={n: t for s, n, t in results if s not in ('bexit', 'uniform')}, other_modules=[Path(p).name for p in sorted(other)],
            barrier_exit_sha256=sha256(__file__), barrier_uniform_sha256=sha256(BU.__file__),
            spirv_opt=((r.stdout + r.stderr).strip().splitlines() or ['?'])[0]), indent=1))   # it prints its version on stderr
    for s, n, t in results:
        if s not in ('bexit', 'uniform'):
            print(f'{s} {n}: {t}')
    print(summary)
    return 1 if errors else 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('paths', nargs='*')
    ap.add_argument('--scan', metavar='DIR')
    ap.add_argument('--seed', metavar='DIR')
    ap.add_argument('--list', metavar='FILE', help='only the modules listed (one .spv name a line)')
    ap.add_argument('--spill-only', action='store_true', help='only modules whose .vk has a spill line')
    ap.add_argument('--keep', metavar='DIR', help='the originals of the modules the step changes')
    ap.add_argument('--log', metavar='FILE')
    ap.add_argument('--json', metavar='FILE')
    ap.add_argument('--jobs', type=int, default=0)
    ap.add_argument('--require-all', action='store_true', help='a candidate left as it is (refused, unverified) is an error')
    a = ap.parse_args(argv)
    if a.scan or a.seed:
        return seed(a)
    if len(a.paths) != 2:
        ap.error('IN.spv OUT.spv, or --scan / --seed')
    b = Path(a.paths[0]).read_bytes()
    try:
        r = transform(b)
    except Refused as e:
        print(f'refused: {e}')
        return 2
    if r is None:
        print('nothing to do (no early return ahead of a nested barrier)')
        return 3
    Path(a.paths[1]).write_bytes(r[0])
    print(describe(r[1]))
    return 0


if __name__ == '__main__':
    sys.exit(main())
