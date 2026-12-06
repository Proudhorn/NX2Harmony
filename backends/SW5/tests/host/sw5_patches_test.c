/* Host test: Samurai Warriors 5's game-code patch file (native-harmonyos/overlay/runtime/game_patches_sw5.c; docs/DESIGN-SW5.md
   S17, 8.2): "force N = 2" (the two veneers and the switch word on main's data page) and the frame-rate block's N log.
   game_patches_sw5.c is included whole, with tools/export_text.c (its main renamed) for the export's own runtime_fail and
   host_sha256, as prepare_guest.sh links them. Built twice by run_sw5_host.py: the export form (SW5_TEST_DEVICE 0,
   CODE_AT_BUILD 0: writes the words) and the device form (SW5_TEST_DEVICE 1, CODE_AT_BUILD 1: only checks them, fed the
   text the export form wrote). No game file is read: the module is synthetic, zero but for code_guard.h's stand-in words
   in the two functions and the game's load ldr w8,[x8,#4] at the two sites; run_sw5_host.py passes the two functions'
   digests of these stand-in words as SW5_N2_FN1_SHA256 / SW5_N2_FN2_SHA256, the layout (TEXT_END, RO_OFF, the sites,
   the frame-rate block) is the file's own, the image size 1.03's (main.patched.bin, 0x2732a28 bytes).
   Every case runs in a child process (the file's state is static, and a refusal is runtime_fail, which exits): its
   exit status and its stderr are judged by the parent.
     export form:  ./test export <x0 out>   install with SW5_FORCE_N2 unset / 0 / 1 / 2; the words written and nothing else;
                   the page's switch word; the refusals (a site's word, a function's word, the padding, the page, the
                   layout); the N log; writes the exported text to <x0 out> for the device form and the emulation;
     device form:  ./test device <x0 in>     install on that text with the switch unset / 1; the refusals (a veneer word, a
                   site's branch, one site patched and one not, a function's word, an export without the veneers and the
                   switch on); an export without the veneers and the switch off accepted; the N log with the run counts.
   run_sw5_host.py then disassembles the exported veneers with capstone and runs them with unicorn (sw5_n2_emulate).
   A failed check prints "FAIL [n2]". */
#if SW5_TEST_DEVICE
#define CODE_AT_BUILD 1
#else
#define CODE_AT_BUILD 0
#endif
#define main export_text_main
#include "export_text.c"
#undef main
#include "game_patches_sw5.c"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; fprintf(stderr, "FAIL [n2] %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

#define T_FILE_SIZE 0x2732a28ULL   /* 1.03's main.patched.bin */
#define T_PAGE (((T_FILE_SIZE) + 0x3fff) & ~0x3fffULL)
#define T_X0 ((SW5_TEXT_END + 0x3fff) & ~0x3fffULL)

static uint32_t get(const Module *m, uint64_t off) { uint32_t w; memcpy(&w, m->base + off, 4); return w; }
static void put(Module *m, uint64_t off, uint32_t w) { memcpy(m->base + off, &w, 4); }

/* The synthetic main: what the export reads (the rewrite's image) and what the loader maps on the device. */
static Module synthetic(void) {
    Module m;
    memset(&m, 0, sizeof m);
    m.name = "main"; m.file_size = (size_t)T_FILE_SIZE; m.size = (size_t)(T_PAGE + 0x4000);
    m.text_end = SW5_TEXT_END; m.ro_off = SW5_RO_OFF; m.data_off = 0x1d62000;
    m.base = calloc(1, m.size);
    if (!m.base) { perror("calloc"); exit(4); }
    for (unsigned i = 0; i < 2; i++) {
        const Sw5N2Site *s = &sw5_n2_sites[i];
        for (uint64_t o = s->fn; o < s->fn + s->size; o += 4) put(&m, o, code_guard_standin(o));
        put(&m, s->site, SW5_N2_SITE_WORD);
    }
    return m;
}

/* ---- children: each case in its own process ---- */
typedef void (*case_fn)(const char *arg);
static char g_out[1 << 16];
/* 0 = the case passed: want_refusal 0 wants exit 0, else exit 1 and want_text in the output (export_text's runtime_fail) */
static void run_case(const char *name, case_fn fn, const char *arg, int want_refusal, const char *want_text) {
    fflush(stdout); fflush(stderr);
    FILE *cap = tmpfile();
    if (!cap) { perror("tmpfile"); exit(4); }
    pid_t pid = fork();
    if (pid < 0) { perror("fork"); exit(4); }
    if (!pid) {
        dup2(fileno(cap), 2);
        fn(arg);
        fflush(stderr);
        _exit(failures ? 3 : 0);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    rewind(cap);
    size_t n = fread(g_out, 1, sizeof g_out - 1, cap); g_out[n] = 0; fclose(cap);
    int code = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
    int ok = want_refusal ? code == 1 && strstr(g_out, "export_text: FAIL: ") && (!want_text || strstr(g_out, want_text))
                          : code == 0 && (!want_text || strstr(g_out, want_text));
    checks++;
    if (!ok) {
        failures++;
        fprintf(stderr, "FAIL [n2] %s: exit %d, wanted %s%s%s\n--- its stderr ---\n%s--- end ---\n", name, code,
                want_refusal ? "a refusal" : "success", want_text ? " with " : "", want_text ? want_text : "", g_out);
    } else {
        fprintf(stderr, "  case %s: %s\n", name, want_refusal ? "refused as it must" : "ok");
    }
}

static void set_switch(const char *v) { if (v) setenv("SW5_FORCE_N2", v, 1); else unsetenv("SW5_FORCE_N2"); }
static uint32_t page_word(const Module *m, unsigned off) { return get(m, T_PAGE + off); }

/* The N log: a scripted block over 600 presents at 60 per second, N 1 -> 2 at present 100, 2 -> 1 at 400; the
   image must not change (read only). runs_per_present: what the test adds to site 1's run count (a stand-in for the
   veneer) per present, to see the window's run count. */
static void nlog_script(Module *m, unsigned runs_per_present, int want_veneers) {
    uint32_t *blk = (uint32_t *)(void *)(m->base + SW5_FRAME_BLOCK);
    blk[0] = 1; blk[1] = blk[4] = 0x42700000u;   /* {1, 60.0, N, fps, 60.0}: the words the log does not read are not zero either */
    blk[2] = 1; blk[3] = 60;
    uint8_t *before = malloc(m->size);
    if (!before) { perror("malloc"); exit(4); }
    for (unsigned p = 1; p <= 600; p++) {
        if (p == 100) { blk[2] = 2; blk[3] = 30; }
        if (p == 400) { blk[2] = 1; blk[3] = 60; }
        if (p == 1) memcpy(before, m->base, m->size);
        runtime_frame_step_update((uint64_t)p * 16666667ULL);
        if (p == 1) { CHECK(!memcmp(before, m->base, m->size)); }
        if (runs_per_present) { uint32_t r = page_word(m, SW5_PG_RUNS1) + runs_per_present; put(m, T_PAGE + SW5_PG_RUNS1, r); }
    }
    /* read only: nothing in the image or the page changed but what the test itself wrote */
    if (runs_per_present) put(m, T_PAGE + SW5_PG_RUNS1, get(m, T_PAGE + SW5_PG_RUNS1) - 600 * runs_per_present);
    blk[2] = 1; blk[3] = 60;   /* the test's own writes undone: the rest must be as it was */
    CHECK(!memcmp(before, m->base, m->size));
    free(before);
    (void)want_veneers;
}
static int count(const char *hay, const char *needle) { int n = 0; for (const char *p = hay; (p = strstr(p, needle)); p++) n++; return n; }

#if !SW5_TEST_DEVICE
/* ---------------- export form ---------------- */
static const char *g_x0_out;

static void case_install(const char *sw) {   /* the install; then exactly the expected words differ */
    set_switch(sw);
    Module m = synthetic();
    Module orig = synthetic();
    runtime_game_patches(&m);
    const uint64_t stub = SW5_N2_STUB;
    unsigned differ = 0;
    for (uint64_t o = 0; o < m.size; o += 4) if (get(&m, o) != get(&orig, o)) differ++;
    unsigned expect_page = sw && !strcmp(sw, "1") ? 1 : 0;
    CHECK(differ == 2 + 2 * SW5_N2_WORDS + expect_page);   /* two branches, two veneers, the switch word when on */
    for (unsigned i = 0; i < 2; i++) {
        const Sw5N2Site *s = &sw5_n2_sites[i];
        uint64_t v = stub + i * SW5_N2_STRIDE;
        CHECK(get(&m, s->site) == (0x14000000u | (uint32_t)(((int64_t)v - (int64_t)s->site) >> 2 & 0x3ffffff)));   /* b <veneer> */
        CHECK(get(&m, v + 4 * 8) == SW5_N2_SITE_WORD);   /* the veneer replays the site's own word */
        CHECK(get(&m, v + 4 * SW5_N2_WORDS) == 0);       /* nothing past the veneer */
    }
    CHECK(page_word(&m, SW5_PG_FORCE_N2) == expect_page);
    CHECK(page_word(&m, SW5_PG_RUNS1) == 0 && page_word(&m, SW5_PG_RUNS2) == 0);
    CHECK(sw5_veneers == 1 && sw5_force == (int)expect_page);
    if (g_x0_out && !sw) {   /* the exported text, for the device form and the emulation */
        FILE *f = fopen(g_x0_out, "wb");
        CHECK(f && fwrite(m.base, 1, T_X0, f) == T_X0 && fclose(f) == 0);
    }
}
static void case_bad_site(const char *which) {
    Module m = synthetic();
    put(&m, sw5_n2_sites[which[0] - '1'].site, 0xb9400908u);   /* ldr w8,[x8,#8]: another word at the site */
    runtime_game_patches(&m);
}
static void case_bad_fn(const char *which) {
    Module m = synthetic();
    const Sw5N2Site *s = &sw5_n2_sites[which[0] - '1'];
    put(&m, s->fn + s->size - 4, get(&m, s->fn + s->size - 4) ^ 1);   /* the function's last word, not the site */
    runtime_game_patches(&m);
}
static void case_padding(const char *at) {
    Module m = synthetic();
    m.base[SW5_N2_STUB + strtoul(at, NULL, 0)] = 1;
    runtime_game_patches(&m);
}
static void case_page(const char *at) {
    Module m = synthetic();
    m.base[T_PAGE + strtoul(at, NULL, 0)] = 1;
    runtime_game_patches(&m);
}
static void case_layout(const char *what) {
    Module m = synthetic();
    if (!strcmp(what, "text_end")) m.text_end += 0x20;
    else if (!strcmp(what, "ro_off")) m.ro_off += 0x1000;
    else if (!strcmp(what, "no page")) m.size -= 0x4000;
    else if (!strcmp(what, "block")) m.file_size = SW5_FRAME_BLOCK + 8, m.size = (size_t)(((m.file_size + 0x3fff) & ~0x3fffULL) + 0x4000);
    runtime_game_patches(&m);
}
static void case_free_page_words(const char *unused) {   /* the page bytes outside the file's table may hold anything */
    (void)unused;
    Module m = synthetic();
    for (unsigned o = 0; o < 0x4000; o++) if (o < SW5_PG_LO || o >= SW5_PG_HI) m.base[T_PAGE + o] = 0xa5;
    runtime_game_patches(&m);
    CHECK(sw5_veneers == 1);
}
static void case_nlog(const char *unused) {
    (void)unused;
    Module m = synthetic();
    runtime_game_patches(&m);
    nlog_script(&m, 0, 1);
}
static void case_nlog_many(const char *unused) {   /* 70 changes: 64 change lines, the last saying the rest are only counted */
    (void)unused;
    Module m = synthetic();
    runtime_game_patches(&m);
    uint32_t *blk = (uint32_t *)(void *)(m.base + SW5_FRAME_BLOCK);
    for (unsigned p = 1; p <= 300; p++) {
        blk[2] = p <= 71 ? 1 + (p & 1) : 2; blk[3] = 60 / blk[2];
        runtime_frame_step_update((uint64_t)p * 16666667ULL);
    }
}

/* real <main.patched.bin> <x0>: 1.03's verified rewrite (built without the test's digests: the file's own). The export
   on it writes exactly the given text (the one prepare_guest.sh exported); a site's word or a function's word changed
   in memory is refused. */
static const char *g_real_image, *g_real_x0;
static Module real_main(void) {
    FILE *f = fopen(g_real_image, "rb");
    if (!f) { fprintf(stderr, "FAIL [n2] cannot open %s\n", g_real_image); exit(4); }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    Module m;
    memset(&m, 0, sizeof m);
    m.name = "main"; m.file_size = (size_t)n; m.size = (size_t)(((m.file_size + 0x3fff) & ~0x3fffULL) + 0x4000);
    m.text_end = SW5_TEXT_END;   /* as tools/export_text.c: no RO_OFF / DATA_OFF */
    m.base = calloc(1, m.size);
    if (!m.base || fread(m.base, 1, m.file_size, f) != m.file_size) { fprintf(stderr, "FAIL [n2] cannot read %s\n", g_real_image); exit(4); }
    fclose(f);
    return m;
}
static void case_real_export(const char *unused) {
    (void)unused;
    Module m = real_main();
    runtime_game_patches(&m);
    uint8_t *x0 = malloc(T_X0);
    FILE *f = fopen(g_real_x0, "rb");
    CHECK(x0 && f && fread(x0, 1, T_X0, f) == T_X0);
    if (f) fclose(f);
    CHECK(x0 && !memcmp(x0, m.base, T_X0));   /* the same words as prepare_guest.sh's export */
    free(x0);
}
static void case_real_bad(const char *what) {
    Module m = real_main();
    if (!strcmp(what, "site1")) put(&m, sw5_n2_sites[0].site, get(&m, sw5_n2_sites[0].site) ^ 0x400);
    if (!strcmp(what, "site2")) put(&m, sw5_n2_sites[1].site, get(&m, sw5_n2_sites[1].site) ^ 0x400);
    if (!strcmp(what, "fn1")) put(&m, sw5_n2_sites[0].fn + 4, get(&m, sw5_n2_sites[0].fn + 4) ^ 1);
    runtime_game_patches(&m);
}

int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "real")) {
        g_real_image = argv[2]; g_real_x0 = argv[3];
        run_case("1.03: the export writes prepare_guest.sh's text", case_real_export, NULL, 0, "[written into the exported text]");
        run_case("1.03 with site 1's word changed", case_real_bad, "site1", 1, "the game's frame-mode load is not at its site");
        run_case("1.03 with site 2's word changed", case_real_bad, "site2", 1, "the game's frame-mode load is not at its site");
        run_case("1.03 with a word of function 1 changed", case_real_bad, "fn1", 1, "a function to patch differs from 1.03's rewrite");
        fprintf(stderr, "%s: %d checks, %d failed\n", failures ? "FAIL" : "PASS", checks, failures);
        return failures != 0;
    }
    if (argc != 3 || strcmp(argv[1], "export")) { fprintf(stderr, "usage: %s export <x0 out> | real <main.patched.bin> <x0>\n", argv[0]); return 2; }
    g_x0_out = argv[2];
    run_case("install, switch unset (writes the x0 file)", case_install, NULL, 0, "[sw5] force N=2 veneers at main+0x145b5e0 and main+0x145b620");
    run_case("install, SW5_FORCE_N2=0", case_install, "0", 0, "off, the game's own mode (SW5_FORCE_N2=0) [written into the exported text]");
    run_case("install, SW5_FORCE_N2=1", case_install, "1", 0, "ON, the game's 30 fps mode in every scene (SW5_FORCE_N2=1)");
    run_case("SW5_FORCE_N2=2", case_install, "2", 1, "SW5_FORCE_N2 must be 0 or 1");
    run_case("SW5_FORCE_N2=on", case_install, "on", 1, "SW5_FORCE_N2 must be 0 or 1");
    set_switch(NULL);
    run_case("site 1 holds another word", case_bad_site, "1", 1, "the game's frame-mode load is not at its site");
    run_case("site 2 holds another word", case_bad_site, "2", 1, "the game's frame-mode load is not at its site");
    run_case("function 1 word changed", case_bad_fn, "1", 1, "a function to patch differs from 1.03's rewrite");
    run_case("function 2 word changed", case_bad_fn, "2", 1, "a function to patch differs from 1.03's rewrite");
    run_case("padding in use (first byte)", case_padding, "0", 1, "main's text padding is in use");
    run_case("padding in use (last byte)", case_padding, "0x7f", 1, "main's text padding is in use");
    run_case("page word in use (+0x40)", case_page, "0x40", 1, "the data page's words are in use");
    run_case("page word in use (+0x4b)", case_page, "0x4b", 1, "the data page's words are in use");
    run_case("other page bytes may hold anything", case_free_page_words, NULL, 0, NULL);
    run_case("TEXT_END moved", case_layout, "text_end", 1, "main is not the 1.03 layout");
    run_case("RO_OFF moved", case_layout, "ro_off", 1, "main is not the 1.03 layout");
    run_case("no data page", case_layout, "no page", 1, "no data page after main");
    run_case("block past the image", case_layout, "block", 1, "the frame-rate block is not in main's data");
    run_case("N log", case_nlog, NULL, 0, NULL);
    {
        const char *o = g_out;
        int ok = strstr(o, "[sw5] 帧率块 N=1（fps 60），第一次出图时读到；强制 N=2 关，站点1 跳板已跑 0 次\n") &&
                 strstr(o, "[sw5] 帧率块 N 1→2（fps 60→30），第 100 次出图，第 1 次变化，站点1 跳板已跑 0 次\n") &&
                 strstr(o, "[sw5] 帧率块 N 2→1（fps 30→60），第 400 次出图，第 2 次变化，站点1 跳板已跑 0 次\n") &&
                 strstr(o, "[sw5] 帧率块 N=2（fps 30）：这 300 次出图 60.0 次/s，N 变化 1 次，累计 1 次；强制 N=2 关，跳板 站点1 +0 站点2 +0\n") &&
                 strstr(o, "[sw5] 帧率块 N=1（fps 60）：这 300 次出图 60.0 次/s，N 变化 1 次，累计 2 次；强制 N=2 关，跳板 站点1 +0 站点2 +0\n") &&
                 count(o, "[sw5] 帧率块") == 5;
        CHECK(ok);
        if (!ok) fprintf(stderr, "--- N log ---\n%s--- end ---\n", o);
    }
    run_case("N log, 70 changes", case_nlog_many, NULL, 0, NULL);
    {
        const char *o = g_out;
        int ok = count(o, "次变化") == 64 && count(o, "→") == 128 && strstr(o, "第 64 次变化，站点1 跳板已跑 0 次；以后的变化只在每 300 次出图的行里计数\n") && !strstr(o, "第 65 次变化") &&
                 strstr(o, "N 变化 70 次，累计 70 次");
        CHECK(ok);
        if (!ok) fprintf(stderr, "--- N log ---\n%s--- end ---\n", o);
    }
    fprintf(stderr, "%s: %d checks, %d failed\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures != 0;
}

#else
/* ---------------- device form ---------------- */
static const char *g_x0_in;

static Module exported(void) {   /* the synthetic main with the export form's text, as libtotk_guest.so maps it */
    Module m = synthetic();
    FILE *f = fopen(g_x0_in, "rb");
    if (!f || fread(m.base, 1, T_X0, f) != T_X0) { fprintf(stderr, "FAIL [n2] cannot read the exported text %s\n", g_x0_in); exit(4); }
    fclose(f);
    return m;
}
static void case_device(const char *sw) {
    set_switch(sw);
    Module m = exported();
    Module e = exported();
    runtime_game_patches(&m);
    unsigned on = sw && !strcmp(sw, "1");
    CHECK(sw5_veneers == 1 && sw5_force == (int)on);
    CHECK(page_word(&m, SW5_PG_FORCE_N2) == on);
    put(&m, T_PAGE + SW5_PG_FORCE_N2, 0);
    CHECK(!memcmp(m.base, e.base, m.size));   /* the device writes only the switch word */
}
static void case_old_library(const char *sw) {   /* an export made before the veneers: both sites the game's load */
    set_switch(sw);
    Module m = synthetic();
    Module e = synthetic();
    runtime_game_patches(&m);
    CHECK(sw5_veneers == 0);
    CHECK(!memcmp(m.base, e.base, m.size));   /* nothing written, not even the switch word */
    nlog_script(&m, 0, 0);
}
static void case_veneer_word(const char *which) {
    Module m = exported();
    uint64_t at = SW5_N2_STUB + (which[0] - '1') * SW5_N2_STRIDE + 4 * 6;   /* mov w8,#2 -> mov w8,#1 */
    put(&m, at, get(&m, at) ^ (3u << 5));
    runtime_game_patches(&m);
}
static void case_site_branch(const char *which) {
    Module m = exported();
    const Sw5N2Site *s = &sw5_n2_sites[which[0] - '1'];
    put(&m, s->site, get(&m, s->site) + 1);   /* b <veneer + 4> */
    runtime_game_patches(&m);
}
static void case_mixed(const char *which) {   /* one site patched, the other still the game's load */
    Module m = exported();
    put(&m, sw5_n2_sites[which[0] - '1'].site, SW5_N2_SITE_WORD);
    runtime_game_patches(&m);
}
static void case_fn_word(const char *which) {
    Module m = exported();
    const Sw5N2Site *s = &sw5_n2_sites[which[0] - '1'];
    put(&m, s->fn, get(&m, s->fn) ^ 0x100);
    runtime_game_patches(&m);
}
static void case_nlog_runs(const char *sw) {   /* with the veneers: the window's run counts */
    set_switch(sw);
    Module m = exported();
    runtime_game_patches(&m);
    nlog_script(&m, 1, 1);
}

/* real <main.patched.bin> <x0>: 1.03's verified rewrite with the text prepare_guest.sh exported (built without the
   test's digests: the file's own). The device's checks pass with the switch unset and on; the rewrite's own text (an
   export without the veneers) is accepted with the switch off and refused with it on. */
static const char *g_real_image;
static Module real_main(int with_x0) {
    FILE *f = fopen(g_real_image, "rb");
    if (!f) { fprintf(stderr, "FAIL [n2] cannot open %s\n", g_real_image); exit(4); }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    Module m;
    memset(&m, 0, sizeof m);
    m.name = "main"; m.file_size = (size_t)n; m.size = (size_t)(((m.file_size + 0x3fff) & ~0x3fffULL) + 0x4000);
    m.text_end = SW5_TEXT_END; m.ro_off = SW5_RO_OFF; m.data_off = 0x1d62000;
    m.base = calloc(1, m.size);
    if (!m.base || fread(m.base, 1, m.file_size, f) != m.file_size) { fprintf(stderr, "FAIL [n2] cannot read %s\n", g_real_image); exit(4); }
    fclose(f);
    if (with_x0) {
        f = fopen(g_x0_in, "rb");
        if (!f || fread(m.base, 1, T_X0, f) != T_X0) { fprintf(stderr, "FAIL [n2] cannot read the exported text %s\n", g_x0_in); exit(4); }
        fclose(f);
    }
    return m;
}
static void case_real(const char *sw) {
    set_switch(sw);
    Module m = real_main(1);
    runtime_game_patches(&m);
    CHECK(sw5_veneers == 1 && page_word(&m, SW5_PG_FORCE_N2) == (uint32_t)(sw && !strcmp(sw, "1")));
}
static void case_real_old(const char *sw) {
    set_switch(sw);
    Module m = real_main(0);
    runtime_game_patches(&m);
    CHECK(sw5_veneers == 0);
}

int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "real")) {
        g_real_image = argv[2]; g_x0_in = argv[3];
        run_case("1.03 exported text, switch unset", case_real, NULL, 0, "off, the game's own mode (SW5_FORCE_N2=0)\n");
        run_case("1.03 exported text, SW5_FORCE_N2=1", case_real, "1", 0, "ON, the game's 30 fps mode in every scene (SW5_FORCE_N2=1)\n");
        run_case("1.03 rewrite without veneers, switch off", case_real_old, NULL, 0, "carries no veneers (exported before them)");
        run_case("1.03 rewrite without veneers, switch on", case_real_old, "1", 1, "SW5_FORCE_N2=1, but the embedded main text has no veneers");
        fprintf(stderr, "%s: %d checks, %d failed\n", failures ? "FAIL" : "PASS", checks, failures);
        return failures != 0;
    }
    if (argc != 3 || strcmp(argv[1], "device")) { fprintf(stderr, "usage: %s device <x0 in> | real <main.patched.bin> <x0>\n", argv[0]); return 2; }
    g_x0_in = argv[2];
    run_case("device, switch unset", case_device, NULL, 0, "off, the game's own mode (SW5_FORCE_N2=0)\n");
    run_case("device, SW5_FORCE_N2=1", case_device, "1", 0, "ON, the game's 30 fps mode in every scene (SW5_FORCE_N2=1)\n");
    run_case("device, SW5_FORCE_N2=x", case_device, "x", 1, "SW5_FORCE_N2 must be 0 or 1");
    run_case("export without veneers, switch off", case_old_library, NULL, 0, "carries no veneers (exported before them)");
    run_case("export without veneers, switch on", case_old_library, "1", 1, "SW5_FORCE_N2=1, but the embedded main text has no veneers");
    set_switch(NULL);
    run_case("veneer 1 word changed", case_veneer_word, "1", 1, "the embedded veneers are not this file's");
    run_case("veneer 2 word changed", case_veneer_word, "2", 1, "the embedded veneers are not this file's");
    run_case("site 1 branches elsewhere", case_site_branch, "1", 1, "does not branch to the veneers");
    run_case("site 2 branches elsewhere", case_site_branch, "2", 1, "does not branch to the veneers");
    run_case("site 1 not patched, site 2 patched", case_mixed, "1", 1, "does not branch to the veneers");
    run_case("site 2 not patched, site 1 patched", case_mixed, "2", 1, "does not branch to the veneers");
    run_case("function 1 word changed", case_fn_word, "1", 1, "a patched function differs from 1.03's rewrite");
    run_case("function 2 word changed", case_fn_word, "2", 1, "a patched function differs from 1.03's rewrite");
    run_case("N log with the veneers, switch on", case_nlog_runs, "1", 0, NULL);
    {
        const char *o = g_out;
        int ok = strstr(o, "[sw5] 帧率块 N=1（fps 60），第一次出图时读到；强制 N=2 开，站点1 跳板已跑 0 次\n") &&
                 strstr(o, "[sw5] 帧率块 N 1→2（fps 60→30），第 100 次出图，第 1 次变化，站点1 跳板已跑 99 次\n") &&
                 strstr(o, "[sw5] 帧率块 N 2→1（fps 30→60），第 400 次出图，第 2 次变化，站点1 跳板已跑 399 次\n") &&
                 strstr(o, "：这 300 次出图 60.0 次/s，N 变化 1 次，累计 1 次；强制 N=2 开，跳板 站点1 +299 站点2 +0\n") &&
                 strstr(o, "：这 300 次出图 60.0 次/s，N 变化 1 次，累计 2 次；强制 N=2 开，跳板 站点1 +300 站点2 +0\n");
        CHECK(ok);
        if (!ok) fprintf(stderr, "--- N log ---\n%s--- end ---\n", o);
    }
    run_case("N log without the veneers", case_old_library, NULL, 0, NULL);
    {
        const char *o = g_out;
        int ok = strstr(o, "[sw5] 帧率块 N=1（fps 60），第一次出图时读到；强制 N=2 不可用（guest 库里没有跳板）\n") &&
                 strstr(o, "[sw5] 帧率块 N 1→2（fps 60→30），第 100 次出图，第 1 次变化\n") && !strstr(o, "跳板已跑") &&
                 strstr(o, "累计 2 次；强制 N=2 不可用，guest 库里没有跳板\n");
        CHECK(ok);
        if (!ok) fprintf(stderr, "--- N log ---\n%s--- end ---\n", o);
    }
    fprintf(stderr, "%s: %d checks, %d failed\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures != 0;
}
#endif
