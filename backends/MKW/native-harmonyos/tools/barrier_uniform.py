"""barrier_uniform.py (MKW P2 T4, docs/design/P2-spill-impl.md 9): an independent check of what tools/barrier_exit.py
promises, written without any of its code (nothing is imported from it), so that a mistake in the pass and the same
mistake in its own self-check cannot hide each other. Two questions, on the entry function of a GLCompute module:

  barrier_problems(b)            does every invocation of a workgroup reach every workgroup barrier the same number of
                                 times? A divergence analysis (which values may differ between the invocations of one
                                 workgroup) and the control dependence of every OpControlBarrier (Ferrante, Ottenstein and
                                 Warren, on the post-dominator tree, every OpReturn / OpKill / OpUnreachable an exit):
                                 no barrier may depend, directly or through other branches, on a branch whose condition
                                 may differ. An early return ahead of the barrier is such a branch, and so is a selection
                                 or a loop exit on the invocation's own index.
  dead_guard_problems(a, b)      do the invocations that the early return of b (the module before the pass) ended do
                                 nothing in a (after it)? Every memory access in a (store, load other than of the
                                 invocation's own variables, its built-ins or uniform words at constant indices, image
                                 operation, atomic, function call, subgroup operation) that b would not have run before
                                 the return must sit in a block that only an edge taken by a live invocation enters
                                 (a branch on a value that implies "alive": b's own condition, its negation, a comparison
                                 that is its negation, and the logical ands / ors of those); the accesses ahead of that
                                 decision are b's; and a ends in one block (no invocation, live or not, leaves early).

The divergence analysis over-approximates: a load from a storage buffer, workgroup, private or function variable, a call,
an atomic, an image read or a subgroup operation is assumed to differ; uniform are constants, the workgroup built-ins
(NumWorkgroups, WorkgroupSize, WorkgroupId), loads from uniform buffers and push constants at uniform indices, and what is
computed from those alone. A phi differs when an incoming value does, when its block joins the two sides of a branch that
differs (the blocks reached from two of its successors before its immediate post-dominator), or when it is defined in a
loop that a differing branch leaves (and so is every value of such a loop).

usage:
  barrier_uniform.py MODULE.spv [BEFORE.spv]      the problems (exit 0 none, 1 some)
  barrier_uniform.py --pair BEFORE_DIR AFTER_DIR  each module of AFTER_DIR with its namesake in BEFORE_DIR"""
import struct
import sys
from collections import defaultdict
from pathlib import Path

sys.dont_write_bytecode = True

# opcodes (SPIR-V 1.6 unified grammar)
OP_NAME_STRINGS = {2, 3, 4, 5, 6, 7, 330}                       # debug
OP_ENTRY_POINT, OP_DECORATE, OP_TYPE_POINTER, OP_VARIABLE = 15, 71, 32, 59
OP_FUNCTION, OP_FUNCTION_END, OP_LABEL = 54, 56, 248
OP_LOAD, OP_STORE, OP_COPY_OBJECT, OP_PHI, OP_SELECT = 61, 62, 83, 245, 169
OP_BRANCH, OP_BRANCH_COND, OP_SWITCH = 249, 250, 251
EXITS = {252, 253, 254, 255, 4416}                                # Kill, Return, ReturnValue, Unreachable, TerminateInvocation
OP_CONTROL_BARRIER = 224
ACCESS_CHAINS = {65, 66, 67, 70}
OP_NOT, OP_AND, OP_OR = 168, 167, 166
# no result id in a function body
NO_RESULT = ({0, 8, 317, 62, 63, 64, 99, 224, 225, 228, 246, 247, 248, 249, 250, 251, 252, 253, 254, 255, 256, 257, 318,
              329, 4416, 5380, 5294, 5295} | set(range(218, 222)))
# no memory access, no side effect, the same for every invocation given the same operands
PURE = ({1, 12, 65, 66, 67, 68, 70, 79, 80, 81, 82, 83, 84, 86, 100, 101, 102, 103, 104, 106, 107, 245, 400, 401, 402, 403}
        | set(range(109, 125)) | set(range(126, 153)) | set(range(154, 206)))
CONTROL = {246, 247, 248, 249, 250, 251, 252, 253, 254, 255, 8, 317, 224, 225}
# result ids that differ whatever their operands
ALWAYS_DIVERGENT = ({57, 98, 60, 105} | set(range(87, 98)) | set(range(227, 243)) | set(range(261, 278)) |
                    set(range(333, 367)) | set(range(4421, 4433)) | set(range(207, 216)))
STORAGE_INPUT, STORAGE_UNIFORM, STORAGE_PUSH, STORAGE_UNIFORM_CONSTANT = 1, 2, 9, 0
STORAGE_PRIVATE, STORAGE_FUNCTION = 6, 7
DECO_BLOCK, DECO_BUFFER_BLOCK, DECO_BUILTIN = 2, 3, 11
WORKGROUP_BUILTINS = {24, 25, 26}                                 # NumWorkgroups, WorkgroupSize, WorkgroupId
# comparisons: (canonical kind, swap operands, negated)
COMPARE = {170: ('eq', False, False), 171: ('eq', False, True),
           176: ('ult', False, False), 174: ('ult', False, True), 172: ('ult', True, False), 178: ('ult', True, True),
           177: ('slt', False, False), 175: ('slt', False, True), 173: ('slt', True, False), 179: ('slt', True, True)}


def operand_ids(x):
    """the words of a function-body instruction that may be ids (literals mostly excluded: over-approximated)"""
    o, n = x[0] & 0xffff, len(x)
    if o in NO_RESULT:
        if o == OP_STORE:
            return [x[1], x[2]]
        if o == OP_BRANCH_COND:
            return [x[1]]
        if o == OP_SWITCH:
            return [x[1]]
        if o in (OP_CONTROL_BARRIER, 225, 228, 99, 63, 64, 254):
            return list(x[1:])
        return []
    if o == 81:                    # OpCompositeExtract: composite, literals
        return [x[3]]
    if o in (79, 82):              # OpVectorShuffle / OpCompositeInsert: two ids, literals
        return [x[3], x[4]]
    if o == OP_LOAD:
        return [x[3]]
    if o == 12:                    # OpExtInst: set, literal instruction, operands
        return [x[3]] + list(x[5:])
    if o == OP_PHI:
        return list(x[3::2])
    return list(x[3:])


class Fn:
    """the entry function of a GLCompute module: blocks, edges, definitions, dominators, post-dominators"""

    def __init__(self, b):
        n = len(b) // 4
        if len(b) % 4 or n < 5:
            raise ValueError('not a SPIR-V module')
        w = struct.unpack(f'<{n}I', b)
        if w[0] != 0x07230203:
            raise ValueError('not a SPIR-V module')
        ins, i = [], 5
        while i < n:
            ln = w[i] >> 16
            if not ln or i + ln > n:
                raise ValueError(f'a broken instruction at word {i}')
            ins.append(list(w[i:i + ln]))
            i += ln
        self.globals, funcs, cur = [], {}, None
        for x in ins:
            o = x[0] & 0xffff
            if o == OP_FUNCTION:
                cur = [x]
                funcs[x[2]] = cur
            elif cur is not None:
                cur.append(x)
                if o == OP_FUNCTION_END:
                    cur = None
            else:
                self.globals.append(x)
        entries = [x for x in self.globals if x[0] & 0xffff == OP_ENTRY_POINT and x[1] == 5]
        if len(entries) != 1:
            raise ValueError(f'{len(entries)} GLCompute entry points')
        self.entry = entries[0][2]
        self.funcs = funcs
        self.ptype, self.var, self.deco, self.const = {}, {}, defaultdict(list), set()
        for x in self.globals:
            o = x[0] & 0xffff
            if o == OP_TYPE_POINTER:
                self.ptype[x[1]] = (x[2], x[3])
            elif o == OP_VARIABLE:
                self.var[x[2]] = (x[1], x[3])
            elif o == OP_DECORATE:
                self.deco[x[1]].append(tuple(x[2:]))
            elif o in (1, 41, 42, 43, 44, 45, 46, 48, 49, 50, 51, 52):   # undef, constants, spec constants
                self.const.add(x[2])
        f = funcs[self.entry]
        self.order, self.blocks = [], {}
        lab = None
        for x in f[1:-1]:
            o = x[0] & 0xffff
            if o == OP_LABEL:
                lab = x[1]
                self.order.append(lab)
                self.blocks[lab] = []
            elif o == 55:
                raise ValueError('an entry function with parameters')
            elif lab is not None:
                self.blocks[lab].append(x)
        if not self.order:
            raise ValueError('an entry function without blocks')
        self.defs, self.local_vars = {}, set()
        for lb in self.order:
            for x in self.blocks[lb]:
                o = x[0] & 0xffff
                if o not in NO_RESULT and len(x) > 2:
                    self.defs[x[2]] = (lb, x)
                if o == OP_VARIABLE:
                    self.local_vars.add(x[2])
        self.succ = {lb: self._succ(lb) for lb in self.order}
        self.preds = defaultdict(list)
        for lb in self.order:
            for s in self.succ[lb]:
                self.preds[s].append(lb)
        self.idom = self._dominators()
        self.ipdom = self._postdominators()

    def term(self, lb):
        return self.blocks[lb][-1]

    def _succ(self, lb):
        t = self.term(lb)
        o = t[0] & 0xffff
        if o == OP_BRANCH:
            return [t[1]]
        if o == OP_BRANCH_COND:
            return list(dict.fromkeys(t[2:4]))
        if o == OP_SWITCH:
            return list(dict.fromkeys([t[2]] + list(t[4::2])))
        if o in EXITS:
            return []
        raise ValueError(f'block %{lb} ends with opcode {o}')

    @staticmethod
    def _idoms(nodes_rpo, preds, root):
        idx = {b: i for i, b in enumerate(nodes_rpo)}
        idom = {root: root}
        changed = True
        while changed:
            changed = False
            for b in nodes_rpo:
                if b == root:
                    continue
                ps = [p for p in preds(b) if p in idom]
                if not ps:
                    continue
                new = ps[0]
                for p in ps[1:]:
                    a, c = p, new
                    while a != c:
                        while idx[a] > idx[c]:
                            a = idom[a]
                        while idx[c] > idx[a]:
                            c = idom[c]
                    new = a
                if idom.get(b) != new:
                    idom[b] = new
                    changed = True
        return idom

    @staticmethod
    def _rpo(root, succ):
        seen, post, stack = {root}, [], [(root, iter(succ(root)))]
        while stack:
            node, it = stack[-1]
            nxt = next(it, None)
            if nxt is None:
                post.append(node)
                stack.pop()
            elif nxt not in seen:
                seen.add(nxt)
                stack.append((nxt, iter(succ(nxt))))
        return post[::-1]

    def _dominators(self):
        root = self.order[0]
        rpo = self._rpo(root, lambda b: self.succ[b])
        idom = self._idoms(rpo, lambda b: self.preds[b], root)
        idom[root] = None
        return idom

    def _postdominators(self):
        exits = [lb for lb in self.order if not self.succ[lb]]
        rsucc = lambda b: exits if b == 'X' else self.preds[b]
        rpo = self._rpo('X', rsucc)
        ipdom = self._idoms(rpo, lambda b: list(self.succ[b]) if self.succ[b] else ['X'], 'X')
        return ipdom

    def dominates(self, a, b):
        while b is not None:
            if a == b:
                return True
            b = self.idom.get(b)
        return False

    def root_var(self, p):
        """the variable a pointer comes from, and the indices on the way"""
        idx, n = [], 0
        while p in self.defs and n < 256:
            lb, x = self.defs[p]
            o = x[0] & 0xffff
            if o in ACCESS_CHAINS:
                idx += x[4:]
                p = x[3]
            elif o == OP_COPY_OBJECT:
                p = x[3]
            else:
                break
            n += 1
        return p, idx

    def var_kind(self, v):
        if v in self.local_vars:
            return 'function'
        if v not in self.var:
            return '?'
        pt, sc = self.var[v]
        if sc == STORAGE_INPUT:
            return 'workgroup-builtin' if any(d[0] == DECO_BUILTIN and d[1] in WORKGROUP_BUILTINS for d in self.deco[v]) else 'input'
        if sc == STORAGE_PUSH:
            return 'uniform'
        if sc == STORAGE_UNIFORM_CONSTANT:
            return 'handle'
        if sc == STORAGE_UNIFORM:
            pointee = self.ptype.get(pt, (None, None))[1]
            ds = {d[0] for d in self.deco.get(pointee, [])}
            return 'uniform' if DECO_BLOCK in ds and DECO_BUFFER_BLOCK not in ds else 'buffer'
        if sc == STORAGE_PRIVATE:
            return 'private'
        return 'memory'


def natural_loops(fn):
    """{header: blocks} of the back edges s -> h (h dominates s)"""
    loops = defaultdict(set)
    for s in fn.order:
        for h in fn.succ[s]:
            if fn.dominates(h, s):
                body, todo = {h}, [s]
                while todo:
                    b = todo.pop()
                    if b in body:
                        continue
                    body.add(b)
                    todo += fn.preds[b]
                loops[h] |= body
    return loops


def divergence(fn):
    """the ids of the entry function whose values may differ between the invocations of one workgroup"""
    div = set()
    branches = [lb for lb in fn.order if (fn.term(lb)[0] & 0xffff) in (OP_BRANCH_COND, OP_SWITCH) and len(fn.succ[lb]) > 1]
    loops = natural_loops(fn)

    def joins(d):
        """blocks reached from two successors of d before (and including) its immediate post-dominator"""
        stop = fn.ipdom.get(d)
        seen_by = defaultdict(set)
        for k, s in enumerate(fn.succ[d]):
            todo, seen = [s], set()
            while todo:
                b = todo.pop()
                if b in seen or b == 'X':
                    continue
                seen.add(b)
                seen_by[b].add(k)
                if b != stop:
                    todo += fn.succ[b]
        return {b for b, ks in seen_by.items() if len(ks) > 1}

    join_cache = {}
    changed = True
    while changed:
        changed = False
        div_branches = [d for d in branches if fn.term(d)[1] in div]
        joined = set()
        for d in div_branches:
            if d not in join_cache:
                join_cache[d] = joins(d)
            joined |= join_cache[d]
        leaving = set()                            # loops a differing branch leaves: all their values differ
        for h, body in loops.items():
            if any(d in body and any(s not in body for s in fn.succ[d]) for d in div_branches):
                leaving |= body
        for lb in fn.order:
            for x in fn.blocks[lb]:
                o = x[0] & 0xffff
                if o in NO_RESULT or len(x) < 3 or x[2] in div:
                    continue
                if o == OP_LOAD:
                    root, idx = fn.root_var(x[3])
                    kind = fn.var_kind(root)
                    d = kind not in ('workgroup-builtin', 'uniform', 'handle') or any(i in div for i in idx) or x[3] in div
                elif o in ALWAYS_DIVERGENT:
                    d = True
                elif o == OP_PHI:
                    d = lb in joined or any(v in div for v in x[3::2])
                elif o == OP_VARIABLE:
                    d = False
                elif o not in PURE:
                    d = True                       # an instruction this check does not know
                else:
                    d = any(v in div for v in operand_ids(x))
                d = d or lb in leaving
                if d:
                    div.add(x[2])
                    changed = True
    return div


def control_dependences(fn):
    """{block: the branch blocks it depends on directly}"""
    cd = defaultdict(set)
    for a in fn.order:
        if len(fn.succ[a]) < 2:
            continue
        stop = fn.ipdom.get(a)
        for s in fn.succ[a]:
            y = s
            while y is not None and y != stop and y != 'X':
                cd[y].add(a)
                y = fn.ipdom.get(y)
    return cd


def barrier_problems(b):
    """[] when every OpControlBarrier of the module is reached by every invocation of a workgroup equally often"""
    try:
        fn = Fn(b)
    except ValueError as e:
        return [str(e)]
    out = []
    for fid, f in fn.funcs.items():
        if fid != fn.entry and any(x[0] & 0xffff == OP_CONTROL_BARRIER for x in f):
            out.append(f'a barrier in function %{fid}, not the entry function')
    stuck = [lb for lb in fn.order if lb not in fn.ipdom]
    if stuck:
        return out + [f'{len(stuck)} blocks never reach the end of the function (%{stuck[0]})']
    bars = [lb for lb in fn.order if any(x[0] & 0xffff == OP_CONTROL_BARRIER for x in fn.blocks[lb])]
    if not bars:
        return out + ['no barrier in the entry function']
    div = divergence(fn)
    cd = control_dependences(fn)
    for bb in bars:
        seen, todo = set(), [bb]
        while todo:
            for a in cd.get(todo.pop(), ()):
                if a not in seen:
                    seen.add(a)
                    todo.append(a)
        for a in sorted(seen, key=fn.order.index):
            if fn.term(a)[1] in div:
                out.append(f'the barrier in %{bb} depends on the branch of %{a}, whose condition %{fn.term(a)[1]} may differ '
                           f'between the invocations of a workgroup')
    return out


def memory_access(fn, x):
    """what an instruction does that an invocation that has returned must not (None: nothing)"""
    o = x[0] & 0xffff
    if o == OP_LOAD:
        root, idx = fn.root_var(x[3])
        kind = fn.var_kind(root)
        if kind in ('function', 'private', 'input', 'workgroup-builtin'):
            return None
        if kind in ('uniform', 'handle') and all(i in fn.const for i in idx):
            return None
        return f'load ({kind})'
    if o == OP_STORE:
        kind = fn.var_kind(fn.root_var(x[1])[0])
        return None if kind in ('function', 'private') else f'store ({kind})'
    if o == 12 and len(x) > 6 and x[4] in (35, 51, 76, 77, 78):   # GLSL.std.450 Modf / Frexp (a pointer out), InterpolateAt*
        kind = fn.var_kind(fn.root_var(x[6] if x[4] in (35, 51) else x[5])[0])
        return None if x[4] in (35, 51) and kind in ('function', 'private') else f'extended instruction {x[4]} ({kind})'
    if o in PURE or o in CONTROL or o == OP_VARIABLE:
        return None
    return f'opcode {o}'


def dead_guard_problems(after, before):
    """[] when the invocations BEFORE's early return ended do no memory access in AFTER (module docstring)"""
    try:
        fb, fa = Fn(before), Fn(after)
    except ValueError as e:
        return [str(e)]
    # BEFORE's early return: a block of a lone OpReturn entered from one conditional branch, ahead of a barrier
    early = []
    for lb in fb.order:
        t = fb.term(lb)
        if (t[0] & 0xffff) == 253 and len(fb.blocks[lb]) == 1 and len(fb.preds[lb]) == 1:
            h = fb.preds[lb][0]
            ht = fb.term(h)
            if (ht[0] & 0xffff) == OP_BRANCH_COND and ht[2] != ht[3]:
                other = ht[3] if ht[2] == lb else ht[2]
                todo, seen, bar = [other], set(), False
                while todo and not bar:
                    y = todo.pop()
                    if y in seen:
                        continue
                    seen.add(y)
                    bar = any(z[0] & 0xffff == OP_CONTROL_BARRIER for z in fb.blocks[y])
                    todo += fb.succ[y]
                if bar:
                    early.append((h, ht[1], ht[2] == lb))
    if len(early) != 1:
        return [f'{len(early)} early returns ahead of a barrier in the module before (the check knows one)']
    h_before, cond, dead_if_true = early[0]
    # the values of AFTER that imply alive when true (pos) or when false (neg)
    canon = {}
    for lb in fa.order:
        for x in fa.blocks[lb]:
            o = x[0] & 0xffff
            if o in COMPARE and len(x) == 5:
                kind, swap, neg = COMPARE[o]
                a, c = (x[4], x[3]) if swap else (x[3], x[4])
                key = (kind,) + (tuple(sorted((a, c))) if kind == 'eq' else (a, c))
                canon[x[2]] = (key, neg)
    if cond not in canon and cond not in fa.defs:
        return [f'the early return\'s condition %{cond} is not in the module after']
    pos, neg = set(), set()
    (neg if dead_if_true else pos).add(cond)
    if cond in canon:
        ck, cn = canon[cond]
        for v, (k, n) in canon.items():
            if k == ck:
                same = n == cn
                ((neg if dead_if_true else pos) if same else (pos if dead_if_true else neg)).add(v)
    changed = True
    while changed:
        changed = False
        for lb in fa.order:
            for x in fa.blocks[lb]:
                o, r = x[0] & 0xffff, (x[2] if len(x) > 2 else None)
                new = None
                if o == OP_NOT:
                    new = 'neg' if x[3] in pos else 'pos' if x[3] in neg else None
                elif o == OP_AND and (x[3] in pos or x[4] in pos):
                    new = 'pos'
                elif o == OP_OR and (x[3] in neg or x[4] in neg):
                    new = 'neg'
                if new and r not in (pos if new == 'pos' else neg):
                    (pos if new == 'pos' else neg).add(r)
                    changed = True
    alive_entry = set()
    decision = None
    for lb in fa.order:
        t = fa.term(lb)
        if (t[0] & 0xffff) != OP_BRANCH_COND or t[2] == t[3]:
            continue
        if t[1] == cond and decision is None:
            decision = lb
        tgt = t[2] if t[1] in pos else t[3] if t[1] in neg else None
        if tgt is not None and fa.preds[tgt] == [lb]:
            alive_entry.add(tgt)
    if decision is None:
        return [f'no branch on the early return\'s condition %{cond} in the module after']
    pre, y = set(), decision
    while y is not None:
        pre.add(y)
        y = fa.idom.get(y)
    pre_b, y = set(), h_before
    while y is not None:
        pre_b.add(y)
        y = fb.idom.get(y)

    def accesses(fn, blocks):
        return sorted(str(k) for lb in blocks for x in fn.blocks[lb] for k in [memory_access(fn, x)] if k)
    out = []
    ends = [lb for lb in fa.order if not fa.succ[lb]]
    if len(ends) != 1:   # an invocation may still leave early (a live one too: it would skip work it did before)
        out.append(f'{len(ends)} blocks end the function in the module after (one expected: %{", %".join(map(str, ends[:4]))})')
    if accesses(fa, pre) != accesses(fb, pre_b):
        out.append('the memory accesses ahead of the decision differ from the module before')

    def guarded(lb):
        y = lb
        while y is not None:
            if y in alive_entry:
                return True
            y = fa.idom.get(y)
        return False
    for lb in fa.order:
        if lb in pre or guarded(lb):
            continue
        for x in fa.blocks[lb]:
            k = memory_access(fa, x)
            if k:
                out.append(f'%{lb}: {k} where an invocation that returned in the module before runs')
    return out


def main(argv=None):
    a = list(sys.argv[1:] if argv is None else argv)
    if a and a[0] == '--pair':
        bad = 0
        for p in sorted(Path(a[2]).glob('*.spv')):
            q = Path(a[1]) / p.name
            probs = barrier_problems(p.read_bytes()) + (dead_guard_problems(p.read_bytes(), q.read_bytes()) if q.is_file() else ['no module before'])
            bad += bool(probs)
            print(f'{p.name[:16]}  {"ok" if not probs else "; ".join(probs[:3])}')
        print(f'{bad} with problems')
        return 1 if bad else 0
    if not 1 <= len(a) <= 2:
        print(__doc__)
        return 2
    b = Path(a[0]).read_bytes()
    probs = barrier_problems(b) + (dead_guard_problems(b, Path(a[1]).read_bytes()) if len(a) == 2 else [])
    for p in probs:
        print(p)
    print('ok' if not probs else f'{len(probs)} problems')
    return 1 if probs else 0


if __name__ == '__main__':
    sys.exit(main())
