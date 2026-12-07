/* Samurai Warriors 5 1.03 (v196608, NintendoSDK 10.6.0, NVN1, KTGL): the game-code patch file of the shared runtime
   (runtime/game_patches.h), in place of Kirby Star Allies' game_patches_ksa.c (build_ohos.py --version sw5196608,
   prepare_guest.sh sw5196608). A Switch 1 game without GAME_NS2 or GAME_TOTK (game_version.h).
   Two things, both from P1a O4 (docs/DESIGN-SW5.md S17, 8.2; docs/review/p1a-frame-nvn-threads.md 2.2, 2.7):
     - "force N = 2" (default off): a veneer at each of the two loads of the game's frame mode, written into main's text
       when the text is exported (native-harmonyos/prepare_guest.sh sw5196608, tools/export_text.c, built without
       TOTK_OHOS) and only checked on the device, as game_patches_ksa.c's stage-size veneer; the switch is a word on the
       data page after main (SW5_FORCE_N2, which ohos/totk_napi.c's SW5 block hands on), as KSA_RES is;
     - the frame-rate block's N, read (never written) at every guest present and logged (runtime_frame_step_update).
   No render-size or wide-camera patch (no dynamic resolution was found offline, P1a O5, docs/DESIGN-SW5.md 8.2) and no
   frame step (the game steps its own time by fixed steps, P1a O4). The export links this file with tools/export_text.c
   alone: nothing here may use more of the runtime than runtime_fail, host_sha256 (code_guard.h) and libc.
   native-harmonyos/sw5/force_n2_sw5.py checks every address, word and digest below against the dump's main and the
   verified rewrite (prepared/sw5), offline; tests/host/run_sw5_host.py --only n2 tests this file on a synthetic main. */
#if defined(TOTK_GAME_SW5)   /* built only for Samurai Warriors 5 (build_ohos.py GAMES): empty for every other game */
#include "game_patches.h"
#include "code_guard.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(CODE_AT_BUILD)   /* the host test (tests/host/sw5_patches_test.c) builds both forms */
#if defined(TOTK_OHOS)
#define CODE_AT_BUILD 1   /* the phone: main's text comes from the signed libtotk_guest.so, the export wrote the words */
#else
#define CODE_AT_BUILD 0   /* the export (tools/export_text.c, TOTK_OHOS_EXPORT) writes them into main's text */
#endif
#endif

/* ---- 1.03's rewritten main (prepared/sw5/rewrite/rewritten/main.fixups.tsv; the NSO's segments) ---- */
#define SW5_TEXT_END 0x145b5e0ULL      /* TEXT_END: the NSO's text size; the rewrite keeps it */
#define SW5_RO_OFF 0x145c000ULL        /* RO_OFF: read-only data from here (0xa20 bytes of zero padding before it) */
#define SW5_FRAME_BLOCK 0x1e761e0ULL   /* the frame-rate block {N, fps f32, N, fps i32, fps f32} in .data (P1A-F 2.2) */
#define SW5_BLOCK_N 0x8u               /* +8: N (80 readers in 47 functions; its two writers below) */
#define SW5_BLOCK_FPS 0xcu             /* +0xc: 60 / N as an int */
#define SW5_BLOCK_END 0x14u
/* The block's writers: every store into it in main's text comes from two functions (force_n2_sw5.py counts them all).
   The game's initialisation main+0xf7cd40 (one call, main+0x124902c; P1A-F 2.2) stores the constant block
   {1, 60.0, 1, 60, 60.0} at main+0xf7cdf8 .. main+0xf7ce28; the update main+0x1240d10 (site 1's function below) stores
   {N, 60/N, N, 60/N, 60/N} at main+0x1240dfc .. main+0x1240e2c, N at main+0x1240e1c from the frame mode. So the block
   reads N = 1 from the initialisation until the first update, whatever the switch: with it on, the log's first line can
   say N=1 (site 1 not run yet) and its first change 1→2. */
#define SW5_BLOCK_INIT 0xf7cd40ULL     /* the initialisation's writer (force_n2_sw5.py checks it is the other one) */

/* ---- main's text padding [SW5_TEXT_END, SW5_RO_OFF) = [0x145b5e0, 0x145c000), 0xa20 bytes: zero in the dump and the
   rewrite, and no branch or relocation reaches it (force_n2_sw5.py). One table for every SW5 patch, as the data page's
   below: a patch takes its bytes from here, the export checks them zero before it installs, and it writes only them.
     [0x145b5e0, 0x145b660)  force N = 2's two veneers (SW5_N2_STUB, 2 x SW5_N2_STRIDE)
     [0x145b660, 0x145c000)  free: the next patch starts at SW5_TEXT_FREE. Note aspect_patch.h: its callers put their
                             stubs at (text_end + 15) & ~15 (game_patches.c, game_patches_za.c), which is main+0x145b5e0,
                             taken here; a wide camera for SW5 passes SW5_TEXT_FREE as aspect_install's stub_off (its
                             export would refuse the veneers' bytes as "text padding in use" otherwise). */
#define SW5_TX_N2 0x145b5e0ULL
#define SW5_TX_N2_END 0x145b660ULL
#define SW5_TEXT_FREE 0x145b660ULL

/* ---- main's data page: the 16 KiB after the image ((file_size + 0x3fff) & ~0x3fff; loader.c maps it for main only,
   zero at load, read-write; tools/export_text.c gives the export one and does not export it). One table for every SW5
   patch, as docs/review/frame-step-v917504.md 6.9 asks of Mario Kart World's: a patch takes its words from here, the
   export checks them zero before it installs, and it writes only them.
     +0x00 .. +0x37  free (Ocarina of Time's and Mario Kart World's frame steps use +0x00 .. +0x3f of theirs; SW5 has
                     none, S17)
     +0x38 u32       kept free for aspect_patch.h's ratio (ASPECT_DATA_SLOT 56), should SW5 get the wide camera
     +0x3c           free
     +0x40 u32       force N = 2: 1 on, 0 off (the host writes it at the install from SW5_FORCE_N2; the word Kirby's
                     KSA_RES switch has on its page)
     +0x44 u32       site 1's veneer runs (main+0x1240ddc; the veneer adds, the log reads)
     +0x48 u32       site 2's veneer runs (main+0xdc0734)
     +0x4c ..        free */
#define SW5_PG_FORCE_N2 0x40u
#define SW5_PG_RUNS1 0x44u
#define SW5_PG_RUNS2 0x48u
#define SW5_PG_LO 0x40u   /* [SW5_PG_LO, SW5_PG_HI): the page bytes this file uses */
#define SW5_PG_HI 0x4cu
_Static_assert(SW5_PG_LO >= 56 + 4 || SW5_PG_HI <= 56, "the page table overlaps aspect_patch.h's ratio slot");

/* ---- Force N = 2 ----
   Once an update, main+0x1240d10 (0x9f4 bytes) loads the options object's frame mode (*(main+0x24e6c20) + 4) with
   ldr w8,[x8,#4] at main+0x1240ddc, after its own null check of x8, and turns it into the frame-rate block's N: 2 and 3
   as they are, anything else 1; then {N, 60/N, N, 60/N, 60/N}. The default-N function main+0xdc0600 (0x3a0 bytes, for
   its argument -1) does the same at main+0xdc0734. These are the only two readers of the mode in main (P1A-F 2.2, 2.7).
   The game writes 2 there only while its flag byte main+0x2543350 is set (battle, by inference); otherwise 1.
   With the switch on, each site's veneer hands the game w8 = 2 instead: its own 30 fps mode (block {2, 30.0, 2, 30,
   30.0} from the first update on: the initialisation's {1, 60.0, ...} before it, SW5_BLOCK_INIT; the KIDS frame task
   waits out 1/30 s, the fixed step and the counters go by 2) in every scene; with it off the
   veneer replays the game's load, so the game is as shipped. Off by default: docs/DESIGN-SW5.md 8.2 has P5 decide
   whether P6 turns it on (N = 1 scenes with voiced cut scenes, or measured below 57 fps). The flag byte and its other
   readers are left alone (P1A-F 2.7, the risk row).
   Free registers (force_n2_sw5.py, on the rewritten words, which in both functions are the dump's own): no instruction
   of either function names x16 or x17 (w16 / w17); in AAPCS64 they are neither arguments nor results nor preserved, so
   a call (bl / blr: the callee or its linker veneer may write them), a return or a tail branch carries no value of
   theirs, and the script's control-flow walk from each site reaches no read of them before such an exit. The callers'
   side is checked too, not only assumed from AAPCS64 (a compiler that allocated registers across calls could keep a
   value in x16 / x17 over a call it knew left them alone): main+0x1240d10 has no direct caller (one RELATIVE relocation:
   called through a pointer, where a caller cannot know the callee); main+0xdc0600 has 34 direct ones (31 bl, 3 b in 2
   tail-calling functions), and the walk from each bl's return, and from each return of a tail caller's own callers,
   reads neither before a write, a call or an exit. x8 is written
   by the site itself on both of the veneer's paths (ldr w8 / mov w8, each zeroing the upper half), after the site has
   read it. NZCV: the veneer sets no flags (adrp, ldr, add, str, cbz, mov, b). The veneer writes x8, x16, x17 and its
   site's run count.
   Veneers: main's text padding after TEXT_END, (TEXT_END + 15) & ~15 = main+0x145b5e0, SW5_N2_STRIDE bytes each, below
   RO_OFF and the next 4 KiB page (the text padding table's first row, above). A run count per site (the log's check
   that each site runs as the analysis says: site 1 once an update; not atomic: two guest threads at one site may lose
   a count, which is only a log number):
       0  adrp x16, <data page>
       1  ldr  w17,[x16,#runs]
       2  add  w17,w17,#1
       3  str  w17,[x16,#runs]
       4  ldr  w17,[x16,#0x40]   the switch
       5  cbz  w17, 8
       6  mov  w8,#2             the game's own 30 fps mode
       7  b    <site + 4>
       8  ldr  w8,[x8,#4]        the site's own word, replayed
       9  b    <site + 4>
   Checks. The export (CODE_AT_BUILD 0): each site holds ldr w8,[x8,#4], each function's 4-byte words hash to the
   SHA-256 below (the rewritten words: the free-register walk holds for exactly these), the padding and the page bytes
   are zero; then it writes the veneers and the branches. The device (CODE_AT_BUILD 1): b <veneer> at each site, the
   veneers word for word, the functions' SHA-256 with the sites put back. A libtotk_guest.so exported before this patch
   (both sites still the game's load) is accepted while the switch is off (nothing changes but that it cannot be turned
   on), refused when it is on; anything else at a site is refused. */
#define SW5_N2_SITE_WORD 0xb9400508u   /* ldr w8,[x8,#4] */
#define SW5_N2_WORDS 10u
#define SW5_N2_STRIDE 0x40u
#define SW5_N2_STUB ((SW5_TEXT_END + 15) & ~15ULL)
_Static_assert(SW5_N2_STUB == SW5_TX_N2 && SW5_N2_STUB + 2 * SW5_N2_STRIDE == SW5_TX_N2_END && SW5_TX_N2_END <= SW5_TEXT_FREE &&
               SW5_TEXT_FREE <= SW5_RO_OFF, "the veneers are not the text padding table's row");
/* SHA-256 of each function's 4-byte words in the verified rewrite (prepared/sw5/rewrite/rewritten/main.patched.bin),
   the site holding SW5_N2_SITE_WORD: force_n2_sw5.py prints them (and checks these). The host test passes its own. */
#ifndef SW5_N2_FN1_SHA256
#define SW5_N2_FN1_SHA256 "c711a5cf278713d033182b8e78818ffa731b4712d918b46b5cf8b2defd738a71"   /* main+0x1240d10, 637 words */
#endif
#ifndef SW5_N2_FN2_SHA256
#define SW5_N2_FN2_SHA256 "212c8ffa4612ba59881c603f57dd678735231c73b584f6790c205c7c6f46069f"   /* main+0xdc0600, 232 words */
#endif
_Static_assert(sizeof SW5_N2_FN1_SHA256 == 65 && sizeof SW5_N2_FN2_SHA256 == 65, "SW5_N2_FN*_SHA256: 64 lowercase hex digits");
typedef struct { uint64_t fn, size, site; unsigned runs; const char *sha256, *what; } Sw5N2Site;
static const Sw5N2Site sw5_n2_sites[2] = {
    {0x1240d10ULL, 0x9f4u, 0x1240ddcULL, SW5_PG_RUNS1, SW5_N2_FN1_SHA256, "the frame-rate block's update"},
    {0xdc0600ULL, 0x3a0u, 0xdc0734ULL, SW5_PG_RUNS2, SW5_N2_FN2_SHA256, "the default N"},
};

/* A64 encodings (Arm ARM, A64 base instructions) as words of this module: the PC-relative ones take module offsets
   (ADRP and B stay within main's mapping, whose base is 4 KiB aligned, so the device computes the same words). Each
   checks its fields: a mistake stops the export or the start rather than writing another instruction. */
enum { SW5_X8 = 8, SW5_X16 = 16, SW5_X17 = 17 };
static uint32_t sw5_ldst_w(uint32_t op, unsigned rt, unsigned rn, unsigned off) {   /* ldr / str wt,[xn,#off] */
    if (rt > 30 || rn > 30 || off % 4 || off / 4 > 0xfff) runtime_fail("SW5 force N=2: load/store operand out of range");
    return op | (off / 4) << 10 | rn << 5 | rt;
}
static uint32_t sw5_ldr_w(unsigned rt, unsigned rn, unsigned off) { return sw5_ldst_w(0xb9400000u, rt, rn, off); }
static uint32_t sw5_str_w(unsigned rt, unsigned rn, unsigned off) { return sw5_ldst_w(0xb9000000u, rt, rn, off); }
static uint32_t sw5_add_w(unsigned rd, unsigned rn, unsigned imm) {   /* add wd,wn,#imm */
    if (rd > 30 || rn > 30 || imm > 0xfff) runtime_fail("SW5 force N=2: add operand out of range");
    return 0x11000000u | imm << 10 | rn << 5 | rd;
}
static uint32_t sw5_mov_w(unsigned rd, unsigned imm) {   /* mov wd,#imm = movz */
    if (rd > 30 || imm > 0xffff) runtime_fail("SW5 force N=2: mov operand out of range");
    return 0x52800000u | imm << 5 | rd;
}
static uint32_t sw5_b(uint64_t pc, uint64_t to) {   /* b <to> (+-128 MiB) */
    int64_t d = (int64_t)(to - pc);
    if ((d & 3) || d < -(1LL << 27) || d >= (1LL << 27)) runtime_fail("SW5 force N=2: branch out of range");
    return 0x14000000u | ((uint32_t)(d >> 2) & 0x3ffffffu);
}
static uint32_t sw5_cbz_w(unsigned rt, uint64_t pc, uint64_t to) {   /* cbz wt,<to> (+-1 MiB) */
    int64_t d = (int64_t)(to - pc);
    if (rt > 30 || (d & 3) || d < -(1LL << 20) || d >= (1LL << 20)) runtime_fail("SW5 force N=2: cbz out of range");
    return 0x34000000u | ((uint32_t)(d >> 2) & 0x7ffffu) << 5 | rt;
}
static uint32_t sw5_adrp(unsigned rd, uint64_t pc, uint64_t to) {   /* adrp xd,<to> (+-4 GiB) */
    int64_t pages = (int64_t)(to >> 12) - (int64_t)(pc >> 12);
    if (rd > 30 || (to & 0xfff) || pages < -(1 << 20) || pages >= (1 << 20)) runtime_fail("SW5 force N=2: data page out of ADRP range");
    uint32_t imm = (uint32_t)pages & 0x1fffff;
    return 0x90000000u | (imm & 3) << 29 | (imm >> 2) << 5 | rd;
}

/* The veneer of site s at stub, its data page at page (module offsets). */
static void sw5_n2_veneer(uint32_t v[SW5_N2_WORDS], uint64_t stub, uint64_t page, const Sw5N2Site *s) {
#define AT(i) (stub + 4 * (uint64_t)(i))
    const uint32_t w[SW5_N2_WORDS] = {
        sw5_adrp(SW5_X16, AT(0), page),             /* 0 adrp x16, page                                  */
        sw5_ldr_w(SW5_X17, SW5_X16, s->runs),       /* 1 ldr  w17,[x16,#runs]                            */
        sw5_add_w(SW5_X17, SW5_X17, 1),             /* 2 add  w17,w17,#1                                 */
        sw5_str_w(SW5_X17, SW5_X16, s->runs),       /* 3 str  w17,[x16,#runs]     this site's run count  */
        sw5_ldr_w(SW5_X17, SW5_X16, SW5_PG_FORCE_N2), /* 4 ldr w17,[x16,#0x40]   the switch             */
        sw5_cbz_w(SW5_X17, AT(5), AT(8)),           /* 5 cbz  w17, 8              off: the game's load   */
        sw5_mov_w(SW5_X8, 2),                       /* 6 mov  w8,#2               the game's 30 fps mode */
        sw5_b(AT(7), s->site + 4),                  /* 7 b    site + 4                                   */
        SW5_N2_SITE_WORD,                           /* 8 ldr  w8,[x8,#4]          the site's own word    */
        sw5_b(AT(9), s->site + 4),                  /* 9 b    site + 4                                   */
    };
#undef AT
    memcpy(v, w, sizeof w);
}

static uint8_t *sw5_page;              /* main's data page; NULL until runtime_game_patches */
static const uint8_t *sw5_block;       /* main + SW5_FRAME_BLOCK; NULL until then */
static int sw5_force;                  /* SW5_FORCE_N2 */
static int sw5_veneers;                /* 1: the veneers are in main's text (else an export without them) */
static _Atomic(uint32_t) *sw5_pg(unsigned off) { return (_Atomic(uint32_t) *)(void *)(sw5_page + off); }

static int sw5_force_requested(void) {
    const char *e = getenv("SW5_FORCE_N2");
    if (!e || !*e || !strcmp(e, "0")) return 0;
    if (!strcmp(e, "1")) return 1;
    runtime_fail("SW5_FORCE_N2 must be 0 or 1");
}

/* 1 when the function of s, its site holding site_word, has its digest. */
static int sw5_fn_is(const Module *m, const Sw5N2Site *s, uint32_t site_word) {
    uint32_t fn[0x9f4 / 4];
    _Static_assert(sizeof fn >= 0x9f4 && sizeof fn >= 0x3a0, "function copy");
    if (s->size > sizeof fn || s->size % 4) runtime_fail("SW5 force N=2: function size");
    memcpy(fn, m->base + s->fn, s->size);
    fn[(s->site - s->fn) / 4] = site_word;
    return code_guard_words(fn, s->size / 4, s->sha256);
}

static void sw5_n2_install(Module *m) {
    const uint64_t page = (m->file_size + 0x3fff) & ~0x3fffULL;   /* the page the loader maps after main */
    const uint64_t stub = SW5_N2_STUB;
    if (m->text_end != SW5_TEXT_END || (m->ro_off && m->ro_off != SW5_RO_OFF))
        runtime_fail("SW5 force N=2: main is not the 1.03 layout (TEXT_END / RO_OFF)");
    if (stub + 2 * SW5_N2_STRIDE > SW5_RO_OFF || stub + 2 * SW5_N2_STRIDE > ((SW5_TEXT_END + 0xfff) & ~0xfffULL))
        runtime_fail("SW5 force N=2: the veneers would leave main's text padding");
    if (page + 0x4000 != m->size) runtime_fail("SW5 force N=2: no data page after main");
    for (unsigned i = 0; i < 2; i++) {
        const Sw5N2Site *s = &sw5_n2_sites[i];
        if (s->fn + s->size > m->text_end || s->site < s->fn || s->site + 4 > s->fn + s->size || (s->site - s->fn) % 4)
            runtime_fail("SW5 force N=2: a site outside its function, or a function outside the text");
        if (strspn(s->sha256, "0123456789abcdef") != 64) runtime_fail("SW5 force N=2: a function digest is not 64 lowercase hex digits");
    }
    sw5_force = sw5_force_requested();
    uint32_t code[2][SW5_N2_WORDS], jump[2], have[2];
    for (unsigned i = 0; i < 2; i++) {
        sw5_n2_veneer(code[i], stub + i * SW5_N2_STRIDE, page, &sw5_n2_sites[i]);
        jump[i] = sw5_b(sw5_n2_sites[i].site, stub + i * SW5_N2_STRIDE);
        memcpy(&have[i], m->base + sw5_n2_sites[i].site, 4);
    }
#if CODE_AT_BUILD
    if (have[0] == SW5_N2_SITE_WORD && have[1] == SW5_N2_SITE_WORD) {   /* a guest library exported before this patch */
        if (sw5_force) {
            fprintf(stderr, "[sw5] force N=2: main+%#llx and main+%#llx hold the game's own load: libtotk_guest.so was exported without "
                            "the veneers (re-run native-harmonyos/prepare_guest.sh sw5196608, then build_ohos.py --version sw5196608 --guest), "
                            "or set SW5_FORCE_N2=0\n", (unsigned long long)sw5_n2_sites[0].site, (unsigned long long)sw5_n2_sites[1].site);
            runtime_fail("SW5 force N=2: SW5_FORCE_N2=1, but the embedded main text has no veneers");
        }
        fprintf(stderr, "[sw5] force N=2: off; this libtotk_guest.so carries no veneers (exported before them), so it could not be turned on\n");
        return;
    }
    for (unsigned i = 0; i < 2; i++)
        if (have[i] != jump[i]) {
            fprintf(stderr, "[sw5] force N=2 main+%#llx: embedded %08x, expected %08x (b main+%#llx)\n",
                    (unsigned long long)sw5_n2_sites[i].site, have[i], jump[i], (unsigned long long)(stub + i * SW5_N2_STRIDE));
            runtime_fail("SW5 force N=2: the embedded main text does not branch to the veneers (prepare_guest.sh sw5196608)");
        }
    for (unsigned i = 0; i < 2; i++)
        if (memcmp(m->base + stub + i * SW5_N2_STRIDE, code[i], sizeof code[i])) {
            for (unsigned k = 0; k < SW5_N2_WORDS; k++) {
                uint32_t got; memcpy(&got, m->base + stub + i * SW5_N2_STRIDE + 4 * k, 4);
                if (got != code[i][k]) fprintf(stderr, "[sw5] force N=2 veneer main+%#llx: embedded %08x, expected %08x\n",
                                               (unsigned long long)(stub + i * SW5_N2_STRIDE + 4 * k), got, code[i][k]);
            }
            runtime_fail("SW5 force N=2: the embedded veneers are not this file's");
        }
    for (unsigned i = 0; i < 2; i++)   /* the functions as the export found them */
        if (!sw5_fn_is(m, &sw5_n2_sites[i], SW5_N2_SITE_WORD)) {
            fprintf(stderr, "[sw5] force N=2: main+%#llx (%s) is not the function the veneer was made for\n",
                    (unsigned long long)sw5_n2_sites[i].fn, sw5_n2_sites[i].what);
            runtime_fail("SW5 force N=2: a patched function differs from 1.03's rewrite");
        }
#else
    for (unsigned i = 0; i < 2; i++)
        if (have[i] != SW5_N2_SITE_WORD) {
            fprintf(stderr, "[sw5] force N=2 main+%#llx: found %08x, expected %08x (ldr w8,[x8,#4])\n",
                    (unsigned long long)sw5_n2_sites[i].site, have[i], SW5_N2_SITE_WORD);
            runtime_fail("SW5 force N=2: the game's frame-mode load is not at its site (not 1.03's main)");
        }
    for (unsigned i = 0; i < 2; i++)
        if (!sw5_fn_is(m, &sw5_n2_sites[i], SW5_N2_SITE_WORD)) {
            fprintf(stderr, "[sw5] force N=2: main+%#llx (%s) is not the function the free registers were shown for\n",
                    (unsigned long long)sw5_n2_sites[i].fn, sw5_n2_sites[i].what);
            runtime_fail("SW5 force N=2: a function to patch differs from 1.03's rewrite");
        }
    for (uint64_t o = stub; o < stub + 2 * SW5_N2_STRIDE; o++)
        if (m->base[o]) runtime_fail("SW5 force N=2: main's text padding is in use");
    for (unsigned o = SW5_PG_LO; o < SW5_PG_HI; o++)
        if (m->base[page + o]) runtime_fail("SW5 force N=2: the data page's words are in use");
    for (unsigned i = 0; i < 2; i++) {
        memcpy(m->base + stub + i * SW5_N2_STRIDE, code[i], sizeof code[i]);
        memcpy(m->base + sw5_n2_sites[i].site, &jump[i], 4);
    }
#endif
    sw5_veneers = 1;
    atomic_store(sw5_pg(SW5_PG_FORCE_N2), (uint32_t)sw5_force);
    fprintf(stderr, "[sw5] force N=2 veneers at main+%#llx and main+%#llx (sites main+%#llx, main+%#llx), switch word data+%#x: %s%s\n",
            (unsigned long long)stub, (unsigned long long)(stub + SW5_N2_STRIDE), (unsigned long long)sw5_n2_sites[0].site,
            (unsigned long long)sw5_n2_sites[1].site, SW5_PG_FORCE_N2,
            sw5_force ? "ON, the game's 30 fps mode in every scene (SW5_FORCE_N2=1)" : "off, the game's own mode (SW5_FORCE_N2=0)",
            CODE_AT_BUILD ? "" : " [written into the exported text]");
}

void runtime_game_patches(Module *m) {
    if (strcmp(m->name, "main")) return;
    if (SW5_FRAME_BLOCK + SW5_BLOCK_END > m->file_size || (m->data_off && SW5_FRAME_BLOCK < m->data_off))
        runtime_fail("SW5: the frame-rate block is not in main's data");
    sw5_page = m->base + ((m->file_size + 0x3fff) & ~0x3fffULL);
    sw5_block = m->base + SW5_FRAME_BLOCK;
    sw5_n2_install(m);
}

/* ---- The frame-rate block's N, read only (docs/DESIGN-SW5.md 8.2, the log row; P1A-F 2.7) ----
   hle_nvn.c calls this at every guest present (nvnQueuePresentTexture, the presenting guest thread: the state below is
   that thread's). It reads the block's N (+8) and fps (+0xc), never writes the game's memory, and prints: the first
   value; each change, "[sw5] 帧率块 N a→b（fps …）" (the first SW5_N_LOG_CHANGES of them, then only counted); and every
   SW5_N_LOG_PRESENTS presents a line with N, the window's presents per second, the changes in the window and in all,
   the switch and each veneer's runs in the window. With the veneers in main the first line and the change lines also
   give site 1's runs so far: the block holds the initialisation's N = 1 until the first update (SW5_BLOCK_INIT), so with
   the switch on a first line "N=1 ... 站点1 跳板已跑 0 次" and a change 1→2 after it are expected; from the first update
   on N should read 2 everywhere and site 1 run about once a present (force_n2_sw5.py and P1A-F 2.2: once an update).
   P5 reads these lines to tell the N = 1 scenes' real rate (docs/DESIGN-SW5.md 8.2: below 57 fps, or voiced cut
   scenes, turns the switch on in P6). */
#define SW5_N_LOG_PRESENTS 300
#define SW5_N_LOG_CHANGES 64
static uint64_t sw5_presents, sw5_changes, sw5_win_changes, sw5_win_ns, sw5_win_at;   /* sw5_win_at: the window's first present */
static uint32_t sw5_n_last, sw5_fps_last, sw5_win_runs[2];

static uint32_t sw5_block_u32(unsigned off) { return __atomic_load_n((const uint32_t *)(const void *)(sw5_block + off), __ATOMIC_RELAXED); }
static uint32_t sw5_runs(unsigned i) { return sw5_veneers ? atomic_load_explicit(sw5_pg(i ? SW5_PG_RUNS2 : SW5_PG_RUNS1), memory_order_relaxed) : 0; }

void runtime_frame_step_update(uint64_t now_ns) {
    if (!sw5_block) return;
    const uint32_t n = sw5_block_u32(SW5_BLOCK_N), fps = sw5_block_u32(SW5_BLOCK_FPS);
    char site1[48] = "";   /* site 1's runs so far, with the veneers in main */
    if (sw5_veneers) snprintf(site1, sizeof site1, "，站点1 跳板已跑 %u 次", sw5_runs(0));
    if (!sw5_presents++) {
        sw5_n_last = n; sw5_fps_last = fps; sw5_win_ns = now_ns; sw5_win_at = 1;
        sw5_win_runs[0] = sw5_runs(0); sw5_win_runs[1] = sw5_runs(1);
        fprintf(stderr, "[sw5] 帧率块 N=%u（fps %u），第一次出图时读到；强制 N=2 %s%s\n", n, fps,
                !sw5_veneers ? "不可用（guest 库里没有跳板）" : sw5_force ? "开" : "关", site1);
    } else if (n != sw5_n_last) {
        sw5_changes++; sw5_win_changes++;
        if (sw5_changes <= SW5_N_LOG_CHANGES)
            fprintf(stderr, "[sw5] 帧率块 N %u→%u（fps %u→%u），第 %llu 次出图，第 %llu 次变化%s%s\n", sw5_n_last, n, sw5_fps_last, fps,
                    (unsigned long long)sw5_presents, (unsigned long long)sw5_changes, site1,
                    sw5_changes == SW5_N_LOG_CHANGES ? "；以后的变化只在每 300 次出图的行里计数" : "");
        sw5_n_last = n; sw5_fps_last = fps;
    }
    if (sw5_presents % SW5_N_LOG_PRESENTS == 0) {
        const double s = now_ns > sw5_win_ns ? (double)(now_ns - sw5_win_ns) * 1e-9 : 0;
        const uint32_t r0 = sw5_runs(0), r1 = sw5_runs(1);
        char runs[96];
        if (sw5_veneers) snprintf(runs, sizeof runs, "跳板 站点1 +%u 站点2 +%u", r0 - sw5_win_runs[0], r1 - sw5_win_runs[1]);
        else snprintf(runs, sizeof runs, "guest 库里没有跳板");
        fprintf(stderr, "[sw5] 帧率块 N=%u（fps %u）：这 %u 次出图 %.1f 次/s，N 变化 %llu 次，累计 %llu 次；强制 N=2 %s，%s\n", n, fps,
                SW5_N_LOG_PRESENTS, s > 0 ? (double)(sw5_presents - sw5_win_at) / s : 0.0, (unsigned long long)sw5_win_changes,
                (unsigned long long)sw5_changes, !sw5_veneers ? "不可用" : sw5_force ? "开" : "关", runs);
        sw5_win_changes = 0; sw5_win_ns = now_ns; sw5_win_at = sw5_presents; sw5_win_runs[0] = r0; sw5_win_runs[1] = r1;
    }
}

/* What else the shared runtime asks the game-patch file (runtime/runtime.h): Tears of the Kingdom's output and scene
   overrides, its frame-step pin and the aspect switch. Samurai Warriors 5 has none of them: the game's own sizes (so
   runtime_output_res_extra_bytes stays 0: services.c's application pool and romfs.c count on it) and the game's own frame
   timing (runtime_frame_step_update above only reads; hle_nvn.c imports runtime_frame_step_seconds weakly: absent here). */
#include "runtime.h"
int runtime_output_res(unsigned *w, unsigned *h) { (void)w; (void)h; return 0; }
uint64_t runtime_output_res_extra_bytes(void) { return 0; }
int runtime_render_res(unsigned *w, unsigned *h) { (void)w; (void)h; return 0; }
int runtime_output_mode_cycle(void) { return 0; }
void runtime_frame_step_pin(double ms) { (void)ms; }
float runtime_aspect_now(void) { return 0; }
int runtime_aspect_toggle(void) { return 0; }

/* The SDK functions the host answers for Samurai Warriors 5 are in sw5_hle.c (runtime_sw5_override, first) and
   ksa_hle.c (GAME_SDK_OLD, runtime_ksa_override; docs/DESIGN-SW5.md S8, 5.15). */
#endif /* TOTK_GAME_SW5 */
