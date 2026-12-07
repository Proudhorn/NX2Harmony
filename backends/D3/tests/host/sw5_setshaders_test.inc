/* The checks of the SetShaders control-section copy test (docs/DESIGN-SW5.md 7.5 item 1, X19; section 10 P1 "主机单元测试",
   SetShaders 复制): after the game frees (and scribbles over) its control sections, the key read from the program's control
   pointers is the one read from the game's sections at SetShaders, by vk_shader.c's own ctl_key_len rule (cut out with
   the block, sw5_setshaders_stubs.h); the copies go in the order drain, table release, free. A failed check prints
   "FAIL [setshaders] ...". Built by run_sw5_host.py (stubs, the cut blocks, then this file). */
static uint64_t key_of(const uint8_t *c) {   /* FNV-1a over the bytes the key reads (vk_shader.c hashes the same bytes with SHA-256) */
    uint64_t h = 1469598103934665603ull; uint32_t n = ctl_key_len(c);
    for (uint32_t i = 0; i < n; i++) h = (h ^ c[i]) * 1099511628211ull;
    return h;
}
static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; fprintf(stderr, "FAIL [setshaders] %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)
static uint8_t *make_ctl(uint32_t len_field, unsigned seed, size_t alloc) {
    uint8_t *c = malloc(alloc);
    for (size_t i = 0; i < alloc; i++) c[i] = (uint8_t)(seed * 131u + i * 7u);
    memcpy(c + 0x20, &len_field, 4);
    return c;
}
/* R before every F of one release, and the drain before R */
static int order_ok(const char *e) { const char *r = strchr(e, 'R'), *f = strchr(e, 'F'); return !f || (r && r < f && strchr(e, 'D') && strchr(e, 'D') < r); }
int main(void) {
    /* A. sw5_ctl_take / sw5_ctl_release on their own (the first form's checks, release now by program) */
    uint8_t *c0 = make_ctl(0x12345678u, 1, 0x880), *c1 = make_ctl(0x850, 2, 0x850), *c2 = make_ctl(0x7d1, 3, 0x7d1);
    uint64_t k0 = key_of(c0), k1 = key_of(c1), k2 = key_of(c2);
    prog_t p = {.magic = 1, .nstage = 4, .serial = 77};
    p.sd[0] = (NVNshaderData){0x1000, c0}; p.sd[1] = (NVNshaderData){0x2000, c1}; p.sd[2] = (NVNshaderData){0x3000, c2};
    p.sd[3] = (NVNshaderData){0x4000, NULL};
    sw5_ctl_take(&p); prepare(&p);
    CHECK(p.sd[0].control != c0 && p.sd[1].control != c1 && p.sd[2].control != c2, "the program points at copies");
    CHECK(p.sd[3].control == NULL, "a NULL control stays NULL");
    CHECK(p.sd[0].data == 0x1000 && p.sd[2].data == 0x3000, "the code addresses are not touched");
    memset(c0, 0xaa, 0x880); memset(c1, 0x55, 0x850); memset(c2, 0x11, 0x7d1);
    free(c0); free(c1); free(c2);
    CHECK(key_of(p.sd[0].control) == k0, "stage 0 key changed after the game freed its control section");
    CHECK(key_of(p.sd[1].control) == k1, "stage 1 key changed");
    CHECK(key_of(p.sd[2].control) == k2, "stage 2 key changed");
    {   const uint8_t *c = p.sd[2].control; int zero = 1; for (int i = 0x7d1; i < 0x880; i++) zero &= c[i] == 0;
        CHECK(zero, "bytes past a 0x7d1 section are zero in the copy"); }
    CHECK(g_sw5_ctl_live == 1 && g_sw5_ctl_set == 1, "live %llu set %llu", (unsigned long long)g_sw5_ctl_live, (unsigned long long)g_sw5_ctl_set);
    prog_t z = {.magic = 1, .serial = 0}, u = {.magic = 1, .serial = 12345};
    ev_reset(); sw5_ctl_release(&z); sw5_ctl_release(&u);
    CHECK(drains == 0 && releases == 0 && g_sw5_ctl_live == 1 && !ev[0], "releasing what is not listed changed something (%s)", ev);
    ev_reset(); sw5_ctl_release(&p);
    CHECK(!strcmp(ev, "DRFFFF") && g_sw5_ctl_live == 0 && !tab_has(77), "release: events %s (want DRFFFF: drain, table, 3 copies + entry), live %llu", ev, (unsigned long long)g_sw5_ctl_live);
    ev_reset(); sw5_ctl_release(&p);
    CHECK(!ev[0], "a second release did something (%s)", ev);
    enum { N = 64 };
    prog_t q[N]; uint8_t *cs[N];
    for (int i = 0; i < N; i++) {
        cs[i] = make_ctl(0x850, 10 + i, 0x850);
        q[i] = (prog_t){.magic = 1, .nstage = 1, .serial = 1000 + (uint64_t)i * SW5_CTL_BUCKETS};
        q[i].sd[0] = (NVNshaderData){0x5000, cs[i]};
        sw5_ctl_take(&q[i]); prepare(&q[i]);
    }
    CHECK(g_sw5_ctl_live == N, "live %llu", (unsigned long long)g_sw5_ctl_live);
    for (int i = 0; i < N; i += 2) sw5_ctl_release(&q[i]);
    for (int i = 1; i < N; i += 2) CHECK(key_of(q[i].sd[0].control) == key_of(cs[i]), "program %d lost its copy when its neighbours went", i);
    for (int i = 1; i < N; i += 2) sw5_ctl_release(&q[i]);
    CHECK(g_sw5_ctl_live == 0, "live %llu after all releases", (unsigned long long)g_sw5_ctl_live);
    for (int i = 0; i < N; i++) { CHECK(!tab_has(q[i].serial), "program %d still in the table", i); free(cs[i]); }

    /* B. the entry points as hle_nvn.c has them */
    prog_t P; memset(&P, 0, sizeof P); NVNprogram *np = (NVNprogram *)&P;
    ev_reset(); nvnProgramInitialize(np, NULL);
    CHECK(!ev[0] && P.magic == MAGIC('P', 'R', 'O', 'G') && P.serial == 0, "Initialize of a fresh object: events %s", ev);
    uint8_t *g[3]; NVNshaderData sd[3];
    for (int i = 0; i < 3; i++) { g[i] = make_ctl(0x850, 50 + i, 0x850); sd[i] = (NVNshaderData){0x9000 + i, g[i]}; }
    uint64_t gk = key_of(g[1]);
    ev_reset(); CHECK(nvnProgramSetShaders(np, 3, sd) == 1, "SetShaders failed");
    CHECK(!ev[0], "SetShaders of a program without shaders: events %s (want none)", ev);
    uint64_t s1 = P.serial; prepare(&P);
    for (int i = 0; i < 3; i++) { memset(g[i], 0xee, 0x850); free(g[i]); }
    CHECK(key_of(P.sd[1].control) == gk, "the key changed after the game freed its sections");
    for (int i = 0; i < 3; i++) { g[i] = make_ctl(0x7cc + i, 60 + i, 0x880); sd[i] = (NVNshaderData){0xa000 + i, g[i]}; }
    ev_reset(); CHECK(nvnProgramSetShaders(np, 3, sd) == 1, "SetShaders again failed");
    CHECK(!strcmp(ev, "DRFFFFR") && order_ok(ev), "SetShaders again: events %s (want DRFFFFR: drain, table, old copies; its own release after finds nothing)", ev);
    CHECK(P.serial != s1 && !tab_has(s1) && g_sw5_ctl_live == 1, "SetShaders again: serial %llu -> %llu, old in table %d, live %llu", (unsigned long long)s1, (unsigned long long)P.serial, tab_has(s1), (unsigned long long)g_sw5_ctl_live);
    uint64_t s2 = P.serial; prepare(&P);
    ev_reset(); nvnProgramInitialize(np, NULL);
    CHECK(!strcmp(ev, "DRFFFF") && order_ok(ev) && !tab_has(s2) && P.serial == 0 && g_sw5_ctl_live == 0, "Initialize of a live program: events %s (want DRFFFF), in table %d, live %llu", ev, tab_has(s2), (unsigned long long)g_sw5_ctl_live);
    ev_reset(); CHECK(nvnProgramSetShaders(np, 2, sd) == 1, "SetShaders after Initialize failed");
    uint64_t s3 = P.serial; prepare(&P);
    ev_reset(); nvnProgramFinalize(np);
    CHECK(!strcmp(ev, "DDRFFFR") && order_ok(ev + 1) && !tab_has(s3) && P.magic == 0 && g_sw5_ctl_live == 0, "Finalize: events %s (want DDRFFFR: Finalize's drain, release's drain, table, 2 copies + entry, its own release), in table %d", ev, tab_has(s3));
    ev_reset(); nvnProgramInitialize(np, NULL);
    CHECK(!ev[0], "Initialize after Finalize: events %s (want none)", ev);
    ev_reset(); CHECK(nvnProgramSetShaders(np, 0, sd) == 1, "SetShaders with no stages failed");
    prepare(&P); uint64_t s4 = P.serial;
    ev_reset(); nvnProgramFinalize(np);
    CHECK(!strcmp(ev, "DDRFR") && !tab_has(s4), "Finalize of a program without stages: events %s (want DDRFR)", ev);
    for (int i = 0; i < 3; i++) free(g[i]);
    ev_reset(); CHECK(nvnProgramSetShaders(np, 7, sd) == 0 && !ev[0], "7 stages: refused without events (%s)", ev);
    fprintf(stderr, "%s: %d failures\n", fails ? "FAIL" : "PASS", fails);
    return fails != 0;
}
