/* ---- the tests (t_line4_main.inc, appended after the lifted code) ---- */
int vk_in_pass(void) { return g_in_pass; }
static int dcmp(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }
static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __func__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static int has(const char *s) { return strstr(g_log, s) != NULL; }
static int count(const char *s) { int n = 0; for (const char *p = g_log; (p = strstr(p, s)); p += strlen(s)) n++; return n; }
static int in_child(const char *name, void (*fn)(void)) {
    fflush(stdout); pid_t p = fork();
    if (!p) { fails = 0; checks = 0; log_clear(); fn(); printf("%s %s (%d checks)\n", fails ? "FAIL" : "PASS", name, checks); if (fails || g_verbose) printf("--- log of %s ---\n%s---\n", name, g_log); fflush(stdout); _exit(fails ? 1 : 0); }
    int st = 0; waitpid(p, &st, 0); return WIFEXITED(st) ? WEXITSTATUS(st) : 99;
}

/* ===== L0: loader.c runtime_frame_end_sync2 (MKW) on the rewritten main ===== */
static uint8_t *g_main; static size_t g_main_n;
static uint8_t g_gobj[0x200] __attribute__((aligned(16)));
static const uintptr_t B_SYNC = 0x33a916020;
static void l0_setup(int relocated, int make_g) {
    modules_ld[0].base = g_main;
    uintptr_t got = relocated ? (uintptr_t)g_main + 0x37be900 : 0x37be900; memcpy(g_main + 0x36d3a48, &got, 8);
    uintptr_t g = make_g ? (uintptr_t)g_gobj : 0; memcpy(g_main + 0x37be900, &g, 8);
    memcpy(g_gobj + 0xa8, &B_SYNC, 8);
}
static void t_l0_map(void) {
    l0_setup(1, 0);
    CHECK(!mkw_sync2(B_SYNC), "G not made yet: 0");
    CHECK(has("group 2 = *(*(main+0x37be900)+0xa8); words checked") && count("words checked") == 1, "one 'words checked' line");
    uintptr_t g = (uintptr_t)g_gobj; memcpy(g_main + 0x37be900, &g, 8);
    CHECK(mkw_sync2(B_SYNC) == 1, "B is group 2");
    CHECK(!mkw_sync2(B_SYNC + 0x40), "another sync is not");
    CHECK(!mkw_sync2(0), "null is not");
    uintptr_t a_sync = 0x33a917000; CHECK(!mkw_sync2(a_sync), "the acquire sync A is not mapped");
    uintptr_t b2 = 0x40000; memcpy(g_gobj + 0xa8, &b2, 8); CHECK(mkw_sync2(b2) == 1 && !mkw_sync2(B_SYNC), "G+0xa8 is read at every call");
    CHECK(count("【红】") == 0 && count("words checked") == 1, "checked once, no red line");
}
static void t_l0_nobase(void) {
    modules_ld[0].base = NULL;
    CHECK(!mkw_sync2(B_SYNC), "no module yet: 0");
    CHECK(g_logn == 0, "nothing checked or logged before the module exists");
    l0_setup(1, 1);
    CHECK(mkw_sync2(B_SYNC) == 1, "checked on the first call with a module");
}
static void t_l0_badgot(void) {
    l0_setup(0, 1);   /* the GOT word not relocated: not &G */
    CHECK(!mkw_sync2(B_SYNC), "GOT mismatch: 0");
    char want[200]; snprintf(want, sizeof want, "【红】frame-end sync (P6 L0): main+0x36d3a48 holds 0x37be900, not &G (main+0x37be900 = %#llx)", (unsigned long long)(uintptr_t)(g_main + 0x37be900));
    CHECK(has(want), "red line names the GOT word: %s", want);
    uintptr_t got = (uintptr_t)g_main + 0x37be900; memcpy(g_main + 0x36d3a48, &got, 8);
    CHECK(!mkw_sync2(B_SYNC) && count("【红】") == 1, "0 for good, the red line once");
}
static void t_l0_badword(void) {
    l0_setup(1, 1);
    uint32_t nop = 0xd503201f; memcpy(g_main + 0x69d044, &nop, 4);   /* the frame-end wait's blr x8 is gone */
    CHECK(!mkw_sync2(B_SYNC), "word mismatch: 0");
    CHECK(has("【红】frame-end sync (P6 L0): main+0x69d044 is not 0xd63f0100"), "red line names the word");
}
static void t_l0_words_in_file(void) {   /* the table against the rewritten main as it is on disk */
    static const struct { uint32_t off, word; } w[] = {{0x69cfc4, 0xf94526b5}, {0x69d038, 0xf94056c0}, {0x69d044, 0xd63f0100}, {0x25b758, 0xf94056a1}, {0x25b76c, 0xd63f0100}};
    for (unsigned i = 0; i < 5; i++) { uint32_t v; memcpy(&v, g_main + w[i].off, 4); CHECK(v == w[i].word, "main+%#x = %#x", w[i].off, v); }
    uint64_t got; memcpy(&got, g_main + 0x36d3a48, 8); CHECK(got == 0x37be900, "GOT word before relocation %#llx", (unsigned long long)got);
}

/* ===== L1: TOTK_FRAME_LAG on HarmonyOS ===== */
static void env(const char *k, const char *v) { if (v) setenv(k, v, 1); else unsetenv(k); }
static void t_l1_unset(void) {
    env("TOTK_FRAME_LAG", NULL); env("TOTK_OHOS_FRAME_LAG_UNSAFE", NULL); env("TOTK_OHOS_SYNC_LAG", NULL);
    CHECK(!vk_ohos_frame_lag_refused() && !vk_lag_capture_init() && !frame_lag_on(), "all off");
    CHECK(g_logn == 0, "nothing logged (today's behaviour)");
}
static void t_l1_refused(void) {
    env("TOTK_FRAME_LAG", "1"); env("TOTK_OHOS_FRAME_LAG_UNSAFE", NULL);
    CHECK(vk_lag_capture_init() == 0, "lag captures refused");
    CHECK(vk_ohos_frame_lag_refused() == 1, "refused");
    CHECK(count("【红】TOTK_FRAME_LAG=1 refused on HarmonyOS (P6 L1)") == 1, "one red line");
    CHECK(frame_lag_on() == 1, "the frame-end wait still lags (mode 2)");
    CHECK(has("【红】[nvn] 上一行作废：鸿蒙上拒绝 TOTK_FRAME_LAG=1 的回放保护"), "hle_nvn.c: taken as TOTK_OHOS_SYNC_LAG=1");
    CHECK(vk_lag_capture_init() == 0 && atomic_load(&vk_lag_capture_state) == 0, "state 0");
}
static void t_l1_unsafe(void) {
    env("TOTK_FRAME_LAG", "1"); env("TOTK_OHOS_FRAME_LAG_UNSAFE", "1");
    CHECK(vk_ohos_frame_lag_refused() == 0, "let through");
    CHECK(vk_lag_capture_init() == 1, "upstream protection on");
    CHECK(has("【红】TOTK_FRAME_LAG=1 with TOTK_OHOS_FRAME_LAG_UNSAFE=1 (P6 L1)"), "red warning");
    CHECK(frame_lag_on() == 1 && !has("上一行作废"), "mode 1 as upstream");
}
static void t_l1_unsafe0(void) {
    env("TOTK_FRAME_LAG", "1"); env("TOTK_OHOS_FRAME_LAG_UNSAFE", "0");
    CHECK(vk_ohos_frame_lag_refused() == 1 && vk_lag_capture_init() == 0, "only =1 lets it through");
}
static void t_l1_capture_env(void) {
    env("TOTK_FRAME_LAG", "1"); env("TOTK_OHOS_FRAME_LAG_UNSAFE", "1"); env("TOTK_VK_LAG_CAPTURE", "0");
    CHECK(vk_lag_capture_init() == 0, "TOTK_VK_LAG_CAPTURE=0 still turns it off (upstream)");
}
static void t_l1_synclag(void) {
    env("TOTK_FRAME_LAG", NULL); env("TOTK_OHOS_SYNC_LAG", "1");
    CHECK(frame_lag_on() == 1 && has("TOTK_OHOS_SYNC_LAG=1，只改等待目标") && !has("【红】"), "SYNC_LAG unchanged");
    CHECK(!vk_ohos_frame_lag_refused() && !vk_lag_capture_init(), "nothing refused, no captures");
}
/* integration review: refused TOTK_FRAME_LAG=1 no longer forces synchronous replay (its captures are off), and under
   TOTK_ASYNC_REPLAY=1 the frame-end wait is a token wait that skips frame_lag_target: mode 2 is dropped, as Tears of the
   Kingdom drops TOTK_OHOS_SYNC_LAG=1 there */
static void t_l1_refused_async(void) {
    env("TOTK_FRAME_LAG", "1"); env("TOTK_OHOS_FRAME_LAG_UNSAFE", NULL); g_async_v = 1;
    CHECK(vk_ohos_frame_lag_refused() == 1 && vk_lag_capture_init() == 0, "refused, no captures (async replay is not forced off)");
    CHECK(frame_lag_on() == 0, "no lag under async replay");
    CHECK(has("【红】[nvn] 上一行作废：鸿蒙上拒绝 TOTK_FRAME_LAG=1") && count("【红】[nvn] 上一行作废：TOTK_ASYNC_REPLAY=1 下帧末等待是令牌等待") == 1, "both red lines, once");
    CHECK(frame_lag_on() == 0 && count("令牌等待") == 1, "read once");
}
static void t_l1_synclag_async(void) {
    env("TOTK_FRAME_LAG", NULL); env("TOTK_OHOS_SYNC_LAG", "1"); g_async_v = 1;
    CHECK(frame_lag_on() == 0 && has("TOTK_OHOS_SYNC_LAG=1，只改等待目标") && has("TOTK_ASYNC_REPLAY=1 下帧末等待是令牌等待"), "SYNC_LAG=1 dropped under async replay");
}

/* ===== TOTK_OHOS_MKW_FE ===== */
#define MS 1000000ull
static sem_t g_go, g_done; static uint64_t g_ft; static int g_fe_stop, g_fe_second_present;
static void *present_thread(void *u) {
    (void)u;
    for (;;) {
        sem_wait(&g_go); if (g_fe_stop) break;
        uint64_t T = g_ft;
        mkw_fe_submit(T + 10 * MS, T + 20 * MS); mkw_fe_submit(T + 21 * MS, T + 45 * MS);   /* two submits: Sb = T+10, Se = T+45 */
        atomic_store(&g_now, T + 48 * MS); mkw_fe_fence();                                  /* Tf */
        mkw_fe_note(0, T + 49 * MS, T + 50 * MS);                                            /* present 1 ms */
        if (g_fe_second_present) mkw_fe_note(0, T + 50 * MS, T + 60 * MS);                    /* a second present: ignored */
        mkw_fe_note(1, T + 50 * MS + MS / 2, T + 52 * MS);                                    /* acquire 1.5 ms */
        sem_post(&g_done);
    }
    return NULL;
}
static void t_fe(void) {
    env("TOTK_OHOS_MKW_FE", "1");
    CHECK(mkw_fe_on() == 1 && has("TOTK_OHOS_MKW_FE=1"), "on");
    sem_init(&g_go, 0, 0); sem_init(&g_done, 0, 0); pthread_t th; pthread_create(&th, NULL, present_thread, NULL);
    for (uint64_t n = 1; n <= 650; n++) {
        uint64_t T = n * 50 * MS; g_frame = n; g_ft = T; g_fe_second_present = n % 7 == 0;
        sem_post(&g_go); sem_wait(&g_done);
        if (n == 100) mkw_fe_note(0, T + 49 * MS, T + 52 * MS);   /* the main thread is not the fencing thread: ignored */
        mkw_fe_wait(T + 53 * MS, T + 54 * MS);                    /* Tw, Tr */
        if (n == 150) mkw_fe_wait(T + 54 * MS, T + 54 * MS + 10000);   /* a second wait, no new fence: skipped */
    }
    g_fe_stop = 1; sem_post(&g_go); pthread_join(th, NULL);
    /* frame N: main = (T+10) - (T-50+54+0.01 at frame 151) ... the second wait at 150 moves Tr by 1 ms + 10 us */
    CHECK(count("[mkw-fe] 至帧 ") == 2, "two windows reported (300, 600): %d", count("[mkw-fe] 至帧 "));
    CHECK(has("[mkw-fe] 至帧 300（299 帧，跳过 1；"), "window 1: frames 2-300, one skipped");
    CHECK(has("[mkw-fe] 至帧 600（300 帧，跳过 0；"), "window 2: 300 frames");
    const char *w2 = strstr(g_log, "[mkw-fe] 至帧 600");
    CHECK(w2 && strstr(w2, "主线程 6.00 / 6.00 / 6.00；回放 38.00 / 38.00 / 38.00（其中提交 35.00 / 35.00 / 35.00，出图线程每帧提交 2.00 次）；"), "main, replay, submit");
    CHECK(w2 && strstr(w2, "交接 5.00 / 5.00 / 5.00（其中出图 1.00 / 1.00 / 1.00，取图 1.50 / 1.50 / 1.50）；等 B 1.00 / 1.00 / 1.00；帧间隔 50.00 / 50.00 / 50.00；四段均值之和 50.00"), "hand-over, wait B, frame");
    const char *w1 = strstr(g_log, "[mkw-fe] 至帧 300");
    CHECK(w1 && strstr(w1, "主线程 6.00 / 6.00 / 6.00；") && strstr(w1, "帧间隔 50.00 / 50.00 / 50.00"), "window 1 values (the skip at 150 lies in window 1, frame 151 measures from the second wait)");
}

/* ===== D1 TOTK_EV_POLL ===== */
static uint8_t g_stream[4096] __attribute__((aligned(8))); static size_t g_sn;
static const uint8_t *emit(uint8_t *buf, size_t *n, uint32_t op, const void *arg, uint32_t argsz) {
    uint32_t size = (uint32_t)((8 + argsz + 7) & ~7u); op_hdr h = {op, size}; uint8_t *p = buf + *n;
    memset(p, 0, size); memcpy(p, &h, 8); if (argsz) memcpy(p + 8, arg, argsz); *n += size; return p;
}
static void t_d1(void) {
    env("TOTK_EV_POLL", "1");
    static uint32_t ev[100];
    CHECK(evp_on() == 1 && has("TOTK_EV_POLL=1"), "on");
    for (int i = 0; i < 600; i++) CHECK(evp_get(&ev[0]) == 0, "value");
    ev[1] = 3; for (int i = 0; i < 300; i++) evp_get(&ev[1]);
    for (int i = 0; i < 30; i++) evp_get(&ev[2]);
    for (int i = 3; i < 100; i++) evp_get(&ev[i]);
    CHECK(g_chains == 16, "first-call chains capped at 16: %d", g_chains);
    ev[1] = 7; g_frame = 120; evp_cpu(&ev[1]);
    g_frame = 130; evp_gpu(&ev[0], NVN_EVENT_SIGNAL_MODE_WRITE, 5);
    g_frame = 140; evp_gpu(&ev[2], NVN_EVENT_SIGNAL_MODE_ADD, 1); evp_cpu(&ev[2]);
    log_clear(); evp_report(300, 300.0);
    char want[256];
    snprintf(want, sizeof want, "第 1：ev=%#llx 每帧轮询 2 次，游戏最近读到 0；最近写者 GPU；CPU 写 0 @帧 0，GPU 信号 5 @帧 130", (unsigned long long)(uintptr_t)&ev[0]); CHECK(has(want), "top 1: %s", want);
    snprintf(want, sizeof want, "第 2：ev=%#llx 每帧轮询 1 次，游戏最近读到 3；最近写者 CPU；CPU 写 7 @帧 120", (unsigned long long)(uintptr_t)&ev[1]); CHECK(has(want), "top 2: %s", want);
    snprintf(want, sizeof want, "第 3：ev=%#llx 每帧轮询 0 次，游戏最近读到 0；最近写者 CPU；CPU 写 0 @帧 140，GPU 信号 +1 @帧 140", (unsigned long long)(uintptr_t)&ev[2]); CHECK(has(want), "top 3: %s", want);
    CHECK(has("（64 个事件字被轮询，表外 36 次）"), "64 words in the table, 36 polls outside");
    /* window 2: ev[1] is hot; a submission of queue 0x1111 signals it with 9, one of 0x2222 does not */
    g_sn = 0; struct { volatile uint32_t *v; uint32_t m, val; } sg = {&ev[1], NVN_EVENT_SIGNAL_MODE_WRITE, 9};
    emit(g_stream, &g_sn, OP_SIGNAL_EVENT, &sg, 16); emit(g_stream, &g_sn, OP_END, NULL, 0);
    uint64_t h = (uintptr_t)g_stream, h2 = (uintptr_t)(g_stream + g_sn); emit(g_stream, &g_sn, OP_END, NULL, 0);
    evp_scan_submit((const void *)0x1111, 1, &h); evp_scan_submit((const void *)0x2222, 1, &h2);
    for (int i = 0; i < 90; i++) evp_get(&ev[1]);
    g_lqt_flag = g_lqt_on = 1; ev[1] = 8; evp_get(&ev[1]);
    CHECK(has("evpoll ev=") && has("7->8"), "LQT line on a hot word's change");
    log_clear(); evp_report(600, 300.0);
    snprintf(want, sizeof want, "第 1：ev=%#llx 每帧轮询 0 次，游戏最近读到 8", (unsigned long long)(uintptr_t)&ev[1]); CHECK(has(want), "window 2 top: %s", want);
    CHECK(has("写它的提交： q0(0x1111)->9（"), "the queue that signals it");
    CHECK(!has("q1(0x2222)"), "the other queue is not listed");
}

/* ===== D2 ===== */
static void t_d2(void) {
    static uint32_t a = 0, b = 1;
    g_lq_on_v = 1; mkw_d2_note(&a, NVN_EVENT_WAIT_MODE_EQUAL, 1); mkw_d2_report(300, 300.0);
    CHECK(g_logn == 0 && atomic_load(&g_d2_n) == 0, "logical queues on: nothing counted or printed");
    g_lq_on_v = 0; g_async_v = 1;
    for (int i = 0; i < 600; i++) mkw_d2_note(&a, NVN_EVENT_WAIT_MODE_EQUAL, 1);
    for (int i = 0; i < 300; i++) mkw_d2_note(&b, NVN_EVENT_WAIT_MODE_GEQUAL_WRAP, 1);
    mkw_d2_report(300, 300.0);
    CHECK(has("【红】[nvn] GPU 事件等待被直接放过 至帧 300：每帧 3.00 次，其中当时内存不满足 2.00 次（TOTK_ASYNC_REPLAY=1"), "red, async");
    char want[128]; snprintf(want, sizeof want, " ev=%#llx 2.00/帧（不满足 2.00） ev=%#llx 1.00/帧（不满足 0.00）", (unsigned long long)(uintptr_t)&a, (unsigned long long)(uintptr_t)&b);
    CHECK(has(want), "top words: %s", want);
    log_clear(); g_async_v = 0; mkw_d2_report(600, 300.0);
    CHECK(has("[nvn] GPU 事件等待被直接放过 至帧 600：每帧 0.00 次") && !has("【红】") && has("TOTK_LQ=0"), "TOTK_LQ=0, empty window, not red");
}

/* ===== D3 ===== */
static uint8_t g_a[1024] __attribute__((aligned(8))), g_b[1024] __attribute__((aligned(8))), g_c[256] __attribute__((aligned(8)));
static void t_d3_off(void) {   /* TOTK_LQ_TRACE alone: no park-state line, and none of the trace budget is used */
    env("TOTK_LQ_TRACE_STATE", NULL); g_lqt_flag = g_lqt_on = 1; g_lqt_on_calls = 0;
    static uint8_t s[64] __attribute__((aligned(8))); size_t n = 0; static uint32_t ev; struct { volatile uint32_t *v; uint32_t m, val; } w = {&ev, 0, 1};
    const uint8_t *wt = emit(s, &n, OP_WAIT_EVENT, &w, 16); emit(s, &n, OP_END, NULL, 0);
    lq_item it = {0}; it.cont[0] = s; it.ncont = 1;
    mkw_d3_park(&it, wt);
    CHECK(g_logn == 0 && g_lqt_on_calls == 0, "off: nothing logged, no trace line taken (%d)", g_lqt_on_calls);
    env("TOTK_LQ_TRACE_STATE", "0"); mkw_d3_park(&it, wt); CHECK(g_logn == 0, "read once; =0 is off too");
}
static void t_d3(void) {
    env("TOTK_LQ_TRACE_STATE", "1");
    g_lqt_flag = g_lqt_on = 1; g_in_pass = 1;
    static tex_t rt1, rt2; static prog_t pg1, pg2, pg3;
    rt1.magic = rt2.magic = MAGIC('T', 'E', 'X', 0); rt1.mem = (uint8_t *)0xabc000; rt1.d.width = 64; rt1.d.height = 32; rt1.d.format = 37;
    pg1.magic = pg2.magic = pg3.magic = MAGIC('P', 'R', 'O', 'G'); pg1.serial = 11; pg2.serial = 22; pg3.serial = 33;
    p_set_rt s1 = {0}, s2 = {0}; s1.n = 1; s1.color[0] = &rt1; s2.n = 1; s2.color[0] = &rt2;
    p_bind_program b1 = {&pg1, 3}, b2 = {&pg2, 0x20}, b3 = {&pg3, 3};
    static uint32_t ev; struct { volatile uint32_t *v; uint32_t m, val; } w = {&ev, 0, 1}; uint8_t d[16] = {0};
    size_t na = 0, nb = 0, nc = 0;
    /* B: compute bind (ignored), dispatch, WAIT, set rt2, bind pg3, draw, end */
    emit(g_b, &nb, OP_BIND_PROGRAM, &b2, sizeof b2); emit(g_b, &nb, OP_DISPATCH, d, 16);
    const uint8_t *wait1 = emit(g_b, &nb, OP_WAIT_EVENT, &w, 16);
    emit(g_b, &nb, OP_SET_RT, &s2, sizeof s2); emit(g_b, &nb, OP_BIND_PROGRAM, &b3, sizeof b3); emit(g_b, &nb, OP_DRAW, d, 16); emit(g_b, &nb, OP_END, NULL, 0);
    /* C: WAIT, end (the caller draws next) */
    const uint8_t *wait2 = emit(g_c, &nc, OP_WAIT_EVENT, &w, 16); emit(g_c, &nc, OP_END, NULL, 0);
    /* A: set rt1, bind pg1, call B, call C, draw, end */
    const uint8_t *tb = g_b, *tc = g_c;
    emit(g_a, &na, OP_SET_RT, &s1, sizeof s1); emit(g_a, &na, OP_BIND_PROGRAM, &b1, sizeof b1);
    emit(g_a, &na, OP_CALL, &tb, 8); const uint8_t *call_c = emit(g_a, &na, OP_CALL, &tc, 8), *after_c = call_c + 16; emit(g_a, &na, OP_DRAW, d, 16); emit(g_a, &na, OP_END, NULL, 0);
    /* a fresh item stops at wait 1 inside B: A's rt1 / pg1 are current (pg2 is compute only); after it B sets rt2, binds pg3, draws */
    lq_item it = {0}; it.cont[0] = g_a; it.ncont = 1;
    mkw_d3_park(&it, wait1);
    char want[256];
    snprintf(want, sizeof want, "park-state it=%p pass=1 rt0=%p mem=0xabc000 64x32 f37 prog=11 st=0x3; after: draw +3 ops set_rt=1 bind_prog=1", (void *)&it, (void *)&rt1);
    CHECK(has(want), "wait 1: %s", want);
    /* the same item stopping at wait 2 inside C instead: B ran fully (rt2, pg3), after it C ends and the caller A draws next */
    log_clear(); g_in_pass = 0;
    mkw_d3_park(&it, wait2);
    snprintf(want, sizeof want, "pass=0 rt0=%p mem=(nil) 0x0 f0 prog=33 st=0x3; after: draw +2 ops set_rt=0 bind_prog=0", (void *)&rt2);
    CHECK(has(want), "wait 2: %s", want);
    /* resumed after wait 1: cont = [wait 1 in B, A's CALL C]; the walk runs B's tail (rt2, pg3) and stops at wait 2 in C */
    log_clear();
    lq_item r = {0}; r.cont[0] = wait1; r.cont[1] = call_c; r.ncont = 2;
    mkw_d3_park(&r, wait2);
    snprintf(want, sizeof want, "pass=0 rt0=%p mem=(nil) 0x0 f0 prog=33 st=0x3; after: draw +2 ops set_rt=0 bind_prog=0", (void *)&rt2);
    CHECK(has(want) && !has("not found"), "resumed walk over two continuations: %s", want);
    /* resumed at wait 2 with nothing set in this walk, stopping at a wait it never reaches */
    log_clear(); size_t nd = 0; static uint8_t g_d[256] __attribute__((aligned(8)));
    const uint8_t *wait3 = emit(g_d, &nd, OP_WAIT_EVENT, &w, 16); emit(g_d, &nd, OP_END, NULL, 0);
    lq_item q = {0}; q.cont[0] = wait2; q.cont[1] = after_c; q.ncont = 2;
    mkw_d3_park(&q, wait3);
    CHECK(has("rt0=-(nil) mem=(nil) 0x0 f-1 prog=-0 st=0; after: no draw +0 ops set_rt=0 bind_prog=0 (wait not found in this walk)"), "a wait outside the walk");
    g_lqt_on = 0; log_clear(); mkw_d3_park(&it, wait1); CHECK(g_logn == 0, "nothing when the trace budget is used up");
}

int main(int argc, char **argv) {
    g_verbose = getenv("T_VERBOSE") != NULL;
    if (argc < 2) { fprintf(stderr, "usage: t_line4 <main.patched.bin>\n"); return 2; }
    FILE *f = fopen(argv[1], "rb"); if (!f) { perror(argv[1]); return 2; }
    fseek(f, 0, SEEK_END); g_main_n = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
    g_main = aligned_alloc(4096, (g_main_n + 4095) & ~(size_t)4095); if (!g_main || fread(g_main, 1, g_main_n, f) != g_main_n) { fprintf(stderr, "read failed\n"); return 2; }
    fclose(f);
    struct { const char *name; void (*fn)(void); } t[] = {
        {"L0 words in the rewritten main", t_l0_words_in_file}, {"L0 group 2 = *(*(main+0x37be900)+0xa8)", t_l0_map}, {"L0 before the module", t_l0_nobase},
        {"L0 GOT mismatch", t_l0_badgot}, {"L0 word mismatch", t_l0_badword},
        {"L1 TOTK_FRAME_LAG unset", t_l1_unset}, {"L1 TOTK_FRAME_LAG=1 refused", t_l1_refused}, {"L1 TOTK_OHOS_FRAME_LAG_UNSAFE=1", t_l1_unsafe},
        {"L1 TOTK_OHOS_FRAME_LAG_UNSAFE=0", t_l1_unsafe0}, {"L1 TOTK_VK_LAG_CAPTURE=0", t_l1_capture_env}, {"L1 TOTK_OHOS_SYNC_LAG=1 alone", t_l1_synclag},
        {"L1 refused + TOTK_ASYNC_REPLAY=1", t_l1_refused_async}, {"L1 TOTK_OHOS_SYNC_LAG=1 + TOTK_ASYNC_REPLAY=1", t_l1_synclag_async},
        {"TOTK_OHOS_MKW_FE segments", t_fe}, {"D1 TOTK_EV_POLL", t_d1}, {"D2 ignored waits", t_d2}, {"D3 off without TOTK_LQ_TRACE_STATE=1", t_d3_off},
        {"D3 park state", t_d3}};
    int bad = 0, n = (int)(sizeof t / sizeof *t);
    for (int i = 0; i < n; i++) bad += in_child(t[i].name, t[i].fn) != 0;
    printf("%s: %d of %d test groups passed\n", bad ? "FAIL" : "PASS", n - bad, n);
    return bad ? 1 : 0;
}
