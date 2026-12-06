"""The language comparisons of Samurai Warriors 5 1.03 (overlay/runtime/sw5_hle.c, settings; docs/DESIGN-SW5.md S13,
section 11 #28; docs/review/track-p1rest.md, review items 1 and 2): every call main makes to nn::settings' two operator==,
the Language each one compares with, and what SDK 10.6.0's own operator== does, checked offline and read only against
the dump's exefs (main and sdk, read with nxnative's nso.read, which checks the segment hashes).

  imports  main's JUMP_SLOT relocations of oe::GetDesiredLanguage, LanguageCode::Make and both operator==, one PLT stub
           each (adrp x16 / ldr x17,[x16,#slot]);
  census   the direct calls (bl / b) of each stub by function (.eh_frame): GetDesiredLanguage 5 in 4 functions,
           operator==(Language, LanguageCode) 16 (main+0xbd5700), operator==(LanguageCode, Language) 32 (main+0xc10f60
           15, main+0xc9a0b0 15, main+0xf7cd40 2), Make 3; no RELATIVE relocation names a stub;
  values   the Language each call compares with: a straight walk over each calling function (registers that hold a
           constant, an address in main or an offset from sp; the stack words stored from them; a call clears x0-x18)
           reads the word the call's Language pointer (x0 for operator==(Language, LanguageCode), x1 for the other)
           points at. main+0xf7cd40 (the game's initialisation, after GetDesiredLanguage): 0 then 16; main+0xbd5700:
           0..15; main+0xc10f60 (from the table main+0x1add27c copied to its stack): 0..14; main+0xc9a0b0: 0..14;
  sdk      both operator== of SDK 10.6.0 (sdk+0x35ef90, sdk+0x35f100): the call LanguageCode::Make makes too (the set
           service's MakeLanguageCode; the other call of each is the SDK's abort when that fails), then the code's
           bytes +0..+7 each loaded and compared, one cset w0, eq: equal only when all 8 bytes are, so no second
           spelling of a script is equal.
Conclusion printed: with "zh-Hant" (services.c's answer for every language but ja) the initialisation's compare with 16
is equal and none of the ladders' is; "ja" is equal to Language 0 in each.
--selftest runs the checks again on changed copies (in memory), each of which must fail exactly where it should: the
initialisation's 16 made 11, a ladder constant changed, the SDK's compare of byte +7 gone, one more call of a stub.
Prints names, addresses, counts and Language numbers only: no code bytes, no game content. Exit status 1 if a check fails.

usage (Windows host, Python 3.12 with capstone 5 and lz4 in the user site; -B keeps __pycache__ out of nxnative):
    python -B native-harmonyos/sw5/lang_calls_sw5.py [--exefs <update/exefs>] [--tools <nxnative dm/tools>] [--selftest]
"""
import argparse
import bisect
import os
import struct
import sys
from pathlib import Path

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
ap.add_argument('--exefs', default=str(ROOT / 'prepared/sw5/update/exefs'))
ap.add_argument('--tools', default=str(Path(os.environ.get('NXNATIVE') or ROOT.parent / 'nxnative') / 'dm' / 'tools'))   # nxnative's
ap.add_argument('--selftest', action='store_true')
args = ap.parse_args()
sys.path.insert(0, os.path.abspath(args.tools))
import capstone                                   # noqa: E402
from capstone import arm64 as A                   # noqa: E402
import nso                                        # noqa: E402  (nxnative)
import nso_code                                   # noqa: E402  (nxnative)
import nso_syms                                   # noqa: E402  (nxnative)

BUILD = {'main': '9b7a3ac5af1a3b0df6aa1242be1fd43e', 'sdk': 'bbc88b74cd99a89dda01ee7be4691612'}   # update v196608 (1.03)
NAMES = {'desired': '_ZN2nn2oe18GetDesiredLanguageEv',
         'make': '_ZN2nn8settings12LanguageCode4MakeENS0_8LanguageE',
         'is': '_ZN2nn8settingseqERKNS0_8LanguageERKNS0_12LanguageCodeE',        # operator==(Language, LanguageCode)
         'code_is': '_ZN2nn8settingseqERKNS0_12LanguageCodeERKNS0_8LanguageE'}   # operator==(LanguageCode, Language)
CENSUS = {'desired': {0xab44c0: 1, 0xbd5700: 1, 0xc9a0b0: 1, 0xf7cd40: 2},
          'is': {0xbd5700: 16},
          'code_is': {0xc10f60: 15, 0xc9a0b0: 15, 0xf7cd40: 2},
          'make': {0xc9a0b0: 2, 0xcc0120: 1}}
VALUES = {0xf7cd40: [0, 16], 0xbd5700: list(range(16)), 0xc10f60: list(range(15)), 0xc9a0b0: list(range(15))}
INIT, INIT_CALLS = 0xf7cd40, (0xf7d018, 0xf7d03c)
LADDER_TABLE = 0x1add27c
CODES = ["ja", "en-US", "fr", "de", "it", "es", "zh-CN", "ko", "nl", "pt", "ru", "zh-TW", "en-GB", "fr-CA", "es-419", "zh-Hans",
         "zh-Hant", "pt-BR"]   # sw5_hle.c's table (the system's, nn::settings::Language order)
md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
md.detail = True


def relocations(img):
    """[(offset, type, symbol name or None, addend)] of DT_RELA and DT_JMPREL"""
    mod0 = struct.unpack_from('<I', img, 4)[0]
    p, tags = mod0 + struct.unpack_from('<i', img, mod0 + 4)[0], {}
    while True:
        t, v = struct.unpack_from('<qQ', img, p)
        p += 16
        if t == 0:
            break
        tags.setdefault(t, v)
    nsym = struct.unpack_from('<I', img, tags[4] + 4)[0]
    names = []
    for k in range(nsym):   # by the symbol table's own index (the relocations' symbol numbers)
        st_name = struct.unpack_from('<I', img, tags[6] + 24 * k)[0]
        names.append(bytes(img[tags[5] + st_name:img.index(0, tags[5] + st_name)]).decode('latin1'))
    out = []
    for at, size in ((7, 8), (23, 2)):
        for o in range(tags[at], tags[at] + tags[size], 24):
            off, info, add = struct.unpack_from('<QQq', img, o)
            out.append((off, info & 0xffffffff, names[info >> 32] if info >> 32 else None, add))
    return out


def norm(name):   # w20 / x20 -> 20; sp and the zero register by name
    if name in ('wzr', 'xzr'):
        return 'zr'
    if name in ('sp', 'wsp'):
        return 'sp'
    return int(name[1:]) if name[0] in 'wx' and name[1:].isdigit() else name


def walk_values(img, fn, end, stubs):
    """A straight walk over main+fn..end: for each call of a stub, (address, stub kind, the Language word its pointer
    argument points at, or None when the walk cannot tell)."""
    regs, mem, out = {}, {}, []

    def val(insn, op):
        if op.type == A.ARM64_OP_IMM:
            return ('c', op.imm << (op.shift.value if op.shift.type == A.ARM64_SFT_LSL else 0))
        r = norm(insn.reg_name(op.reg))
        return ('c', 0) if r == 'zr' else ('sp', 0) if r == 'sp' else regs.get(r)

    def base_of(insn, op):
        r = norm(insn.reg_name(op.mem.base))
        return ('sp', 0) if r == 'sp' else regs.get(r)

    def put_stack(off, v, width):
        for k in range(width // 4):
            mem[off + 4 * k] = None if v is None or v[0] != 'c' else ('c', (v[1] >> (32 * k)) & 0xffffffff)

    for insn in md.disasm(img[fn:end], fn):
        m, ops = insn.mnemonic, insn.operands
        written = {norm(insn.reg_name(r)) for r in insn.regs_access()[1]}
        new = {}
        if m in ('bl', 'b'):
            t = ops[0].imm
            if t in stubs:
                ptr = regs.get(0 if stubs[t] == 'is' else 1) if stubs[t] in ('is', 'code_is') else None
                word = mem.get(ptr[1]) if ptr and ptr[0] == 'sp' else None
                out.append((insn.address, stubs[t], word[1] if word else None))
            if m == 'bl':
                for r in range(19):
                    regs.pop(r, None)
            continue
        if m == 'blr':
            for r in range(19):
                regs.pop(r, None)
            continue
        if m in ('mov', 'movz') and len(ops) == 2:
            new[norm(insn.reg_name(ops[0].reg))] = val(insn, ops[1])
        elif m == 'adrp':
            new[norm(insn.reg_name(ops[0].reg))] = ('a', ops[1].imm)
        elif m in ('add', 'orr') and len(ops) == 3 and ops[2].type == A.ARM64_OP_IMM:
            b, imm = val(insn, ops[1]), val(insn, ops[2])[1]
            if b and (m == 'add' or (b[0] in ('sp', 'a') and not b[1] & imm)):
                new[norm(insn.reg_name(ops[0].reg))] = (b[0], b[1] + imm if m == 'add' else b[1] | imm)
        elif m in ('ldr', 'ldp') and ops[-1].type == A.ARM64_OP_MEM and not ops[-1].mem.index and '!' not in insn.op_str:
            base, dsts = base_of(insn, ops[-1]), ops[:-1]
            width = 8 if insn.reg_name(dsts[0].reg)[0] == 'x' else 4 if insn.reg_name(dsts[0].reg)[0] == 'w' else 0
            if base and base[0] == 'a' and width:
                for k, d in enumerate(dsts):
                    a = base[1] + ops[-1].mem.disp + k * width
                    if a + width <= len(img):
                        new[norm(insn.reg_name(d.reg))] = ('c', struct.unpack_from('<Q' if width == 8 else '<I', img, a)[0])
            elif base and base[0] == 'sp' and width == 4 and len(dsts) == 1:
                w = mem.get(base[1] + ops[-1].mem.disp)
                if w:
                    new[norm(insn.reg_name(dsts[0].reg))] = w
        elif m in ('str', 'stur', 'stp') and ops[-1].type == A.ARM64_OP_MEM and not ops[-1].mem.index:
            base, srcs = base_of(insn, ops[-1]), ops[:-1]
            width = 8 if insn.reg_name(srcs[0].reg)[0] == 'x' else 4 if insn.reg_name(srcs[0].reg)[0] == 'w' else 0
            if base and base[0] == 'sp' and width and '!' not in insn.op_str:
                for k, s in enumerate(srcs):
                    put_stack(base[1] + ops[-1].mem.disp + k * width, val(insn, s), width)
        for r in written:
            regs.pop(r, None)
        regs.update({k: v for k, v in new.items() if v is not None})
    return out


def analyse(P, S, text_end, quiet=False):
    """All checks on main's image P and the sdk's S; returns the failed checks by tag."""
    fails = []

    def check(ok, tag, what):
        if not quiet:
            print(('ok    ' if ok else 'FAIL  ') + what)
        if not ok:
            fails.append(tag)
        return ok

    rel = relocations(P)
    slot = {k: [o for o, kind, n, _ in rel if kind == 1026 and n == v] for k, v in NAMES.items()}
    check(all(len(v) == 1 for v in slot.values()), 'imports', 'one JUMP_SLOT each: ' + ', '.join(f'{k} main+{v[0]:#x}' for k, v in slot.items() if v))
    words = struct.unpack_from('<%dI' % (text_end // 4), P, 0)
    stubs = {}
    for i in range(len(words) - 1):
        w = words[i]
        if w & 0x9f00001f != 0x90000010 or words[i + 1] & 0xffc003ff != 0xf9400211:   # adrp x16 / ldr x17,[x16,#imm]
            continue
        imm = ((w >> 5) & 0x7ffff) << 2 | (w >> 29) & 3
        page = (4 * i & ~0xfff) + ((imm ^ 0x100000) - 0x100000) * 0x1000
        for k, v in slot.items():
            if v and page + ((words[i + 1] >> 10) & 0xfff) * 8 == v[0]:
                stubs[4 * i] = k
    check(sorted(stubs.values()) == sorted(NAMES), 'imports',
          'one PLT stub each: ' + ', '.join(f'{k} main+{a:#x}' for a, k in sorted(stubs.items(), key=lambda x: x[1])))
    FN = sorted(nso_code.fde_ranges(P))
    starts = [s for s, _ in FN]

    def fn_of(a):
        k = bisect.bisect_right(starts, a) - 1
        return FN[k] if k >= 0 and FN[k][0] <= a < FN[k][1] else None

    found = {k: {} for k in NAMES}
    for i, w in enumerate(words):
        if w & 0x7c000000 == 0x14000000:
            t = 4 * i + (((w & 0x3ffffff) ^ 0x2000000) - 0x2000000) * 4
            if t in stubs:
                f = fn_of(4 * i)
                key = f[0] if f else None
                found[stubs[t]][key] = found[stubs[t]].get(key, 0) + 1
    for k in NAMES:
        got = found[k]
        check(got == CENSUS[k], 'census', f'{k}: {sum(got.values())} calls in {len(got)} functions: '
              + ', '.join(f'main+{f or 0:#x} {n}' for f, n in sorted(got.items(), key=lambda x: x[0] or 0)))
    rel_stub = sum(1 for _, kind, _, add in rel if kind == 1027 and add in stubs)
    check(not rel_stub, 'census', f'no RELATIVE relocation names a stub ({rel_stub})')

    # the Language of each call
    table = list(struct.unpack_from('<15I', P, LADDER_TABLE))
    check(table == list(range(15)), 'ladders', f'main+{LADDER_TABLE:#x}: the 15 Language words main+0xc10f60 copies are {table}')
    for f, want in VALUES.items():
        r = fn_of(f)
        walked = walk_values(P, r[0], r[1], stubs)
        calls = [(a, v) for a, k, v in walked if k in ('is', 'code_is')]
        got = [v for _, v in calls]
        tag = 'init' if f == INIT else 'ladders'
        check(got == want, tag, f'main+{f:#x}: compares with Language {got}' + ('' if got == want else f' (wanted {want})'))
        if f == INIT:
            desired = [a for a, k, _ in walked if k == 'desired']
            check([a for a, _ in calls] == list(INIT_CALLS) and bool(desired) and min(desired) < INIT_CALLS[0], 'init',
                  f'main+{f:#x}: GetDesiredLanguage first at main+{min(desired or [0]):#x}, then the compares at '
                  + ', '.join(f'main+{a:#x}' for a, _ in calls))

    # the SDK's own operator==
    d = nso_syms.defined(S)
    make = d.get(NAMES['make'])
    # each of the three: two calls, the set service's MakeLanguageCode, then (its result not 0) the SDK's abort
    make_calls = [x.operands[0].imm for x in md.disasm(S[make[0]:make[0] + make[1]], make[0]) if x.mnemonic == 'bl'] if make else []
    check(len(make_calls) == 2, 'sdk', f'sdk LanguageCode::Make (sdk+{make[0] if make else 0:#x}) makes the code with a call '
          f'(sdk+{make_calls[0] if make_calls else 0:#x}; sdk+{make_calls[-1] if make_calls else 0:#x} on its failure)')
    for k, code_reg in (('is', 1), ('code_is', 0)):
        at = d.get(NAMES[k])
        if not check(at is not None, 'sdk', f'sdk defines {k}'):
            continue
        ins = list(md.disasm(S[at[0]:at[0] + at[1]], at[0]))
        bls = [x.operands[0].imm for x in ins if x.mnemonic == 'bl']
        keep = [x for x in ins if x.mnemonic == 'mov' and x.op_str == f'x19, x{code_reg}']   # the code's pointer kept in x19
        loads = sorted(x.operands[1].mem.disp for x in ins if x.mnemonic == 'ldrb' and x.reg_name(x.operands[1].mem.base) == 'x19')
        csets = [x for x in ins if x.mnemonic == 'cset' and x.op_str == 'w0, eq']
        check(bool(keep) and bls == make_calls and loads == list(range(8)) and len(csets) == 1, 'sdk',
              f'sdk {k} (sdk+{at[0]:#x}, {at[1]:#x} bytes): the Language made into its code (sdk+{bls[0] if bls else 0:#x}, as Make), '
              f'then the code\'s bytes {loads} loaded and compared, {len(csets)} cset w0, eq')

    if not quiet and not fails:
        print(f'      so: "zh-Hant" is equal to Language {CODES.index("zh-Hant")} at main+{INIT_CALLS[1]:#x} (the initialisation) '
              f'and to none of the ladders\' 0..15 / 0..14; "ja" to Language 0 in each')
    return fails


MOD_MAIN = nso.read(Path(args.exefs) / 'main')
MOD_SDK = nso.read(Path(args.exefs) / 'sdk')
head = [f'{n} build ID {m.build_id[:16].hex()} is not {BUILD[n]}' for n, m in (('main', MOD_MAIN), ('sdk', MOD_SDK))
        if m.build_id[:16].hex() != BUILD[n]]
print(('FAIL  ' + '\nFAIL  '.join(head)) if head else f'ok    main {BUILD["main"]}, sdk {BUILD["sdk"]} (v196608)')
P0, S0, TEXT_END = bytes(MOD_MAIN.image), bytes(MOD_SDK.image), MOD_MAIN.text_end
if not args.selftest:
    fails = head + analyse(P0, S0, TEXT_END)
    print(f'\n{"FAIL" if fails else "PASS"}: {len(fails)} failed')
    sys.exit(1 if fails else 0)


# ---- --selftest: each change must make exactly the expected checks fail
def put(img, off, word):
    b = bytearray(img)
    struct.pack_into('<I', b, off, word)
    return bytes(b)


def imm16(img, off, value):   # the mov wN,#imm at off (a movz or an orr) made movz wN,#value
    return put(img, off, 0x52800000 | value << 5 | struct.unpack_from('<I', img, off)[0] & 0x1f)


IS_STUB = 0x145ac00
CONTROLS = [
    ('none', P0, S0, set()),
    ('the initialisation compares with 11, not 16', imm16(P0, 0xf7d028, 11), S0, {'init'}),
    ('a ladder constant changed (main+0xbd5700, 7 -> 16)', imm16(P0, 0xbd5804, 16), S0, {'ladders'}),
    ('the SDK\'s compare of byte +7 gone', P0, put(S0, 0x35f028, 0xd503201f), {'sdk'}),
    ('one more call of a stub', put(P0, 0x1000, 0x94000000 | ((IS_STUB - 0x1000) >> 2)), S0, {'census'}),
]
bad = 0
for name, p, s, want in CONTROLS:
    got = set(analyse(p, s, TEXT_END, quiet=True))
    ok = got == want
    print(('ok    ' if ok else 'FAIL  ') + f'selftest {name}: failed {sorted(got) or "nothing"}' + ('' if ok else f', wanted {sorted(want)}'))
    bad += not ok
print(f'\n{"FAIL" if bad or head else "PASS"}: selftest {len(CONTROLS) - bad} of {len(CONTROLS)}')
sys.exit(1 if bad or head else 0)
