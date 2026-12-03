"""Negative controls of the T4 checks (tools/barrier_exit.py; docs/design/P2-spill-impl.md 9): seven wrong versions of
a module the pass rewrote, each the kind of mistake the pass could make. barrier_exit_test.py (on its F1 form) and
bexit_diff.py --mutants (on game kernels) require every one of them to be caught, by a static check (barrier_uniform.py,
spirv-val) or by the lavapipe comparison, so a check that went blind would show.

  bone0_runs_loop    the flattened selection's condition dropped from P (P = alive && alive): bone 0 runs the loop body
  select_swapped     the flattened merge's OpSelect operands swapped: every invocation takes the other side's values
  dead_write_loop    the loop body's guard 'if (P)' made 'if (true)': the dead invocations run it too
  dead_write_r2      R2's guard 'if (alive)' made 'if (true)': the dead invocations write the outputs
  r1_value_lost      J's first phi takes the null of the dead edge from the live one too
  barrier_under_P    the barrier (and its memory barrier) moved into the guarded loop body: only P invocations reach it
  dead_run_loop      the loop body's guard made 'if (P || !alive)': the dead invocations run it

mutate(after, name) -> the mutant's bytes (ValueError when the module has not the rewritten shape)."""
import sys
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
import barrier_exit as BX   # noqa: E402

NAMES = ('bone0_runs_loop', 'select_swapped', 'dead_write_loop', 'dead_write_r2', 'r1_value_lost', 'barrier_under_P',
         'dead_run_loop')
OpLogicalOr, OpLogicalNot, OpLogicalAnd, OpConstantTrue, OpMemoryBarrier = 166, 168, 167, 41, 225


class Shape:
    """the parts of a rewritten module the mutants touch"""

    def __init__(self, b):
        self.m = m = BX.Module(b)
        self.byl = {x.label: x for x in m.blocks}
        defs = {x[2]: (bl, x) for bl in m.blocks for x in bl.phis + bl.body if BX.typed(x)}
        self.defs = defs
        bars = [bl for bl in m.blocks if any(BX.op(x) == BX.OpControlBarrier for x in bl.body)]
        if len(bars) != 1:
            raise ValueError(f'{len(bars)} barrier blocks')
        self.bar = bars[0]
        if self.bar.merge is None or BX.op(self.bar.merge) != BX.OpLoopMerge:
            raise ValueError('the barrier block is no loop header')
        self.x_blk = self.byl[self.bar.term[1]]
        if BX.op(self.x_blk.term) != BX.OpBranchConditional:
            raise ValueError('no guard after the barrier')
        self.g = self.byl[self.x_blk.term[2]]
        self.P = self.x_blk.term[1]
        # the early return's selection: its header negates its condition into alive
        nots = [(bl, x) for bl in m.blocks for x in bl.body if BX.op(x) == OpLogicalNot and bl.merge is not None
                and BX.op(bl.term) == BX.OpBranchConditional and x[3] == bl.term[1]]
        if not nots:
            raise ValueError('no alive = !cond')
        self.h0, notx = nots[0]
        self.alive = notx[2]
        self.J = self.byl[self.h0.merge[1]]
        ends = [bl for bl in m.blocks if BX.op(bl.term) == BX.OpReturn]
        self.r2guard = next(bl for bl in m.blocks if BX.op(bl.term) == BX.OpBranchConditional and bl.term[1] == self.alive
                            and ends[0].label in bl.term[2:4])

    def true_const(self):
        t = self.m.fresh()
        self.m.extra.append(BX.make(OpConstantTrue, self.m.bool, t))
        return t


def mutate(b, name):
    s = Shape(b)
    m = s.m
    if name == 'bone0_runs_loop':
        _, x = s.defs[s.P]
        if BX.op(x) != OpLogicalAnd:
            raise ValueError('P is no OpLogicalAnd')
        x[4] = x[3] if x[3] == s.alive else s.alive
    elif name == 'select_swapped':
        _, x = s.defs[s.P]
        c2 = x[4]
        sels = [y for bl in m.blocks for y in bl.body if BX.op(y) == BX.OpSelect and y[3] == c2]
        if not sels:
            raise ValueError('no OpSelect on the flattened condition')
        for y in sels:
            y[4], y[5] = y[5], y[4]
    elif name == 'dead_write_loop':
        s.x_blk.term[1] = s.true_const()
    elif name == 'dead_write_r2':
        s.r2guard.term[1] = s.true_const()
    elif name == 'r1_value_lost':
        if not s.J.phis:
            raise ValueError('J has no phi')
        ph = s.J.phis[0]
        ph[3] = ph[5]
    elif name == 'barrier_under_P':
        fences = [x for x in s.bar.body if BX.op(x) in (BX.OpControlBarrier, OpMemoryBarrier)]
        s.bar.body = [x for x in s.bar.body if BX.op(x) not in (BX.OpControlBarrier, OpMemoryBarrier)]
        s.g.body = fences + s.g.body
    elif name == 'dead_run_loop':
        q1, q2 = m.fresh(), m.fresh()
        s.x_blk.body = s.x_blk.body + [BX.make(OpLogicalNot, m.bool, q1, s.alive), BX.make(OpLogicalOr, m.bool, q2, s.P, q1)]
        s.x_blk.term[1] = q2
    else:
        raise ValueError(f'no mutant {name}')
    return m.serialize()


def static_problems(after, before):
    """what the static checks say of a module (spirv-val, barrier_uniform.py): [] = nothing caught"""
    import barrier_uniform as BU
    bad = BX.validate(after)
    return ([f'spirv-val: {bad}'] if bad else []) + BU.barrier_problems(after) + BU.dead_guard_problems(after, before)
