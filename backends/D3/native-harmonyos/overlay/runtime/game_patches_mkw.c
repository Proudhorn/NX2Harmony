/* Mario Kart World 1.8.0 (Switch 2, v917504, title 0400C3F00006E000): the game-code patch file of the shared runtime
   (runtime/game_patches.h), in place of Ocarina of Time's game_patches_oot.c (build_ohos.py --version mkw917504,
   prepare_guest.sh mkw917504). A Switch 2 game (GAME_NS2): no output-size override, no aspect patch.
   As OoT's, the patch goes into main's text when the text is exported (native-harmonyos/prepare_guest.sh mkw917504,
   tools/export_text.c, compiled with TOTK_OHOS_EXPORT: CODE_AT_BUILD 0 writes it) and the device only checks it
   (TOTK_OHOS: CODE_AT_BUILD 1). The export links this file with tools/export_text.c alone: nothing here may use more of
   the runtime than runtime_fail, host_sha256 (code_guard.h) and libc.
     - the frame interval from the host (patch_frame_step below): docs/review/frame-step-v917504.md 5.3 and
       docs/DESIGN-MKW.md 4.5, after seedds/nxnative's dm/games/0400C3F00006E000/patches.py frame_step (MIT) and
       game_patches_oot.c patch_frame_step / runtime_frame_step_update. */
#include "game_patches.h"
#include "code_guard.h"
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(CODE_AT_BUILD)   /* a host test (native-harmonyos/mkw/review/fstep_trampoline_test.py) builds both forms */
#if defined(TOTK_OHOS)
#define CODE_AT_BUILD 1   /* the phone: main's text comes from the signed libtotk_guest.so, the export wrote the words */
#else
#define CODE_AT_BUILD 0   /* the export (tools/export_text.c, TOTK_OHOS_EXPORT) writes them into main's text */
#endif
#endif

/* ---- Frame interval ----
   Once a frame the framework's function at main+0x69cbb0 (0x28c bytes, 163 words; x19 the framework object) picks the
   frame's interval in vsyncs (frame-step-v917504.md 2): the frame mode [x19+0x210], loaded at +0xa4 (main+0x69cc54), is
   1 = interval 1, 2 = interval 2 (the game's own 30 fps mode), 0 = 1 or 2 from the frame's CPU time (+0xa8 cbnz w8 goes
   to +0x20c for a set mode); every path joins at +0x140 (main+0x69ccf0, str w8,[x19,#0x214]), after which the function
   adds the interval to the game's vsync count and the next frame sets it as the present interval. Other code reads only
   "mode == 2" (main+0x370010 picks 2.0 or 1.0, main+0x293ed0 60 or 120; ibid. 0.3, 2), so an interval of 2 under mode
   0 would run those parts at half speed (an inference, ibid. 6.3): the 30 fps default therefore sets the game's own
   mode 2, not the interval alone (ibid. 5.2).
   The site branches to a trampoline in the text padding after TEXT_END: (text_end + 15) & ~15, main+0x2bb2a40 in this
   build, 368 zero words below the read-only data at main+0x2bb3000 (ibid. 5.3). Its words are nxnative's 20
   (patches.py:18-37, v0) with the ADRP and the two branches out encoded for this build (site and join each 4 bytes
   later than v0's, ibid. 3) and two insertions before the mode load: a run count, and "+0x38 set: 2 into
   [x19+0x210]" (ibid. 5.3), so the mode read next is 2 and the game's own 30 fps path runs: interval 2, the step the
   game fixed published as 2. The second insertion ends with "+0x28 set as well: 2 into [x19+0x228]", what the game's
   own setter main+0x2d1c80 writes there with mode 2 (else 3; str w9,[x8,#0x228], a word; who reads it is not known,
   ibid. 2, 6.4): off unless TOTK_OHOS_MKW_FW228=1, a page word so that P4 can try it on the phone without a new export
   (docs/DESIGN-MKW.md 8.3 "P4"). nxnative's cap (at most 2: the game's own intervals) stays.
   Free registers (ibid. 2, last row, on the original words; MKW_FS_FN_SHA256_REWRITTEN below names the rewritten words
   the check holds for): no instruction of the function uses x16 / x17; x8 is loaded at the site; NZCV is dead at both
   exits (every path from +0xa8 and from +0x140 writes the flags or calls before it reads them). The trampoline writes
   only x8, x16, x17, NZCV, [x19+0x210] (forced mode), [x19+0x228] (forced mode with +0x28 set) and its page.
   Data page: main's private 16 KiB after the image ((file_size + 0x3fff) & ~0x3fff; loader.c:277,310,334 give main
   this page, zero at load), nxnative's state-page offsets (patches.py:19-34) plus three words (ibid. 5.3; +0x28 is
   one nxnative's state page leaves free too: dm/host/loader.c:323-360 and dm/gfx/nvn/hle_nvn.c:1975-2065 use +0x00,
   +0x10, +0x20, +0x24, +0x30 and +0x40 up; +0x34 is the upper half of the vsync count):
     +0x00 u32  on: the target fps as float bits (30.0 / 60.0, the host writes); 0 = the game's own logic (orig path)
     +0x20 u32  the host's step in vsyncs (1 / 2; 0 = not decided: orig path); the game gets at most 2
     +0x24 u32  the step the game's 30 fps mode fixed (2), else 0 (the trampoline writes when on; kept while off)
     +0x28 u32  with +0x38: 2 into [x19+0x228] as well (the host writes 1 at TOTK_OHOS_MKW_FW228=1; P4's A/B)
     +0x30 u64  vsyncs stepped (the trampoline adds the interval it hands the game; the host's game-time ratio)
     +0x38 u32  force the game's 30 fps mode (the host writes 1 at TOTK_OHOS_MKW_FPS=30)
     +0x3c u32  trampoline runs (every path, counted first: the log's check that it runs once a frame)
   The step is whole vsyncs, and hle_nvn.c (present_cfg / present_period) shows a frame of interval n for n / DM_PRESENT_HZ
   s: game time is real time only at DM_PRESENT_HZ=60. totk_napi.c:236-250 sets it from the settings page's frame-rate
   cap (90 / 120 give 90 / 120) or TOTK_OHOS_DISPLAY_HZ; the device warns at the install, the log flags FAST. */
#define FS_FN 0x69cbb0ULL
#define FS_FN_SIZE 0x28cu
#define FS_SITE 0x69cc54ULL           /* +0xa4  ldr w8,[x19,#0x210]  the frame mode: b trampoline */
#define FS_BACK 0x69cc58ULL           /* +0xa8  cbnz w8, +0x20c       the orig path goes on here */
#define FS_BACK_TARGET (FS_FN + 0x20c) /*        the set-mode path (mode 1 / 2 / >= 3) */
#define FS_RET 0x69ccf0ULL            /* +0x140 str w8,[x19,#0x214]  the join: the trampoline's interval is stored here */
#define FS_STUB_DUMP 0x2bb2a40ULL     /* (TEXT_END + 15) & ~15 of the dump's main (NSO text size): where the trampoline lands */
#define FW_MODE 0x210u                /* [x19+0x210] the frame mode */
#define FW_INTERVAL 0x214u            /* [x19+0x214] the interval */
#define FW_228 0x228u                 /* [x19+0x228] 2 with the setter's mode 2, else 3 (main+0x2d1c80; its reader not known) */
#define PG_ON 0x00u
#define PG_STEP 0x20u
#define PG_FIXED 0x24u
#define PG_228 0x28u
#define PG_VSYNCS 0x30u
#define PG_FORCE 0x38u
#define PG_RUNS 0x3cu
#define PG_USED 0x40u                 /* the bytes of the page this file uses: zero before the install */
/* SHA-256 of main's 163 words at [FS_FN, FS_FN + FS_FN_SIZE) in the verified HarmonyOS rewrite of 1.8.0 main
   (prepared/mkw/rewrite/rewritten/main.patched.bin: pacibsp / retab already rewritten), the site holding its original
   word: the function the free-register analysis has to hold for (code_guard_words). Empty until the P1 rewrite exists
   (frame-step-v917504.md 6.1). The export refuses to write the trampoline without it (docs/DESIGN-MKW.md 4.5, the row
   "checks": the free registers were shown on the original words, and the rewrite changes words of this function; once
   the trampoline is in the guest library the device checks only the site, the trampoline and the two return words,
   never the function again). TOTK_EXPORT_MKW_UNGUARDED=1 in the export's environment (prepare_guest.sh passes only its
   XENV into the container) turns the refusal into a warning, for a trial export; the device only warns. Filled by the
   main session after rewrite_mkw.py passed: `python -B native-harmonyos/mkw/review/fstep_trampoline_test.py --rewritten
   prepared/mkw/rewrite/rewritten` checks those three words, the padding and that no rewritten word of the function
   uses x16 / x17, and prints the digest; then re-run the export (prepare_guest.sh mkw917504). 64 lowercase hex digits
   (code_guard_words compares with host_sha256_hex's lowercase output; anything else is refused as such, before it could
   read as "not the function"). The original words' digest (7db97175..., ibid. 4) is not this one. */
#ifndef MKW_FS_FN_SHA256_REWRITTEN
#define MKW_FS_FN_SHA256_REWRITTEN "854164ac0e55bf15f3a72f97d4d016d8e426b05a546472c6112143a66ae7d34d"   /* fstep_trampoline_test.py --rewritten, 2026-11-20 (rewrite 805efbe+, equiv passed) */
#endif
_Static_assert(sizeof MKW_FS_FN_SHA256_REWRITTEN == 1 || sizeof MKW_FS_FN_SHA256_REWRITTEN == 65,
               "MKW_FS_FN_SHA256_REWRITTEN: empty or 64 lowercase hex digits");
static const char fs_fn_sha256[] = MKW_FS_FN_SHA256_REWRITTEN;
#define FS_CAP_S 0.100        /* a present interval counts at most this long (OoT's cap, game_patches_oot.c:53) */
#define FS_RESET_S 0.250      /* longer, or under 1 ms: a load, the background - the sample window starts over */
#define FS_LOG_PRESENTS 300
/* TOTK_OHOS_MKW_FPS=60 (a comparison mode, ibid. 5.3): the host's step 1 or 2, after nxnative's nvn_fstep.h */
#define FS_LATE 0.1           /* a present interval over step + 0.1 vsync is late (nvn_fstep.h FSTEP_LATE) */
#define FS_LATE_RUN 3         /* late intervals in a row at step 1: 60 does not hold, step 2 */
#define FS_TRIAL 30           /* intervals a trial back at step 1 must hold (FSTEP_RUN) */
#define FS_HOLD0_S 1.0        /* time at step 2 before a trial, doubled after each failed trial up to 8 s */
#define FS_HOLD_MAX_S 8.0
#define FS_SETTLE 2           /* intervals after a change still paced by the old step: the step a frame takes is set as
                                 the present interval at the start of the next frame (frame-step-v917504.md 2, 6.11).
                                 With a frame in flight (not checked: ibid. 6.8) it is one more, and a trial back at step
                                 1 counts its third interval late once: the trace below shows the phase at the first
                                 step changes; 3 if P4's trace shows the lag */
#define FS_TRACE_CHANGES 8    /* at 60, the first step changes of a run (measured ones, unpins) are traced ... */
#define FS_TRACE_PRESENTS 6   /* ... over the presents after each */

/* A64 encodings (Arm ARM, A64 base instructions) as words of this module: the PC-relative ones take the word's own
   module offset and the target's (ADRP and the branches stay within main's one mapping, whose base is 4 KiB aligned, so
   module offsets are what the device computes too). Each checks its fields: a mistake stops the export or the boot
   rather than writing another instruction. */
enum { X8 = 8, X16 = 16, X17 = 17, X19 = 19, XZR = 31 };   /* XZR: register 31 as WZR / XZR */
enum { COND_EQ = 0x0, COND_LS = 0x9 };
static uint32_t a64_ldst(uint32_t op, unsigned rt, unsigned rn, unsigned off, unsigned scale) {   /* unsigned offset */
    if (rt > 31 || rn > 30 || off % scale || off / scale > 0xfff) runtime_fail("MKW frame step: load/store operand out of range");
    return op | (off / scale) << 10 | rn << 5 | rt;
}
static uint32_t a64_ldr_w(unsigned rt, unsigned rn, unsigned off) { return a64_ldst(0xb9400000u, rt, rn, off, 4); }   /* ldr wt,[xn,#off] */
static uint32_t a64_str_w(unsigned rt, unsigned rn, unsigned off) { return a64_ldst(0xb9000000u, rt, rn, off, 4); }   /* str wt,[xn,#off] */
static uint32_t a64_ldr_x(unsigned rt, unsigned rn, unsigned off) { return a64_ldst(0xf9400000u, rt, rn, off, 8); }   /* ldr xt,[xn,#off] */
static uint32_t a64_str_x(unsigned rt, unsigned rn, unsigned off) { return a64_ldst(0xf9000000u, rt, rn, off, 8); }   /* str xt,[xn,#off] */
static uint32_t a64_add_w_imm(unsigned rd, unsigned rn, unsigned imm) {   /* add wd,wn,#imm */
    if (rd > 30 || rn > 30 || imm > 0xfff) runtime_fail("MKW frame step: add operand out of range");
    return 0x11000000u | imm << 10 | rn << 5 | rd;
}
static uint32_t a64_cmp_w_imm(unsigned rn, unsigned imm) {   /* cmp wn,#imm = subs wzr,wn,#imm */
    if (rn > 30 || imm > 0xfff) runtime_fail("MKW frame step: cmp operand out of range");
    return 0x71000000u | imm << 10 | rn << 5 | XZR;
}
static uint32_t a64_mov_w_imm(unsigned rd, unsigned imm) {   /* mov wd,#imm = movz wd,#imm */
    if (rd > 30 || imm > 0xffff) runtime_fail("MKW frame step: mov operand out of range");
    return 0x52800000u | imm << 5 | rd;
}
static uint32_t a64_csel_w(unsigned rd, unsigned rn, unsigned rm, unsigned cond) {   /* csel wd,wn,wm,cond */
    if (rd > 30 || rn > 31 || rm > 31 || cond > 0xd) runtime_fail("MKW frame step: csel operand out of range");
    return 0x1a800000u | rm << 16 | cond << 12 | rn << 5 | rd;
}
static uint32_t a64_add_x_uxtw(unsigned rd, unsigned rn, unsigned rm) {   /* add xd,xn,wm,uxtw (option 010, shift 0) */
    if (rd > 30 || rn > 30 || rm > 31) runtime_fail("MKW frame step: add (extended) operand out of range");
    return 0x8b200000u | rm << 16 | 2u << 13 | rn << 5 | rd;
}
static uint32_t a64_b(uint64_t pc, uint64_t target) {   /* b target (+-128 MiB) */
    int64_t delta = (int64_t)(target - pc);
    if ((delta & 3) || delta < -(1LL << 27) || delta >= (1LL << 27)) runtime_fail("MKW frame step: branch outside range");
    return 0x14000000u | ((uint32_t)(delta >> 2) & 0x3ffffff);
}
static uint32_t a64_imm19(uint32_t op, unsigned low5, uint64_t pc, uint64_t target) {   /* cbz / cbnz / b.cond (+-1 MiB) */
    int64_t delta = (int64_t)(target - pc);
    if ((delta & 3) || delta < -(1LL << 20) || delta >= (1LL << 20)) runtime_fail("MKW frame step: conditional branch outside range");
    return op | ((uint32_t)(delta >> 2) & 0x7ffff) << 5 | low5;
}
static uint32_t a64_cbz_w(unsigned rt, uint64_t pc, uint64_t target) { return a64_imm19(0x34000000u, rt, pc, target); }    /* cbz wt,target */
static uint32_t a64_cbnz_w(unsigned rt, uint64_t pc, uint64_t target) { return a64_imm19(0x35000000u, rt, pc, target); }   /* cbnz wt,target */
static uint32_t a64_b_cond(unsigned cond, uint64_t pc, uint64_t target) { return a64_imm19(0x54000000u, cond, pc, target); }   /* b.cond target */
static uint32_t a64_adrp(unsigned rd, uint64_t pc, uint64_t target) {   /* adrp xd,target (+-4 GiB, 4 KiB pages) */
    int64_t pages = (int64_t)(target >> 12) - (int64_t)(pc >> 12);
    if (rd > 30 || (target & 0xfff) || pages < -(1 << 20) || pages >= (1 << 20)) runtime_fail("MKW frame step: data page outside ADRP range");
    uint32_t imm = (uint32_t)pages & 0x1fffff;
    return 0x90000000u | (imm & 3) << 29 | (imm >> 2) << 5 | rd;
}

/* The words the function holds where the trampoline leaves it: the site (replayed at T_ORIG), the orig path's return
   and the join, which the trampoline's interval goes through. */
static uint32_t fs_site_word(void) { return a64_ldr_w(X8, X19, FW_MODE); }               /* ldr w8,[x19,#0x210] */
static uint32_t fs_back_word(void) { return a64_cbnz_w(X8, FS_BACK, FS_BACK_TARGET); }    /* cbnz w8, main+0x69cdbc */
static uint32_t fs_ret_word(void) { return a64_str_w(X8, X19, FW_INTERVAL); }            /* str w8,[x19,#0x214] */

enum {   /* the trampoline's words by name; T_MODE .. T_COUNT_ST and T_ON_LD are nxnative's (patches.py:19-34) */
    T_PAGE,
    T_RUNS_LD, T_RUNS_ADD, T_RUNS_ST,
    T_ON_LD, T_ON_CBZ,
    T_FORCE_LD, T_FORCE_CBZ, T_FORCE_MOV, T_FORCE_ST,
    T_228_LD, T_228_CBZ, T_228_ST,
    T_MODE, T_MODE_CMP, T_MODE_BEQ,
    T_FIXED_CLR, T_STEP_LD, T_STEP_CBZ, T_TWO, T_STEP_CMP, T_STEP_CSEL, T_TO_COUNT,
    T_FIXED,
    T_COUNT_LD, T_COUNT_ADD, T_COUNT_ST,
    T_TO_RET,
    T_ORIG, T_TO_BACK,
    FS_WORDS   /* 30 */
};
/* The trampoline at stub with its data page at page (module offsets). */
static void fs_trampoline(uint32_t code[FS_WORDS], uint64_t stub, uint64_t page) {
#define AT(i) (stub + 4 * (uint64_t)(i))
    const uint32_t words[FS_WORDS] = {
        [T_PAGE]      = a64_adrp(X16, AT(T_PAGE), page),             /*     adrp x16, page                                   */
        [T_RUNS_LD]   = a64_ldr_w(X17, X16, PG_RUNS),                /*     ldr  w17,[x16,#0x3c]                             */
        [T_RUNS_ADD]  = a64_add_w_imm(X17, X17, 1),                  /*     add  w17,w17,#1                                  */
        [T_RUNS_ST]   = a64_str_w(X17, X16, PG_RUNS),                /*     str  w17,[x16,#0x3c]   runs                      */
        [T_ON_LD]     = a64_ldr_w(X17, X16, PG_ON),                  /*     ldr  w17,[x16]         target fps (0 = off)      */
        [T_ON_CBZ]    = a64_cbz_w(X17, AT(T_ON_CBZ), AT(T_ORIG)),    /*     cbz  w17, orig                                   */
        [T_FORCE_LD]  = a64_ldr_w(X17, X16, PG_FORCE),               /*     ldr  w17,[x16,#0x38]   force the 30 fps mode?    */
        [T_FORCE_CBZ] = a64_cbz_w(X17, AT(T_FORCE_CBZ), AT(T_MODE)), /*     cbz  w17, mode                                   */
        [T_FORCE_MOV] = a64_mov_w_imm(X8, 2),                        /*     mov  w8,#2                                       */
        [T_FORCE_ST]  = a64_str_w(X8, X19, FW_MODE),                 /*     str  w8,[x19,#0x210]   the game's 30 fps mode    */
        [T_228_LD]    = a64_ldr_w(X17, X16, PG_228),                 /*     ldr  w17,[x16,#0x28]   [x19+0x228] as well?      */
        [T_228_CBZ]   = a64_cbz_w(X17, AT(T_228_CBZ), AT(T_MODE)),   /*     cbz  w17, mode                                   */
        [T_228_ST]    = a64_str_w(X8, X19, FW_228),                  /*     str  w8,[x19,#0x228]   2, as the game's setter   */
        [T_MODE]      = a64_ldr_w(X8, X19, FW_MODE),                 /* mode: ldr w8,[x19,#0x210]  the frame mode            */
        [T_MODE_CMP]  = a64_cmp_w_imm(X8, 2),                        /*     cmp  w8,#2                                       */
        [T_MODE_BEQ]  = a64_b_cond(COND_EQ, AT(T_MODE_BEQ), AT(T_FIXED)),   /* b.eq fixed     its 30 fps mode           */
        [T_FIXED_CLR] = a64_str_w(XZR, X16, PG_FIXED),               /*     str  wzr,[x16,#0x24]   no step the game fixes    */
        [T_STEP_LD]   = a64_ldr_w(X17, X16, PG_STEP),                /*     ldr  w17,[x16,#0x20]   the host's step           */
        [T_STEP_CBZ]  = a64_cbz_w(X17, AT(T_STEP_CBZ), AT(T_ORIG)),  /*     cbz  w17, orig         not decided yet           */
        [T_TWO]       = a64_mov_w_imm(X8, 2),                        /*     mov  w8,#2                                       */
        [T_STEP_CMP]  = a64_cmp_w_imm(X17, 2),                       /*     cmp  w17,#2                                      */
        [T_STEP_CSEL] = a64_csel_w(X8, X17, X8, COND_LS),            /*     csel w8,w17,w8,ls      at most 2                 */
        [T_TO_COUNT]  = a64_b(AT(T_TO_COUNT), AT(T_COUNT_LD)),       /*     b    count                                       */
        [T_FIXED]     = a64_str_w(X8, X16, PG_FIXED),                /* fixed: str w8,[x16,#0x24]  the host holds 2 vsyncs   */
        [T_COUNT_LD]  = a64_ldr_x(X17, X16, PG_VSYNCS),              /* count: ldr x17,[x16,#0x30]                           */
        [T_COUNT_ADD] = a64_add_x_uxtw(X17, X17, X8),                /*     add  x17,x17,w8,uxtw                             */
        [T_COUNT_ST]  = a64_str_x(X17, X16, PG_VSYNCS),              /*     str  x17,[x16,#0x30]   vsyncs stepped            */
        [T_TO_RET]    = a64_b(AT(T_TO_RET), FS_RET),                 /*     b    main+0x69ccf0     str w8,[x19,#0x214], on   */
        [T_ORIG]      = fs_site_word(),                              /* orig: ldr w8,[x19,#0x210]  the site's own word       */
        [T_TO_BACK]   = a64_b(AT(T_TO_BACK), FS_BACK),               /*     b    main+0x69cc58     the game's own choice     */
    };
#undef AT
    memcpy(code, words, sizeof words);
}

/* Written once by the install (the loader's thread). The present thread starts after it; the input thread
   (TOTK_INPUT_FILE, input.c, started by a constructor at load) may run before or during it, so it reads them only after
   fs_ready (release / acquire). */
static uint8_t *fs_page;          /* main's data page; NULL until installed */
static int fs_on;                 /* TOTK_OHOS_REALTIME (default 1) */
static unsigned fs_fps;           /* TOTK_OHOS_MKW_FPS: 30 (default) or 60 */
static int fs_228;                /* TOTK_OHOS_MKW_FW228: 1 = [x19+0x228] as well under the forced mode */
static atomic_int fs_ready;
static _Atomic unsigned fs_pin;   /* TOTK_OHOS_FSTEP_PIN / "framestep <n>": 1 or 2 vsyncs, 0 = measured */
/* the host's step at 60 (present thread only; the input thread never reads them) */
static unsigned fs_k, fs_late_run, fs_trial, fs_settle;
static unsigned fs_pin_seen, fs_step_seen;   /* the pin and the page's step as of the previous present */
static double fs_hold_s = FS_HOLD0_S;
static uint64_t fs_up_ns;
/* the step-change trace at 60 (present thread only) */
static uint64_t fs_presents, fs_trace_at, fs_trace_vs;   /* fs_presents: the presents before this one since the install */
static uint32_t fs_trace_runs;
static unsigned fs_trace_changes, fs_trace_left, fs_trace_from, fs_trace_to;
static char fs_trace[192];
static size_t fs_trace_len;
/* the sample window (OoT's) */
static uint64_t fs_last_ns;
static double fs_samples[5];
static unsigned fs_nsamples, fs_next;
/* the log window (present thread only) */
static uint64_t fs_win_ns, fs_win_vsyncs0;
static uint32_t fs_win_runs0;
static unsigned fs_win_presents, fs_win_fixed, fs_win_n, fs_win_capped, fs_win_resets, fs_win_ups, fs_win_downs, fs_win_failed;
static double fs_win_sum;

static _Atomic uint32_t *fs_u32(unsigned off) { return (_Atomic uint32_t *)(void *)(fs_page + off); }
static _Atomic uint64_t *fs_u64(unsigned off) { return (_Atomic uint64_t *)(void *)(fs_page + off); }
static uint32_t fs_float_bits(float f) { uint32_t bits; memcpy(&bits, &f, 4); return bits; }

static void fs_read_env(void) {
    const char *e = getenv("TOTK_OHOS_REALTIME");
    if (e && *e && strcmp(e, "0") && strcmp(e, "1")) runtime_fail("TOTK_OHOS_REALTIME must be 0 or 1");
    fs_on = !(e && !strcmp(e, "0"));
    e = getenv("TOTK_OHOS_MKW_FPS");
    if (e && *e && strcmp(e, "30") && strcmp(e, "60")) runtime_fail("TOTK_OHOS_MKW_FPS must be 30 or 60");
    fs_fps = e && !strcmp(e, "60") ? 60 : 30;
    e = getenv("TOTK_OHOS_FSTEP_PIN");
    if (e && *e && strcmp(e, "0") && strcmp(e, "1") && strcmp(e, "2")) runtime_fail("TOTK_OHOS_FSTEP_PIN must be 1 or 2 (vsyncs; 0 or unset: measured)");
    if (e && *e) atomic_store(&fs_pin, (unsigned)(*e - '0'));   /* unset: a "framestep" the input thread gave before stays */
    e = getenv("TOTK_OHOS_MKW_FW228");
    if (e && *e && strcmp(e, "0") && strcmp(e, "1")) runtime_fail("TOTK_OHOS_MKW_FW228 must be 0 or 1");
    fs_228 = e && !strcmp(e, "1");
}

/* The step the page should hold now: the pin, else 2 under the forced 30 fps mode (unused there: the game's own path
   fixes it; a fallback should the mode not read 2), else the measured one (0 = not decided). */
static unsigned fs_step_now(void) {
    unsigned pin = atomic_load_explicit(&fs_pin, memory_order_relaxed);
    return pin ? pin : fs_fps == 30 ? 2u : fs_k;
}

static void fs_install(uint8_t *page) {
    fs_page = page;
    if (fs_on) {
        atomic_store_explicit(fs_u32(PG_FORCE), fs_fps == 30, memory_order_relaxed);
        atomic_store_explicit(fs_u32(PG_228), fs_fps == 30 && fs_228, memory_order_relaxed);
        fs_step_seen = fs_step_now();
        atomic_store_explicit(fs_u32(PG_STEP), fs_step_seen, memory_order_relaxed);
        atomic_store_explicit(fs_u32(PG_ON), fs_float_bits((float)fs_fps), memory_order_release);   /* last: read first */
    }
    atomic_store_explicit(&fs_ready, 1, memory_order_release);
}

#if CODE_AT_BUILD
/* The phone: the host's present clock (hle_nvn.c present_cfg: DM_PRESENT_HZ, set by totk_napi.c) must tick at 60 Hz
   for a vsync to be 1/60 s of game time. Not checked at the export: its environment is not the phone's. */
static void fs_check_present_hz(void) {
    const char *hz = getenv("DM_PRESENT_HZ");
    int v = hz && *hz ? atoi(hz) : -1;
    if (v == 60) return;
    char speed[96];
    if (v > 0) snprintf(speed, sizeof speed, "about %.2f x real time", v / 60.0);
    else if (v == 0) snprintf(speed, sizeof speed, "unbounded (0: uncapped presents)");
    else snprintf(speed, sizeof speed, "the rate hle_nvn.c falls back to (the display's or 60) / 60 x real time");
    fprintf(stderr, "[mkw] frame step: WARNING: DM_PRESENT_HZ=%s, not 60: the game's interval is whole vsyncs and the host shows a frame "
                    "of interval n for n / DM_PRESENT_HZ s, so while frames keep up game time runs %s (totk_napi.c sets it from a "
                    "frame-rate cap of 90 / 120 or from TOTK_OHOS_DISPLAY_HZ); the 300-present log flags it as FAST\n",
            hz ? hz : "(unset)", speed);
}
#endif

static void patch_frame_step(Module *m) {
    if (fs_fn_sha256[0] && strspn(fs_fn_sha256, "0123456789abcdef") != 64)
        runtime_fail("MKW frame step: MKW_FS_FN_SHA256_REWRITTEN must be 64 lowercase hex digits");
    const uint64_t page = (m->file_size + 0x3fff) & ~0x3fffULL;   /* main's private page after the image */
    const uint64_t stub = (m->text_end + 15) & ~15ULL;              /* the text padding after TEXT_END */
    /* the trampoline stays below the next 4 KiB page (read-only data starts there: main+0x2bb3000), the page lies within
       the module's mapping, the function within the text */
    if (page + 0x4000 != m->size || stub + 4 * FS_WORDS > ((m->text_end + 0xfff) & ~0xfffULL) ||
        FS_FN + FS_FN_SIZE > m->text_end)
        runtime_fail("MKW frame step: patch layout (data page / trampoline / function outside the module)");
    if (stub != FS_STUB_DUMP)
        fprintf(stderr, "[mkw] frame step: trampoline at main+%#llx, not main+%#llx as on the dump's main: TEXT_END moved in the rewrite; "
                        "the checks below still hold\n", (unsigned long long)stub, (unsigned long long)FS_STUB_DUMP);
    uint32_t code[FS_WORDS];
    fs_trampoline(code, stub, page);
    const uint32_t jump = a64_b(FS_SITE, stub);
    uint32_t site, back, ret;
    memcpy(&site, m->base + FS_SITE, 4);
    memcpy(&back, m->base + FS_BACK, 4);
    memcpy(&ret, m->base + FS_RET, 4);
    uint32_t fn[FS_FN_SIZE / 4];
    memcpy(fn, m->base + FS_FN, sizeof fn);
    fs_read_env();
#if CODE_AT_BUILD
    if (site == code[T_ORIG]) {   /* a guest library exported before this patch */
        if (!fs_on) {
            fprintf(stderr, "[mkw] frame step: off (TOTK_OHOS_REALTIME=0); this libtotk_guest.so carries no trampoline: the game's own interval\n");
            atomic_store_explicit(&fs_ready, 1, memory_order_release);   /* installed as nothing: fs_page stays NULL */
            return;
        }
        fprintf(stderr, "[mkw] frame step: main+%#llx holds the original ldr: libtotk_guest.so was exported without the trampoline "
                        "(re-run native-harmonyos/prepare_guest.sh mkw917504, then build_ohos.py --version mkw917504 --guest), or set TOTK_OHOS_REALTIME=0\n",
                (unsigned long long)FS_SITE);
        runtime_fail("MKW frame step: embedded patch missing (main+0x69cc54)");
    }
    if (site != jump) {
        fprintf(stderr, "[mkw] frame step main+%#llx: found %08x, expected %08x (b trampoline)\n", (unsigned long long)FS_SITE, site, jump);
        runtime_fail("MKW frame step: embedded patch mismatch (main+0x69cc54)");
    }
#else
    if (site != code[T_ORIG]) {
        fprintf(stderr, "[mkw] frame step main+%#llx: found %08x, expected %08x (ldr w8,[x19,#0x210])\n", (unsigned long long)FS_SITE, site, code[T_ORIG]);
        runtime_fail("MKW frame step: original instruction mismatch (main+0x69cc54)");
    }
#endif
    if (back != fs_back_word() || ret != fs_ret_word()) {
        fprintf(stderr, "[mkw] frame step: main+%#llx found %08x, expected %08x (cbnz w8); main+%#llx found %08x, expected %08x (str w8,[x19,#0x214])\n",
                (unsigned long long)FS_BACK, back, fs_back_word(), (unsigned long long)FS_RET, ret, fs_ret_word());
        runtime_fail("MKW frame step: the trampoline's return words mismatch (main+0x69cc58 / main+0x69ccf0)");
    }
#if CODE_AT_BUILD
    if (memcmp(m->base + stub, code, sizeof code)) {
        for (unsigned i = 0; i < FS_WORDS; i++) {
            uint32_t got;
            memcpy(&got, m->base + stub + 4 * i, 4);
            if (got != code[i]) fprintf(stderr, "[mkw] frame-step trampoline main+%#llx: found %08x, expected %08x\n", (unsigned long long)(stub + 4 * i), got, code[i]);
        }
        runtime_fail("MKW frame step: embedded trampoline mismatch");
    }
    fn[(FS_SITE - FS_FN) / 4] = code[T_ORIG];   /* the function as the export found it */
#else
    for (unsigned i = 0; i < sizeof code; i++)
        if (m->base[stub + i]) runtime_fail("MKW frame step: trampoline padding not empty");
#endif
    if (fs_fn_sha256[0]) {
        if (!code_guard_words(fn, FS_FN_SIZE / 4, fs_fn_sha256)) runtime_fail("MKW frame step: main+0x69cbb0 is not the function the trampoline was made for");
    } else {
        fprintf(stderr, "[mkw] frame step: MKW_FS_FN_SHA256_REWRITTEN is empty (no verified rewrite of 1.8.0 main yet): main+%#llx checked only at "
                        "the site, main+%#llx and main+%#llx%s; fill it from mkw/review/fstep_trampoline_test.py --rewritten\n",
                (unsigned long long)FS_FN, (unsigned long long)FS_BACK, (unsigned long long)FS_RET, CODE_AT_BUILD ? " and the trampoline" : "");
#if !CODE_AT_BUILD
        const char *unguarded = getenv("TOTK_EXPORT_MKW_UNGUARDED");
        if (!(unguarded && !strcmp(unguarded, "1")))
            runtime_fail("MKW frame step: MKW_FS_FN_SHA256_REWRITTEN is empty: run mkw/review/fstep_trampoline_test.py --rewritten and fill it "
                         "before the export (TOTK_EXPORT_MKW_UNGUARDED=1: a trial export without the function check)");
        fprintf(stderr, "[mkw] frame step: TOTK_EXPORT_MKW_UNGUARDED=1: the trampoline is exported WITHOUT the function check (a trial export only)\n");
#endif
    }
    for (unsigned i = 0; i < PG_USED; i++)
        if (m->base[page + i]) runtime_fail("MKW frame step: data page already in use");
#if !CODE_AT_BUILD
    memcpy(m->base + stub, code, sizeof code);
    memcpy(m->base + FS_SITE, &jump, 4);
#endif
    fs_install(m->base + page);
    unsigned pin = atomic_load(&fs_pin);
    char mode[256];
    if (!fs_on) snprintf(mode, sizeof mode, "OFF (TOTK_OHOS_REALTIME=0): the trampoline runs the game's own interval logic");
    else if (fs_fps == 30) snprintf(mode, sizeof mode, "30 fps: the game's own 30 fps mode forced (+0x38), interval 2%s%s",
                                    fs_228 ? "; 2 into [x19+0x228] as well (+0x28, TOTK_OHOS_MKW_FW228=1)" : "",
                                    pin ? " (TOTK_OHOS_FSTEP_PIN has no effect under the forced mode)" : "");
    else if (pin) snprintf(mode, sizeof mode, "60 fps target, step PINNED at %u vsync%s (TOTK_OHOS_FSTEP_PIN)%s", pin, pin > 1 ? "s" : "",
                           fs_228 ? "; TOTK_OHOS_MKW_FW228=1 has no effect (only with the forced 30 fps mode)" : "");
    else snprintf(mode, sizeof mode, "60 fps target: the host's step 1 or 2 from the present intervals (the game's own choice until measured)%s",
                  fs_228 ? "; TOTK_OHOS_MKW_FW228=1 has no effect (only with the forced 30 fps mode)" : "");
    fprintf(stderr, "[mkw] frame step installed: main+%#llx ldr w8,[x19,#0x210] -> trampoline main+%#llx (%u words), data main+%#llx (%p, module size %#zx); "
                    "join main+%#llx, orig main+%#llx; %s%s\n",
            (unsigned long long)FS_SITE, (unsigned long long)stub, FS_WORDS, (unsigned long long)page, (void *)(m->base + page), m->size,
            (unsigned long long)FS_RET, (unsigned long long)FS_BACK, mode, CODE_AT_BUILD ? "" : " [written into the exported text]");
#if CODE_AT_BUILD
    fs_check_present_hz();
#endif
}

/* A new step at 60, or the same one measured again after a pin: the sample window and the late run start over, the next
   FS_SETTLE intervals are neither judged nor sampled. */
static void fs_set_step(unsigned k) {
    fs_k = k;
    fs_late_run = 0;
    fs_settle = FS_SETTLE;
    fs_nsamples = fs_next = 0;
}
/* TOTK_OHOS_MKW_FPS=60, not pinned: one sampled interval v (vsyncs, capped), after nxnative's nvn_fstep.h without its
   cost inputs (the host here sees present times only). The first full window decides (mean over step 1 + FS_LATE: 2);
   at step 1, FS_LATE_RUN late intervals in a row step up to 2 (a single hitch does not); at step 2, after the hold a
   trial goes back to 1 for FS_TRIAL intervals; one that fails doubles the hold (1 s .. 8 s), one that holds resets it.
   At step 2 nothing is judged: the host paces the game's interval, so the frames show 2 vsyncs whatever they cost. */
static void fs_decide60(double v, uint64_t now_ns) {
    if (fs_settle) { fs_settle--; fs_nsamples = fs_next = 0; return; }   /* paced by the old step: out of the window too */
    if (!fs_k) {
        if (fs_nsamples < 5) return;
        double sum = 0;
        for (unsigned i = 0; i < 5; i++) sum += fs_samples[i];
        if (sum * 60.0 / 5 > 1 + FS_LATE) { fs_up_ns = now_ns; fs_win_ups++; fs_set_step(2); }
        else fs_set_step(1);
        return;
    }
    if (fs_k == 1) {
        fs_late_run = v > 1 + FS_LATE ? fs_late_run + 1 : 0;
        if (fs_late_run >= FS_LATE_RUN) {   /* 60 does not hold */
            if (fs_trial) { fs_win_failed++; fs_hold_s = fs_hold_s * 2 < FS_HOLD_MAX_S ? fs_hold_s * 2 : FS_HOLD_MAX_S; }
            fs_trial = 0;
            fs_up_ns = now_ns;
            fs_win_ups++;
            fs_set_step(2);
        } else if (fs_trial && !--fs_trial) fs_hold_s = FS_HOLD0_S;   /* the trial held */
        return;
    }
    if ((double)(now_ns - fs_up_ns) * 1e-9 >= fs_hold_s) { fs_trial = FS_TRIAL; fs_win_downs++; fs_set_step(1); }
}

/* The step-change trace at 60 (FS_SETTLE above): for the first FS_TRACE_CHANGES changes the presents after each, as the
   interval in vsyncs, the trampoline runs and the vsyncs it stepped since the present before. The present whose vsyncs
   first show the new step tells when the trampoline read it, the interval column when the host's pacing followed: a lag
   of one more present than FS_SETTLE allows is a frame in flight. */
__attribute__((format(printf, 1, 2))) static void fs_trace_add(const char *fmt, ...) {
    if (fs_trace_len >= sizeof fs_trace) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(fs_trace + fs_trace_len, sizeof fs_trace - fs_trace_len, fmt, ap);
    va_end(ap);
    if (n > 0) fs_trace_len += (size_t)n;
}
static void fs_trace_start(unsigned from, unsigned to) {
    if (fs_trace_left) { fs_trace_add(" [step %u]", to); return; }   /* another change inside a trace: marked in it */
    if (fs_trace_changes >= FS_TRACE_CHANGES) return;
    fs_trace_changes++;
    fs_trace_from = from;
    fs_trace_to = to;
    fs_trace_at = fs_presents;
    fs_trace_vs = atomic_load_explicit(fs_u64(PG_VSYNCS), memory_order_relaxed);
    fs_trace_runs = atomic_load_explicit(fs_u32(PG_RUNS), memory_order_relaxed);
    fs_trace_len = 0;
    fs_trace[0] = 0;
    fs_trace_left = FS_TRACE_PRESENTS;
}
static void fs_trace_present(double v) {   /* v: this present's interval in vsyncs, uncapped; < 0 none */
    uint64_t vs = atomic_load_explicit(fs_u64(PG_VSYNCS), memory_order_relaxed);
    uint32_t runs = atomic_load_explicit(fs_u32(PG_RUNS), memory_order_relaxed);
    if (v >= 0) fs_trace_add(" %.2f/%u/%llu", v, runs - fs_trace_runs, (unsigned long long)(vs - fs_trace_vs));
    else fs_trace_add(" -/%u/%llu", runs - fs_trace_runs, (unsigned long long)(vs - fs_trace_vs));
    fs_trace_vs = vs;
    fs_trace_runs = runs;
    if (--fs_trace_left) return;
    fprintf(stderr, "[mkw] frame step trace %u: page step %u -> %u at present %llu (FS_SETTLE %u); the %u presents after it, "
                    "interval in vsyncs / trampoline runs / vsyncs stepped since the present before:%s\n",
            fs_trace_changes, fs_trace_from, fs_trace_to, (unsigned long long)fs_trace_at, FS_SETTLE, FS_TRACE_PRESENTS, fs_trace);
}

/* Once per guest present (hle_nvn.c nvnQueuePresentTexture, a weak import): the interval since the previous present into
   OoT's window (each at most 100 ms; over 250 ms or under 1 ms the window starts over, game_patches_oot.c:200-258), the
   step at 60, the page's step kept as fs_step_now says (a pin set on the input thread lands here too, and "framestep 0"
   only here), and every 300 presents a log line. The game-time ratio is the vsyncs the trampoline stepped / 60 over the
   wall time: below 1 the game runs in slow motion (frames longer than their step: under 30 fps at the forced 30 fps mode,
   whose step is 2); above 1 the host's present clock is faster than 60 Hz (DM_PRESENT_HZ, fs_check_present_hz). */
void runtime_frame_step_update(uint64_t now_ns) {
    if (!now_ns || !atomic_load_explicit(&fs_ready, memory_order_acquire) || !fs_page) return;
    unsigned pin = atomic_load_explicit(&fs_pin, memory_order_relaxed);
    /* "framestep 0" since the previous present: this interval was still paced by the pin and the window holds pinned
       ones; not judged, and the step is measured again from a fresh window after FS_SETTLE more (below) */
    const int unpinned = fs_pin_seen && !pin;
    fs_pin_seen = pin;
    if (!fs_win_ns) fs_win_ns = now_ns;  /* the first window's counts start at the install (the page was zero) */
    if (atomic_load_explicit(fs_u32(PG_FIXED), memory_order_relaxed)) fs_win_fixed++;
    double v = -1;
    if (fs_last_ns && now_ns > fs_last_ns) {
        double dt = (double)(now_ns - fs_last_ns) * 1e-9;
        v = dt * 60.0;
        if (dt > FS_RESET_S || dt < 0.001) {
            fs_nsamples = fs_next = 0;
            fs_late_run = 0;
            fs_win_resets++;
        } else {
            if (dt > FS_CAP_S) { dt = FS_CAP_S; fs_win_capped++; }
            fs_samples[fs_next] = dt;
            fs_next = (fs_next + 1) % 5;
            if (fs_nsamples < 5) fs_nsamples++;
            fs_win_sum += dt;
            fs_win_n++;
            if (fs_on && fs_fps == 60 && !pin && !unpinned) fs_decide60(dt * 60.0, now_ns);
        }
    }
    fs_last_ns = now_ns;
    if (fs_trace_left) fs_trace_present(v);
    if (fs_on) {
        if (unpinned && fs_fps == 60) fs_set_step(fs_k);
        unsigned want = fs_step_now();
        if (atomic_load_explicit(fs_u32(PG_STEP), memory_order_relaxed) != want) atomic_store_explicit(fs_u32(PG_STEP), want, memory_order_relaxed);
        /* measured changes and unpins (a pin's own write lands between presents, from the input thread: not traced) */
        if (want != fs_step_seen && fs_fps == 60 && !pin) fs_trace_start(fs_step_seen, want);
        fs_step_seen = want;
    }
    fs_presents++;   /* presents since the install: the trace's "at present" counts from 0 */
    if (++fs_win_presents < FS_LOG_PRESENTS) return;
    double wall = (double)(now_ns - fs_win_ns) * 1e-9;
    uint64_t vsyncs = atomic_load_explicit(fs_u64(PG_VSYNCS), memory_order_relaxed) - fs_win_vsyncs0;
    uint32_t runs = atomic_load_explicit(fs_u32(PG_RUNS), memory_order_relaxed) - fs_win_runs0;
    char interval[64], game[160], mode[160];
    if (fs_win_n) snprintf(interval, sizeof interval, "%.1f ms", fs_win_sum / fs_win_n * 1000);
    else snprintf(interval, sizeof interval, "none sampled");
    double ratio = wall > 0 ? (double)vsyncs / 60.0 / wall : 0;
    if (vsyncs) snprintf(game, sizeof game, "game time %.3f x real time%s", ratio,
                         ratio < 0.97 ? " (SLOW MOTION: frames longer than their step)"
                         : ratio > 1.03 ? " (FAST: the host paces faster than 60 Hz vsyncs: DM_PRESENT_HZ)" : "");
    else snprintf(game, sizeof game, "game time n/a (no step through the trampoline: the game's own interval)");
    if (!fs_on) snprintf(mode, sizeof mode, "off (TOTK_OHOS_REALTIME=0): the game's own interval");
    else if (fs_fps == 30) snprintf(mode, sizeof mode, "30 fps: the game's 30 fps mode forced%s%s", fs_228 ? " with [x19+0x228] = 2" : "",
                                    pin ? " (pin ignored)" : "");
    else if (pin) snprintf(mode, sizeof mode, "60 fps target: step pinned at %u", pin);
    else if (!fs_k) snprintf(mode, sizeof mode, "60 fps target: step not decided yet");
    else snprintf(mode, sizeof mode, "60 fps target: step %u%s (%u up, %u trials, %u failed; hold %.0f s)", fs_k, fs_trial ? " on trial" : "",
                  fs_win_ups, fs_win_downs, fs_win_failed, fs_hold_s);
    fprintf(stderr, "[mkw] frame step: %u presents in %.2f s (%.1f fps); interval mean %s (%u capped at %.0f ms, %u resets); "
                    "%llu vsyncs stepped, %s; the game's 30 fps mode fixed the step at %u of %u presents; trampoline ran %u times; %s\n",
            fs_win_presents, wall, wall > 0 ? fs_win_presents / wall : 0.0, interval, fs_win_capped, FS_CAP_S * 1000, fs_win_resets,
            (unsigned long long)vsyncs, game, fs_win_fixed, fs_win_presents, runs, mode);
    fs_win_ns = now_ns;
    fs_win_vsyncs0 += vsyncs;
    fs_win_runs0 += runs;
    fs_win_presents = fs_win_fixed = fs_win_n = fs_win_capped = fs_win_resets = fs_win_ups = fs_win_downs = fs_win_failed = 0;
    fs_win_sum = 0;
}

/* "framestep <n>" (input.c:254-256, which reads it as milliseconds in [0, 100]): on this game a step in vsyncs, 1 or 2;
   0 = back to the measured step (from the next present, after FS_SETTLE intervals and a fresh window). */
void runtime_frame_step_pin(double n) {
    unsigned k = n == 1 ? 1u : n == 2 ? 2u : 0u;
    if (n != 0 && !k) {
        fprintf(stderr, "[mkw] framestep takes a step in vsyncs on Mario Kart World: 1, 2, or 0 for the measured step; %g ignored\n", n);
        return;
    }
    atomic_store(&fs_pin, k);
    /* The input thread: fs_page, fs_on and fs_fps only once fs_ready says the install wrote them (before, the install
       reads the pin). A pin goes onto the page now; the step a 0 leaves (fs_k) is the present thread's, written there at
       the next present. */
    const int ready = atomic_load_explicit(&fs_ready, memory_order_acquire);
    if (k && ready && fs_page && fs_on) atomic_store_explicit(fs_u32(PG_STEP), k, memory_order_relaxed);
    fprintf(stderr, "[mkw] frame step %s%s\n", k ? (k == 1 ? "pinned at 1 vsync" : "pinned at 2 vsyncs") : "measured again (from the next present)",
            !ready ? " -- before the install, which takes it (TOTK_OHOS_FSTEP_PIN, when set, wins)"
            : !fs_page || !fs_on ? " -- but the frame step is off, nothing changes"
            : fs_fps == 30 ? " -- no effect while the game's 30 fps mode is forced (TOTK_OHOS_MKW_FPS=30)" : "");
}

void runtime_game_patches(Module *m) {
    if (strcmp(m->name, "main")) return;
    patch_frame_step(m);
}

/* What the shared runtime asks the game-patch file (runtime/runtime.h): Tears of the Kingdom's output and scene overrides
   and the aspect switch. Mario Kart World has none of them: the game's own sizes (runtime_output_res_extra_bytes must stay
   0: services.c's application pool and romfs.c count on it). Its frame step is above (runtime_frame_step_update:
   hle_nvn.c imports it weakly and calls it at every guest present). */
#include "runtime.h"
int runtime_output_res(unsigned *w, unsigned *h) { (void)w; (void)h; return 0; }
uint64_t runtime_output_res_extra_bytes(void) { return 0; }
int runtime_render_res(unsigned *w, unsigned *h) { (void)w; (void)h; return 0; }
int runtime_output_mode_cycle(void) { return 0; }
float runtime_aspect_now(void) { return 0; }
int runtime_aspect_toggle(void) { return 0; }
