"""Force N = 2 and the frame-rate block's N log (overlay/runtime/game_patches_sw5.c; docs/DESIGN-SW5.md S17, 8.2;
docs/review/p1a-frame-nvn-threads.md 2.2, 2.7): every address, word, register and digest the C file relies on, checked
against Samurai Warriors 5 1.03's main, offline and read only.

  inputs  the dump's main (NSO, read with nxnative's nso.read, which checks its segment hashes) and the verified rewrite
          (main.patched.bin, its SHA-256 = phase12-validation.json's, and main.fixups.tsv);
  layout  TEXT_END and RO_OFF of the rewrite = the NSO's text size and read-only start = the C file's; the veneers'
          padding [stub, stub + 2 x stride) zero in both images and below RO_OFF and the next 4 KiB page, and no direct
          branch of the text (b, bl, b.cond, cbz, cbnz, tbz, tbnz) nor RELATIVE relocation targets [TEXT_END, RO_OFF); the data page
          (page_up(file size, 16 KiB)) in ADRP reach of both veneers; the page words clear of aspect_patch.h's +0x38;
  textgap the C file's text padding table: the veneers' row [SW5_TX_N2, SW5_TX_N2_END) is exactly the veneers, and the
          next free byte SW5_TEXT_FREE follows it, below RO_OFF;
  sites   each site's function (the .eh_frame range) = the C file's start and size; the function's words the same in
          the dump and the rewrite (the rewrite changed none of them); the site word ldr w8,[x8,#4] (capstone), right
          after a cbz x8 (the game's null check of the options pointer), followed by the N formula of P1A-F 2.2
          (cmp w8,#3 / csinc / cmp w8,#2 / csel);
  regs    the scratch registers x16 / x17: (a) no instruction of the function names them (capstone's register access and
          the operand text, as w or x); (b) a control-flow walk from the site + 4 over the function (fall through,
          direct branches, cbz / cbnz / tbz / tbnz, b.cond) reaches no read of either before a write, a call (bl / blr:
          AAPCS64 lets the callee and a linker veneer write them, so nothing after it can expect their value), a
          return or a branch out of the function; an indirect branch (br) inside the function ends a path, which is
          sound only because (a) holds for the whole function. NZCV: the veneer sets none (the host test disassembles
          the C file's words: tests/host/run_sw5_host.py --only n2);
  callers the callers' side of (b), not only assumed from AAPCS64 (a compiler that allocated registers across calls could
          keep a value in x16 / x17 over a call it knew did not write them): every direct reference to each function
          (bl, b, b.cond, cbz, tbz) and every RELATIVE relocation naming it. From each bl's return (bl + 4) the same
          walk over the caller's function must reach no read of x16 / x17 before a write, a call or an exit; a branch
          to the function (a tail call) returns to the tail caller's callers, whose own references are followed the
          same way (4 levels at most); a RELATIVE relocation is a call through a pointer, where the caller cannot know
          the callee (counted);
  block   the frame-rate block main+0x1e761e0 in main's .data of both images (the rewrite keeps the data layout),
          written at +0 and +8 (N, w8) and +0xc by the site 1 function (adrp + str, P1A-F 2.2): the address the log reads;
  writers every store into the block in main's text (a straight walk over each function that takes the block's page
          with adrp: registers that hold that page, or the page plus an add, or a constant): exactly two functions, the site 1
          function and the C file's SW5_BLOCK_INIT (the game's initialisation), which stores the constants {1, 60.0, 1,
          60, 60.0} and has one direct caller (main+0x124902c) and no RELATIVE relocation; no RELATIVE relocation points
          into the block;
  digests the SHA-256 of each function's 4-byte words in the rewrite, site as the game has it; they must equal the C
          file's SW5_N2_FN1_SHA256 / SW5_N2_FN2_SHA256 (printed for filling them in).
--selftest runs the checks again on changed copies (in memory) and requires each to fail where it must: a read of x17
right after site 1 (regs a and b), a write of x16 then a read (a only: the walk stops at the write), a site constant 4
bytes off, a word of function 2 changed (its digest), a non-zero padding word, a page word moved onto aspect's +0x38,
the block's +8 store gone, a b and a cbz into the padding, the text table's free start moved into the veneers, a read of
x17 at the return of a call of function 2, a read of x16 at the return of a call of a tail caller, a third writer of the
block (a reader's ldr made a str); and the unchanged inputs pass.
Prints names, addresses, mnemonics of the sites, counts and digests only: no code bytes, no game content. Every fact is a
check ("ok" / "FAIL"); exit status 1 if any fails.

usage (Windows host, Python 3.12 with capstone 5 and lz4 in the user site; -B keeps __pycache__ out of nxnative):
    python -B native-harmonyos/sw5/force_n2_sw5.py [--main <exefs/main>] [--rewritten <rewritten dir>] [--tools <nxnative dm/tools>] [--selftest]
"""
import argparse
import bisect
import hashlib
import json
import os
import re
import struct
import sys
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
NH = HERE.parent
ROOT = NH.parent
ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
ap.add_argument('--main', default=str(ROOT / 'prepared/sw5/update/exefs/main'))
ap.add_argument('--rewritten', default=str(ROOT / 'prepared/sw5/rewrite/rewritten'))
ap.add_argument('--tools', default=str(Path(os.environ.get('NXNATIVE') or ROOT.parent / 'nxnative') / 'dm' / 'tools'))   # nxnative's
ap.add_argument('--source', default=str(NH / 'overlay/runtime/game_patches_sw5.c'))
ap.add_argument('--selftest', action='store_true')
args = ap.parse_args()
sys.path.insert(0, os.path.abspath(args.tools))
import capstone                                   # noqa: E402
from capstone import arm64 as A                   # noqa: E402
import nso                                        # noqa: E402  (nxnative)
import nso_code                                   # noqa: E402  (nxnative)

BUILD = '9b7a3ac5af1a3b0df6aa1242be1fd43e'        # main of update v196608 (1.03)
SCRATCH = {'x16', 'x17', 'w16', 'w17', 'ip0', 'ip1'}
INIT_BLOCK = {0x0: 1, 0x4: 0x42700000, 0x8: 1, 0xc: 60, 0x10: 0x42700000}   # {1, 60.0, 1, 60, 60.0}
INIT_CALLERS = [(0x124902c, 'bl')]
md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
md.detail = True


def regs(ins):
    rd, wr = ins.regs_access()
    return {ins.reg_name(r) for r in rd}, {ins.reg_name(r) for r in wr}


def names_scratch(ins):
    rd, wr = regs(ins)
    return bool((rd | wr) & SCRATCH) or bool(re.search(r'\b[wx]1[67]\b', ins.op_str))


def branch_target(ins):
    op = ins.operands[-1]
    return op.imm if op.type == A.ARM64_OP_IMM else None


def walk(ins, lo, hi, start):
    """The control-flow walk over one function's instructions ins {address: insn} in [lo, hi) from start: (instructions
    seen, calls, exits, indirect branches, reads of x16 / x17 before a write, call or exit)."""
    seen, todo, exits, calls, indirect, reads = set(), [start], 0, 0, 0, []
    while todo:
        a = todo.pop()
        if a in seen:
            continue
        if not lo <= a < hi or a not in ins:
            exits += 1   # a branch out of the function (a tail call): AAPCS64, no value of x16 / x17 passes
            continue
        seen.add(a)
        x = ins[a]
        rd, wr = regs(x)
        if rd & SCRATCH:
            reads.append(a)
            continue
        if wr & SCRATCH:
            continue
        m = x.mnemonic
        if m in ('ret', 'retaa', 'retab'):
            exits += 1
            continue
        if m in ('bl', 'blr', 'blraa', 'blrab', 'blraaz', 'blrabz'):
            calls += 1   # the callee and a linker veneer may write x16 / x17: nothing after the call can read a value of ours
            continue
        if m in ('br', 'braa', 'brab', 'braaz', 'brabz'):
            indirect += 1
            continue
        if m == 'b':
            todo.append(branch_target(x))
            continue
        if m.startswith('b.') or m in ('cbz', 'cbnz', 'tbz', 'tbnz'):
            todo.append(branch_target(x))
        todo.append(a + 4)
    return seen, calls, exits, indirect, reads


def stores_into(R, lo, hi, B, size):
    """A straight walk over main+lo..hi: [(address, offset in the block, value stored or register name)] for every store
    whose address is the block's page from an adrp (plus an add) and falls in [B, B + size); and the loads likewise."""
    page, known, consts, out, loads = B & ~0xfff, {}, {}, [], []
    for x in md.disasm(R[lo:hi], lo):
        m, ops = x.mnemonic, x.operands
        wr = {x.reg_name(r) for r in x.regs_access()[1]}
        name0 = x.reg_name(ops[0].reg) if ops and ops[0].type == A.ARM64_OP_REG else None
        new_known, new_const = {}, {}
        if m == 'adrp' and ops[1].imm == page:
            new_known[name0[1:]] = page
        elif m == 'add' and len(ops) == 3 and ops[1].type == A.ARM64_OP_REG and x.reg_name(ops[1].reg)[1:] in known \
                and ops[2].type == A.ARM64_OP_IMM and ops[2].shift.type == 0:
            new_known[name0[1:]] = known[x.reg_name(ops[1].reg)[1:]] + ops[2].imm
        elif m in ('mov', 'movz') and len(ops) == 2 and ops[1].type == A.ARM64_OP_IMM:
            new_const[name0[1:]] = ops[1].imm
        mem = ops[-1] if ops and ops[-1].type == A.ARM64_OP_MEM else None
        if mem is not None and not mem.mem.index and x.reg_name(mem.mem.base)[1:] in known and m[:2] in ('st', 'ld'):
            ea = known[x.reg_name(mem.mem.base)[1:]] + mem.mem.disp
            regs_ = [o for o in ops[:-1] if o.type == A.ARM64_OP_REG]
            r0 = x.reg_name(regs_[0].reg) if regs_ else 'w'
            width = 1 if m.endswith('b') and m not in ('stp', 'ldp') else 2 if m.endswith('h') else \
                {'x': 8, 'd': 8, 'q': 16, 'w': 4, 's': 4, 'h': 2, 'b': 1}.get(r0[0], 4)
            for k, o in enumerate(regs_ if m in ('stp', 'ldp') else regs_[:1]):
                a = ea + k * width
                if a < B + size and a + width > B:
                    rn = x.reg_name(o.reg)
                    if m.startswith('st'):
                        out.append((x.address, a - B, 0 if rn in ('wzr', 'xzr') else consts.get(rn[1:], rn)))
                    else:
                        loads.append((x.address, a - B, m, rn))
        for r in wr:
            known.pop(r[1:], None)
            consts.pop(r[1:], None)
        known.update(new_known)
        consts.update(new_const)
    return out, loads


def analyse(P, R, FIX, SRC, MOD, FN, quiet=False, census=None):
    """All checks on the dump's image P, the rewrite R (bytes) and the C source text SRC; returns the failed checks by tag.
    census: a dict filled with what the selftest needs (the references and the block's readers)."""
    fails = []
    census = {} if census is None else census

    def check(ok, tag, what):
        if not quiet:
            print(('ok    ' if ok else 'FAIL  ') + what)
        if not ok:
            fails.append(tag)
        return ok

    def say(text):
        if not quiet:
            print(text)

    def cdef(name):
        m = re.search(r'#define %s (0x[0-9a-fA-F]+|[0-9]+)(?:ULL|u)?\b' % name, SRC)
        if not m:
            raise SystemExit(f'{name} not in the C file')
        return int(m.group(1), 0)

    def csha(name):
        m = re.search(r'#define %s "([0-9a-f]{64})"' % name, SRC)
        if not m:
            raise SystemExit(f'{name} not in the C file')
        return m.group(1)

    C = {k: cdef(k) for k in ('SW5_TEXT_END', 'SW5_RO_OFF', 'SW5_FRAME_BLOCK', 'SW5_BLOCK_N', 'SW5_BLOCK_FPS', 'SW5_BLOCK_END',
                              'SW5_BLOCK_INIT', 'SW5_TX_N2', 'SW5_TX_N2_END', 'SW5_TEXT_FREE', 'SW5_N2_SITE_WORD',
                              'SW5_N2_WORDS', 'SW5_N2_STRIDE', 'SW5_PG_FORCE_N2', 'SW5_PG_RUNS1', 'SW5_PG_RUNS2')}
    SITES = [tuple(int(x, 16) for x in m) for m in
             re.findall(r'\{(0x[0-9a-f]+)ULL, (0x[0-9a-f]+)u, (0x[0-9a-f]+)ULL, SW5_PG_RUNS[12], SW5_N2_FN[12]_SHA256', SRC)]
    check(len(SITES) == 2, 'source', f'the C file names 2 sites ({len(SITES)} found)')
    SHA = [csha('SW5_N2_FN1_SHA256'), csha('SW5_N2_FN2_SHA256')]

    TEXT_END, RO_OFF, DATA_OFF = (int(FIX[k], 16) for k in ('TEXT_END', 'RO_OFF', 'DATA_OFF'))
    check(TEXT_END == MOD.text_end == C['SW5_TEXT_END'], 'layout', f'TEXT_END {TEXT_END:#x} = the NSO text size = SW5_TEXT_END')
    check(RO_OFF == MOD.segments[1][0] == C['SW5_RO_OFF'], 'layout', f'RO_OFF {RO_OFF:#x} = the NSO read-only start = SW5_RO_OFF')
    check(DATA_OFF == MOD.segments[2][0], 'layout', f'DATA_OFF {DATA_OFF:#x} = the NSO data start')
    D_END = MOD.segments[2][0] + MOD.segments[2][1]

    # ---- the veneers' padding, the text padding table and the data page
    STUB = (TEXT_END + 15) & ~15
    STRIDE, NW = C['SW5_N2_STRIDE'], C['SW5_N2_WORDS']
    VEND = STUB + 2 * STRIDE
    check(NW * 4 <= STRIDE, 'layout', f'a veneer ({NW} words) fits its stride {STRIDE:#x}')
    check(VEND <= RO_OFF and VEND <= (TEXT_END + 0xfff) & ~0xfff, 'layout',
          f'veneers [{STUB:#x}, {VEND:#x}) below RO_OFF and the next 4 KiB page ({RO_OFF - TEXT_END:#x} bytes of padding)')
    check(C['SW5_TX_N2'] == STUB and C['SW5_TX_N2_END'] == VEND and C['SW5_TEXT_FREE'] == VEND and C['SW5_TEXT_FREE'] <= RO_OFF, 'textgap',
          f'the text padding table: the veneers\' row [{C["SW5_TX_N2"]:#x}, {C["SW5_TX_N2_END"]:#x}) = the veneers, the next patch '
          f'from SW5_TEXT_FREE {C["SW5_TEXT_FREE"]:#x} ({RO_OFF - C["SW5_TEXT_FREE"]:#x} bytes free to RO_OFF)')
    check(not any(R[TEXT_END:RO_OFF]) and not any(P[TEXT_END:RO_OFF]), 'padding', 'the padding [TEXT_END, RO_OFF) is zero in the dump and the rewrite')
    # every direct branch of the text by its target (b / bl, b.cond / cbz / cbnz, tbz / tbnz); none may land in [TEXT_END, RO_OFF)
    refs, into = {}, 0
    for k, w in enumerate(struct.unpack_from('<%dI' % (TEXT_END // 4), R, 0)):
        a = 4 * k
        if w & 0x7c000000 == 0x14000000:
            t, kind = a + (((w & 0x3ffffff) ^ 0x2000000) - 0x2000000) * 4, 'bl' if w & 0x80000000 else 'b'
        elif w & 0xff000010 == 0x54000000 or w & 0x7e000000 == 0x34000000:
            t, kind = a + ((((w >> 5) & 0x7ffff) ^ 0x40000) - 0x40000) * 4, 'cond'
        elif w & 0x7e000000 == 0x36000000:
            t, kind = a + ((((w >> 5) & 0x3fff) ^ 0x2000) - 0x2000) * 4, 'cond'
        else:
            continue
        into += TEXT_END <= t < RO_OFF
        refs.setdefault(t, []).append((a, kind))
    census['refs'] = refs
    mod0 = struct.unpack_from('<I', P, 4)[0]
    dyn = mod0 + struct.unpack_from('<i', P, mod0 + 4)[0]
    tags = {}
    for p in range(dyn, dyn + 16 * 4096, 16):
        t, v = struct.unpack_from('<qQ', P, p)
        if t == 0:
            break
        tags.setdefault(t, v)
    relative = [struct.unpack_from('<q', P, p + 16)[0] for p in range(tags[7], tags[7] + tags[8], 24)
                if struct.unpack_from('<Q', P, p + 8)[0] & 0xffffffff == 1027]
    rel_into = sum(TEXT_END <= t < RO_OFF for t in relative)
    check(not into and not rel_into, 'padding', f'no direct branch ({into}) and no RELATIVE relocation ({rel_into}) targets the padding')
    PAGE = (len(R) + 0x3fff) & ~0x3fff
    for i in range(2):
        pages = (PAGE >> 12) - ((STUB + i * STRIDE) >> 12)
        check(-(1 << 20) <= pages < (1 << 20) and not PAGE & 0xfff, 'layout', f'veneer {i + 1}: data page main+{PAGE:#x} in ADRP reach ({pages} pages)')
    words = (C['SW5_PG_FORCE_N2'], C['SW5_PG_RUNS1'], C['SW5_PG_RUNS2'])
    check(max(words) + 4 <= 0x4000 and len(set(words)) == 3 and all(o % 4 == 0 and not (o < 0x3c and o + 4 > 0x38) for o in words), 'page',
          f'page words +{words[0]:#x} / +{words[1]:#x} / +{words[2]:#x}: aligned, distinct, inside the 16 KiB page, clear of aspect_patch.h\'s +0x38')

    # ---- the sites, their functions, the free registers, the callers
    FN_START = [s for s, _ in FN]

    def fn_of(a):
        k = bisect.bisect_right(FN_START, a) - 1
        return FN[k] if k >= 0 and FN[k][0] <= a < FN[k][1] else None

    dis_cache = {}

    def dis(f):   # {address: insn} of the function f = (start, end) in the rewrite
        if f not in dis_cache:
            dis_cache[f] = {x.address: x for x in md.disasm(R[f[0]:f[1]], f[0])}
        return dis_cache[f]

    for i, (fn, size, site) in enumerate(SITES):
        tag = f'site {i + 1} main+{site:#x}'
        f = fn_of(site)
        if not check(f == (fn, fn + size), f'site{i + 1}', f'{tag}: its function (.eh_frame) is main+{fn:#x}, {size:#x} bytes (the C file\'s)'):
            say(f'      .eh_frame says {f and (hex(f[0]), hex(f[1] - f[0]))}')
            continue
        check(P[fn:fn + size] == R[fn:fn + size], f'rewrite{i + 1}', f'{tag}: the rewrite changed no word of main+{fn:#x}')
        word = struct.unpack_from('<I', R, site)[0]
        ins = dis(f)
        check(len(ins) == size // 4, f'site{i + 1}', f'{tag}: the function disassembles whole ({len(ins)} instructions)')
        s = ins.get(site)
        check(word == C['SW5_N2_SITE_WORD'] and s is not None and (s.mnemonic, s.op_str) == ('ldr', 'w8, [x8, #4]'), f'site{i + 1}',
              f'{tag}: {s.mnemonic if s else "?"} {s.op_str if s else ""} = SW5_N2_SITE_WORD')
        prev = ins.get(site - 4)
        check(prev is not None and prev.mnemonic == 'cbz' and prev.op_str.startswith('x8,'), f'site{i + 1}',
              f'{tag}: right after the game\'s null check of x8 ({prev.mnemonic if prev else "?"} {prev.op_str.split(",")[0] if prev else ""})')
        formula = [(ins[site + 4 * k].mnemonic, ins[site + 4 * k].op_str.split(',')[0]) for k in range(1, 5) if site + 4 * k in ins]
        check(formula == [('cmp', 'w8'), ('csinc', 'w9'), ('cmp', 'w8'), ('csel', 'w8')], f'site{i + 1}',
              f'{tag}: N = mode 2 / 3 as they are, else 1 (cmp w8,#3; csinc; cmp w8,#2; csel), P1A-F 2.2')
        named = [a for a, x in ins.items() if names_scratch(x)]
        check(not named, f'regs_a{i + 1}', f'{tag}: (a) no instruction of the function names x16 / x17 ({len(named)} do)')
        seen, calls, exits, indirect, reads = walk(ins, fn, fn + size, site + 4)
        check(not reads, f'regs_b{i + 1}', f'{tag}: (b) the walk from main+{site + 4:#x} reads x16 / x17 nowhere before a write, call or exit '
                                           f'({len(seen)} instructions, {calls} calls, {exits} exits, {indirect} indirect branches)')
        # the callers: from each return of the function, through tail callers
        todo, done, returns, tails, through_ptr, bad, deep = [(fn, 0)], set(), 0, set(), 0, [], 0
        while todo:
            t, depth = todo.pop()
            if t in done:
                continue
            done.add(t)
            through_ptr += relative.count(t)
            for a, kind in refs.get(t, []):
                g = fn_of(a)
                if g is None:
                    bad.append(a)
                    continue
                if kind == 'bl':
                    returns += 1
                    *_, r_reads = walk(dis(g), g[0], g[1], a + 4)
                    bad += r_reads
                elif depth < 4:   # a tail call: the function returns to g's callers
                    tails.add(g[0])
                    todo.append((g[0], depth + 1))
                else:
                    deep += 1
        census[f'callers{i + 1}'] = sorted(done)
        check(not bad and not deep, f'callers{i + 1}', f'{tag}: the callers read x16 / x17 nowhere before a write, call or exit after main+{fn:#x} returns '
              f'({returns} returns walked, {len(tails)} tail-calling functions, {through_ptr} RELATIVE relocations: calls through a pointer)'
              + (f'; reads at {", ".join(f"main+{a:#x}" for a in bad)}' if bad else '') + (f'; {deep} tail calls deeper than 4' if deep else ''))
        digest = hashlib.sha256(R[fn:fn + size]).hexdigest()
        say(f'      SW5_N2_FN{i + 1}_SHA256 "{digest}"')
        check(digest == SHA[i], f'sha{i + 1}', f'{tag}: SHA-256 of main+{fn:#x} (rewritten words, site as the game has it) = the C file\'s SW5_N2_FN{i + 1}_SHA256')
        check(-(1 << 27) <= STUB + i * STRIDE - site < (1 << 27), 'layout', f'{tag}: b <veneer> in reach ({STUB + i * STRIDE - site:#x})')

    # ---- the frame-rate block
    B = C['SW5_FRAME_BLOCK']
    check(DATA_OFF <= B and B + C['SW5_BLOCK_END'] <= D_END, 'block', f'block main+{B:#x} in .data [{DATA_OFF:#x}, {D_END:#x}) (file-backed: not .bss)')
    check(R[DATA_OFF:D_END] == P[DATA_OFF:D_END], 'block', 'the rewrite keeps .data as the dump has it (same offsets)')
    if SITES:
        fn1, size1, _ = SITES[0]
        code = list(md.disasm(R[fn1:fn1 + size1], fn1))
        stores = {}
        for k, x in enumerate(code[:-1]):
            if x.mnemonic == 'adrp' and x.operands[1].imm == B & ~0xfff:
                base = x.operands[0].reg
                for y in code[k + 1:k + 5]:   # the str that uses this adrp's register, before anything writes it again
                    if y.mnemonic == 'str' and y.operands[1].type == A.ARM64_OP_MEM and y.operands[1].mem.base == base:
                        stores[(B & ~0xfff) + y.operands[1].mem.disp - B] = (y.address, y.reg_name(y.operands[0].reg))
                        break
                    if base in y.regs_access()[1]:
                        break
        n_off, f_off = C['SW5_BLOCK_N'], C['SW5_BLOCK_FPS']
        check(stores.get(0, (0, ''))[1] == 'w8' and stores.get(n_off, (0, ''))[1] == 'w8', 'block',
              f'main+{fn1:#x} writes N (w8) to block +0 (main+{stores.get(0, (0,))[0]:#x}) and +{n_off:#x} '
              f'(main+{stores.get(n_off, (0,))[0]:#x}): the address the log reads')
        check(f_off in stores, 'block', f'main+{fn1:#x} writes block +{f_off:#x} (fps as an int, main+{stores.get(f_off, (0,))[0]:#x})')

    # ---- every writer of the block: the functions with an adrp of its page (the walk follows nothing else)
    writers, readers, holders = {}, [], set()
    for k, w in enumerate(struct.unpack_from('<%dI' % (TEXT_END // 4), R, 0)):
        if w & 0x9f000000 == 0x90000000:
            imm = ((w >> 5) & 0x7ffff) << 2 | (w >> 29) & 3
            if (4 * k & ~0xfff) + ((imm ^ 0x100000) - 0x100000) * 0x1000 == B & ~0xfff:
                g = fn_of(4 * k)
                holders.add(g if g else (4 * k & ~0xfff, min((4 * k & ~0xfff) + 0x1000, TEXT_END)))   # no FDE: its page
    for lo, hi in sorted(holders):
        st, ld = stores_into(R, lo, min(hi, TEXT_END), B, C['SW5_BLOCK_END'])
        if st:
            writers[lo] = st
        readers += [(lo,) + r for r in ld]
    census['readers'] = readers
    INIT = C['SW5_BLOCK_INIT']
    init_vals = {off: v for _, off, v in writers.get(INIT, [])}
    fn1 = SITES[0][0] if SITES else None
    check(sorted(writers) == sorted([fn1, INIT]), 'writers',
          f'the block\'s writers in main\'s text: {", ".join(f"main+{w:#x} ({len(v)} stores)" for w, v in sorted(writers.items()))} '
          f'= the site 1 function and SW5_BLOCK_INIT ({len(holders)} functions take the page with adrp; {len(readers)} loads from the block)')
    check(init_vals == INIT_BLOCK, 'writers', f'main+{INIT:#x} stores the constants '
          + '{' + ', '.join(f'+{o:#x}: {v:#x}' if isinstance(v, int) else f'+{o:#x}: {v}' for o, v in sorted(init_vals.items())) + '}'
          + ' = {1, 60.0, 1, 60, 60.0}')
    init_refs = [(a, kind) for a, kind in refs.get(INIT, [])]
    check(init_refs == INIT_CALLERS and not relative.count(INIT), 'writers',
          f'main+{INIT:#x} has one caller ({", ".join(f"{k} at main+{a:#x}" for a, k in init_refs)}) and {relative.count(INIT)} RELATIVE relocations')
    rel_block = sum(B <= t < B + C['SW5_BLOCK_END'] for t in relative)
    check(not rel_block, 'writers', f'no RELATIVE relocation points into the block ({rel_block})')
    return fails


MOD = nso.read(args.main)
P = bytes(MOD.image) + bytes(MOD.bss)             # the dump's main as patch_nso builds it (segments, then bss)
RW = Path(args.rewritten)
R = (RW / 'main.patched.bin').read_bytes()
report = json.loads((RW / 'phase12-validation.json').read_text(encoding='utf-8'))
FIX = dict(l[2:].split() for l in (RW / 'main.fixups.tsv').read_text().splitlines() if l.startswith('# '))
SRC = Path(args.source).read_text(encoding='utf-8')
FN = sorted(nso_code.fde_ranges(P))
head = []
if MOD.build_id[:0x10].hex() != BUILD:
    head.append(f'build ID {MOD.build_id[:0x10].hex()} is not {BUILD} (main, v196608)')
if hashlib.sha256(R).hexdigest() != report['module_file_sha256']['rewritten/main.patched.bin']:
    head.append('main.patched.bin is not the validated rewrite (phase12-validation.json)')
print(('FAIL  ' + '\nFAIL  '.join(head)) if head else f'ok    build ID {BUILD} (main, v196608); main.patched.bin is the validated rewrite')

if not args.selftest:
    fails = head + analyse(P, R, FIX, SRC, MOD, FN)
    print(f'\n{"FAIL" if fails else "PASS"}: {len(fails)} failed')
    sys.exit(1 if fails else 0)


# ---- --selftest: each change must make exactly the expected checks fail
def put(img, off, word):
    b = bytearray(img)
    struct.pack_into('<I', b, off, word)
    return bytes(b)


ADD_X9_X17 = 0x91000229          # add x9, x17, #0   (reads x17)
MOV_X16_ZR = 0xd2800010          # mov x16, #0       (writes x16)
ADD_X10_X16 = 0x9100020a         # add x10, x16, #0  (reads x16)
NOP = 0xd503201f
S1, S2 = 0x1240ddc, 0xdc0734
F2 = 0xdc0600
CENSUS = {}
assert not analyse(P, R, FIX, SRC, MOD, FN, quiet=True, census=CENSUS), 'the unchanged inputs must pass first'
# a call of function 2 from a function outside both, and a call of one of its tail callers
fn_ranges = sorted(FN)
starts = [s for s, _ in fn_ranges]


def fn_start(a):
    return fn_ranges[bisect.bisect_right(starts, a) - 1][0]


call_f2 = next(a for a, kind in CENSUS['refs'][F2] if kind == 'bl' and fn_start(a) not in (F2, 0x1240d10))
tail = next(t for t in CENSUS['callers2'] if t != F2)
call_tail = next(a for a, kind in CENSUS['refs'][tail] if kind == 'bl')
# a 32-bit load of the block's N in a function that is neither writer nor function 2, made a store
reader = next(a for f, a, off, m, rn in CENSUS['readers'] if off == 8 and m == 'ldr' and rn.startswith('w') and f not in (0x1240d10, 0xf7cd40, F2)
              and struct.unpack_from('<I', R, a)[0] & 0xffc00000 == 0xb9400000)
print(f'      selftest sites: a call of function 2 main+{call_f2:#x}, a call of tail caller main+{tail:#x} at main+{call_tail:#x}, '
      f'a load of N main+{reader:#x}')
CONTROLS = [
    ('none', P, R, SRC, set()),
    # main+0x1240e00 / +0x1240e04 (mov w9,#0x3c / udiv): on site 1's path past the formula's b, outside every other check
    ('x17 read after site 1', P, put(R, S1 + 0x24, ADD_X9_X17), SRC, {'regs_a1', 'regs_b1', 'rewrite1', 'sha1'}),
    ('x16 written, then read', P, put(put(R, S1 + 0x24, MOV_X16_ZR), S1 + 0x28, ADD_X10_X16), SRC, {'regs_a1', 'rewrite1', 'sha1'}),
    ('site 1 constant 4 bytes off', P, R, SRC.replace('0x1240ddcULL', '0x1240de0ULL', 1), {'site1'}),
    ('a word of function 2 changed', P, put(R, F2 + 0x10, NOP), SRC, {'rewrite2', 'sha2'}),
    ('a padding word', P, put(R, 0x145b5e0 + 0x40, NOP), SRC, {'padding'}),
    ('a branch into the padding', P, put(R, 0x1000, 0x14000000 | ((0x145b5e0 - 0x1000) >> 2)), SRC, {'padding'}),
    ('a cbz into the padding', P, put(R, 0x1450000, 0x34000000 | ((0x145b600 - 0x1450000) >> 2) << 5), SRC, {'padding'}),
    ('a page word on +0x38', P, R, SRC.replace('#define SW5_PG_RUNS2 0x48u', '#define SW5_PG_RUNS2 0x38u', 1), {'page'}),
    ('the block +8 store gone', P, put(R, 0x1240e1c, NOP), SRC, {'block', 'rewrite1', 'sha1'}),
    ('the text table\'s free start inside the veneers', P, R,
     SRC.replace('#define SW5_TEXT_FREE 0x145b660ULL', '#define SW5_TEXT_FREE 0x145b640ULL', 1), {'textgap'}),
    ('x17 read at the return of a call of function 2', P, put(R, call_f2 + 4, ADD_X9_X17), SRC, {'callers2'}),
    ('x16 read at the return of a call of a tail caller', P, put(R, call_tail + 4, ADD_X10_X16), SRC, {'callers2'}),
    ('a third writer of the block', P, put(R, reader, struct.unpack_from('<I', R, reader)[0] & ~0x400000), SRC, {'writers'}),
]
bad = 0
for name, p, r, src, want in CONTROLS:
    got = set(analyse(p, r, FIX, src, MOD, FN, quiet=True))
    ok = got == want
    print(('ok    ' if ok else 'FAIL  ') + f'selftest {name}: failed {sorted(got) or "nothing"}' + ('' if ok else f', wanted {sorted(want)}'))
    bad += not ok
print(f'\n{"FAIL" if bad or head else "PASS"}: selftest {len(CONTROLS) - bad} of {len(CONTROLS)}')
sys.exit(1 if bad or head else 0)
