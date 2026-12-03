/* Host test: Mario Kart World 1.8.0's memory accounting through the real services.c (docs/DESIGN-MKW.md 4.4, 8.3), and
   the MKW-only SVC answers next to it (GetInfo 24 / 34, svc 0x07 / 0x52, the runtime_mkw_override hook). threads.c's
   side of GetInfo 24 (runtime_thread_limit_used, stubbed here) and svc 0x36 are tested in mkw_threads_test.c.

   The startup is replayed in nxnative's order (NXMKW game.tsv:28-30, README.md:10) with the game's own arithmetic:
     1. nninitStartup: nn::os::QueryMemoryInfo reads GetInfo 22 (used, sdk+0x16efac) and 21 (total, +0x16efd0), and the
        heap is align_down(total - used, 2 MiB) - 0x5dc00000 (main+0x84790, the reserve passed at main+0x84964), then
        SetHeapSize. A 0x3600000 StandardAllocator block comes from that heap (main+0x84974).
     2. nnMain takes a 0x1c2600000 (7.04 GiB) arena from the heap (main+0xca8678): inside the heap, no SVC.
     3. The title maps the alias region (MapPhysicalMemory) up to +1.75 GB. That is nxnative's high-water mark of the
        mapped addresses; the first 0x3fe00000 of the region is the SDK's address-region node area (sdk+0x16db88 /
        +0x16dc14), address space with only its node pages mapped.
   services.c's limit (alias_map: fresh + alias + heap + image <= APP_POOL) and GetInfo 22 count the same terms, so the
   alias region keeps exactly the game's reserve (plus what was mapped before nninitStartup and under 2 MiB of rounding)
   for any image size, the room Horizon leaves it (heap and MapPhysicalMemory share one physical memory limit). The test
   checks that the title's mapping fits, that the line is at the game's reserve, and that a request past it is refused
   with LimitReached (0x10801) without changing the accounting.

   Build and run on Linux (the runtime's memory code is POSIX; the guest address space is reserved, never touched):
     cc -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Wno-format -Wno-misleading-indentation \
        -D_GNU_SOURCE -pthread -I native-harmonyos/overlay/runtime -I "$TOTK_UPSTREAM/games/totk/runtime" \
        tests/host/mkw_mem_accounting_test.c -o mkw_mem_accounting_test && ./mkw_mem_accounting_test
   from the project root (the overlay first, then the Android port's runtime, as build_ohos.py stages them); the tools
   image (nativegames-tools:1, gcc 14) builds it as is. About 4 s; exit status 0: every check passed. */
#if defined(TOTK_GAME_OOT) || defined(TOTK_GAME_ZA)
#error "this test is for the Mario Kart World build of services.c"
#endif
#define TOTK_GAME_MKW 1
#define GAME_NS2 1
#include "../../native-harmonyos/overlay/runtime/services.c"
#include <setjmp.h>

/* ---- the game's figures (sources in the header) ---- */
#define MKW_POOL        0x240000000ULL   /* game.tsv app_pool */
#define MKW_RESERVE     0x5dc00000ULL    /* main+0x84964: kept out of the heap for virtual address memory */
#define MKW_MALLOC      0x3600000ULL     /* main+0x84974: StandardAllocator block from the heap */
#define MKW_ARENA       0x1c2600000ULL   /* main+0xca8678: nnMain's arena from the heap */
#define MKW_NODE_AREA   0x3fe00000ULL    /* sdk+0x16db88: AddressRegionManager node area at the alias region's start */
#define MKW_HIGH_WATER  0x70000000ULL    /* README.md:10: the title maps the alias region up to +1.75 GB */
#define NXN_HEAP        0x1de400000ULL   /* game.tsv:29: the heap 1.8.0 asks under nxnative (64 MB used reported) */
/* runtime_image_bytes for the four modules: each one's image with its bss, rounded up to the 16 KiB key page
   (patch_nso.py KEY_PAGE_OFF, loader.c runtime_image_bytes): main 0x37f0000, subsdk0 0xe0000, subsdk1 0x8f0000,
   sdk 0x1010000 (NSO headers of the 1.8.0 ExeFS; assets/expected-mkw-v917504.json image sizes). */
#define MKW_IMAGE       0x51d0000ULL
#define TWO_MIB         0x200000ULL

/* ---- stubs for what services.c calls outside this file ---- */
static uint64_t g_image = MKW_IMAGE;
static int g_threads;
static const char *g_mkw_name;
static char g_sentinel;
static jmp_buf g_fail_jump;
static int g_fail_armed;
static char g_fail_message[256];
_Noreturn void runtime_fail(const char *message) {
    snprintf(g_fail_message, sizeof g_fail_message, "%s", message);
    if (g_fail_armed) { g_fail_armed = 0; longjmp(g_fail_jump, 1); }
    fprintf(stderr, "mkw_mem_accounting_test: unexpected runtime_fail: %s\n", message);
    exit(2);
}
void *runtime_symbol(const char *name) { (void)name; runtime_fail("runtime_symbol called"); }
uint64_t runtime_image_bytes(void) { return g_image; }
uint64_t runtime_output_res_extra_bytes(void) { return 0; }   /* game_patches_mkw.c answers 0 */
int svc_thread(int num, uint64_t *regs) { return 0; }
int runtime_ipc_svc(unsigned num, uint64_t *regs) { return 0; }
void runtime_core_checkpoint(void) {}
uint64_t runtime_module_permission(uint64_t address, uint64_t size, unsigned permission) { return 0; }
uint64_t runtime_module_lock_permission(uint64_t address, uint64_t size, unsigned mask, unsigned attribute) { return 0; }
int runtime_module_query(uint64_t address, uint64_t *base, uint64_t *size, unsigned *state, unsigned *permission, unsigned *attribute) { return 0; }
void runtime_trace_guest(uint64_t fp, uint64_t lr) {}
void runtime_fs_init(void) {}
void runtime_startup_checkpoint(uintptr_t caller) {}
int runtime_front_focus(void) { return 1; }
static IpcTransferMemory g_tmem = {0x400000000ULL, 0x2000, 0};   /* ipc.c's svc 0x15 object: source address, size, permission */
void *runtime_handle_get(uint32_t h, int session) { return h == 0x1234 && !session ? &g_tmem : NULL; }
int runtime_thread_limit_used(void) { return g_threads; }
void *runtime_mkw_override(const char *name) { return g_mkw_name && !strcmp(name, g_mkw_name) ? &g_sentinel : NULL; }
#define NO_OVERRIDE(f) void *f(const char *name) { (void)name; return NULL; }
NO_OVERRIDE(runtime_ns2_override) NO_OVERRIDE(runtime_ns2_codec_override) NO_OVERRIDE(runtime_ns2_audio_override)
NO_OVERRIDE(runtime_ns2_sdk22_override) NO_OVERRIDE(runtime_ns2_opus_ms_override) NO_OVERRIDE(runtime_offline_override)
NO_OVERRIDE(runtime_input_override) NO_OVERRIDE(runtime_font_override) NO_OVERRIDE(runtime_codec_override)
NO_OVERRIDE(runtime_movie_override) NO_OVERRIDE(runtime_time_override) NO_OVERRIDE(runtime_applet_override)
NO_OVERRIDE(runtime_swkbd_override) NO_OVERRIDE(runtime_account_override) NO_OVERRIDE(runtime_fs_override)
NO_OVERRIDE(runtime_front_override) NO_OVERRIDE(runtime_gfx_override)

/* ---- helpers ---- */
static int g_failed, g_checks;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_failed++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static uint64_t g_r[32];
static uint64_t svc(unsigned num, uint64_t x0, uint64_t x1, uint64_t x2, uint64_t x3) {
    memset(g_r, 0, sizeof g_r); g_r[0] = x0; g_r[1] = x1; g_r[2] = x2; g_r[3] = x3;
    return runtime_svc(num, g_r, "sdk", 0);
}
static uint64_t get_info(unsigned id) { uint64_t rc = svc(0x29, 0, id, 0xffff8001, 0); CHECK(rc == 0, "GetInfo %u result %#llx", id, (unsigned long long)rc); return g_r[1]; }
static uint64_t map(uint64_t at, uint64_t size) { return svc(0x2c, at, size, 0, 0); }
static uint64_t unmap(uint64_t at, uint64_t size) { return svc(0x2d, at, size, 0, 0); }
static uint64_t set_heap(uint64_t size) { return svc(0x01, 0, size, 0, 0); }
static double mib(uint64_t v) { return v / 1048576.0; }
/* What the game computes in nninitStartup from GetInfo 21 / 22 (main+0x848d0..+0x848ec). */
static uint64_t game_heap(void) {
    uint64_t total = get_info(21), used = get_info(22);
    CHECK(get_info(6) == total && get_info(7) == used, "GetInfo 6/7 differ from 21/22");
    return ((total - used) & ~(TWO_MIB - 1)) - MKW_RESERVE;
}
/* Mapped by the test so far, for a full reset between runs. */
static uint64_t g_mapped_lo = UINT64_MAX, g_mapped_hi;
static uint64_t map_tracked(uint64_t at, uint64_t size) {
    uint64_t rc = map(at, size);
    if (!rc) { if (at < g_mapped_lo) g_mapped_lo = at; if (at + size > g_mapped_hi) g_mapped_hi = at + size; }
    return rc;
}
static void reset(void) {
    if (g_mapped_hi) CHECK(unmap(g_mapped_lo, g_mapped_hi - g_mapped_lo) == 0, "reset unmap");
    g_mapped_lo = UINT64_MAX; g_mapped_hi = 0;
    CHECK(set_heap(0) == 0, "reset heap");
    CHECK(alias_bytes == 0 && heap_size == 0, "reset left alias %#llx heap %#zx", (unsigned long long)alias_bytes, heap_size);
}
/* Room the limit leaves for new alias pages now (services.c alias_map). */
static uint64_t room(void) { return APP_POOL - runtime_image_bytes() - heap_size - alias_bytes; }

/* ---- 1. the layout against NXMKW game.tsv:28-35 ---- */
static void layout(void) {
    CHECK(APP_POOL == MKW_POOL && get_info(6) == MKW_POOL && get_info(21) == MKW_POOL, "pool %#llx", (unsigned long long)APP_POOL);
    CHECK(get_info(16) == 0x4000000, "system resource %#llx (main.npdm 64 MB)", (unsigned long long)get_info(16));
    CHECK(get_info(15) == 0x10000000, "stack region %#llx (game.tsv mem_stack)", (unsigned long long)get_info(15));
    CHECK(get_info(3) >= 0x100000000ULL && get_info(3) >= MKW_NODE_AREA + MKW_HIGH_WATER, "alias region %#llx (game.tsv mem_alias 4 GiB)", (unsigned long long)get_info(3));
    CHECK(get_info(5) == HEAP_CAP && HEAP_CAP >= NXN_HEAP, "heap region %#llx", (unsigned long long)get_info(5));
    CHECK(LOW_SIZE + ALIAS_SIZE >= 0x320000000ULL, "reserved %#llx below game.tsv mem_reserve", (unsigned long long)(LOW_SIZE + ALIAS_SIZE));
    printf("layout: pool %#llx, alias %#llx at %#llx, stack %#llx, heap region %#llx, system resource %#llx\n",
           (unsigned long long)APP_POOL, (unsigned long long)get_info(3), (unsigned long long)get_info(2), (unsigned long long)get_info(15),
           (unsigned long long)get_info(5), (unsigned long long)get_info(16));
}

/* ---- 2. nninitStartup, nnMain, the title, in that order ---- */
static void startup(void) {
    uint64_t alias = get_info(2);
    uint64_t heap = game_heap();
    printf("nninitStartup: used %#llx, heap %#llx (%.0f MiB; nxnative's %#llx, %+.0f MiB)\n", (unsigned long long)get_info(22),
           (unsigned long long)heap, mib(heap), (unsigned long long)NXN_HEAP, mib(heap) - mib(NXN_HEAP));
    CHECK(heap == 0x1dd200000ULL, "heap %#llx, expected 0x1dd200000 for a %#llx image", (unsigned long long)heap, (unsigned long long)MKW_IMAGE);
    CHECK(set_heap(heap) == 0 && heap_size == heap, "SetHeapSize %#llx", (unsigned long long)heap);
    CHECK(heap >= MKW_MALLOC + MKW_ARENA, "heap %#llx below the 54 MiB block + 7.04 GiB arena", (unsigned long long)heap);
    printf("nnMain: block + arena %#llx of the heap, %.0f MiB spare\n", (unsigned long long)(MKW_MALLOC + MKW_ARENA), mib(heap - MKW_MALLOC - MKW_ARENA));
    uint64_t r0 = room();
    CHECK(r0 >= MKW_RESERVE && r0 < MKW_RESERVE + TWO_MIB, "room %#llx after SetHeapSize, expected the reserve %#llx + < 2 MiB", (unsigned long long)r0, (unsigned long long)MKW_RESERVE);
    /* Title: node pages at the start of the node area (1 MiB of nodes, generous), then the allocations after it up to the
       high-water mark, 2 MiB at a time. */
    CHECK(map_tracked(alias, 0x100000) == 0, "node pages");
    uint64_t failed_at = 0;
    for (uint64_t at = MKW_NODE_AREA; at < MKW_HIGH_WATER && !failed_at; at += TWO_MIB) if (map_tracked(alias + at, TWO_MIB)) failed_at = at;
    CHECK(!failed_at, "the title's mapping refused at +%#llx", (unsigned long long)failed_at);
    uint64_t title = alias_bytes;
    printf("title: %.0f MiB mapped (alias high-water +%.2f GiB), %.0f MiB of room left\n", mib(title), MKW_HIGH_WATER / 1073741824.0, mib(room()));
    /* Horizon's MapPhysicalMemory maps only the unmapped pages of a range: mapping a mapped range again charges nothing. */
    CHECK(map(alias + MKW_NODE_AREA, 0x1000000) == 0 && alias_bytes == title, "remapping a mapped range charged %#llx", (unsigned long long)(alias_bytes - title));
    /* The line: the rest of the room maps; one page more is LimitReached and changes nothing. */
    uint64_t rest = room(), at = alias + MKW_HIGH_WATER;
    CHECK(map_tracked(at, rest) == 0 && room() == 0, "the last %#llx of the room", (unsigned long long)rest);
    CHECK(map(at + rest, 0x1000) == 0x10801 && room() == 0 && alias_bytes == title + rest, "a page past the pool was not refused with LimitReached");
    CHECK(map(at + rest, 0x10000000) == 0x10801, "256 MiB past the pool was not refused");
    CHECK(get_info(22) == APP_POOL, "used %#llx with a full pool", (unsigned long long)get_info(22));
    /* The SDK frees cached pages and retries after LimitReached: an unmap gives the room back. */
    CHECK(unmap(at, 0x4000000) == 0 && room() == 0x4000000, "64 MiB unmapped, room %#llx", (unsigned long long)room());
    CHECK(map(at + rest, 0x4000000) == 0 && room() == 0, "the retry after the unmap");
    g_mapped_hi = at + rest + 0x4000000;
    reset();
}

/* ---- 3. the dense case: the whole +1.75 GiB mapped. Refused where the game's own reserve ends, as on Horizon. ---- */
static void dense(void) {
    uint64_t alias = get_info(2), heap = game_heap();
    CHECK(set_heap(heap) == 0, "SetHeapSize");
    uint64_t limit = room(), mapped = 0, rc = 0;
    for (uint64_t at = 0; at < MKW_HIGH_WATER; at += TWO_MIB) { if ((rc = map_tracked(alias + at, TWO_MIB))) break; mapped += TWO_MIB; }
    printf("dense +1.75 GiB: refused (%#llx) after %.0f MiB, the reserve being %.0f MiB\n", (unsigned long long)rc, mib(mapped), mib(MKW_RESERVE));
    CHECK(rc == 0x10801 && mapped == (limit & ~(TWO_MIB - 1)), "dense mapping: result %#llx after %#llx, room was %#llx", (unsigned long long)rc, (unsigned long long)mapped, (unsigned long long)limit);
    reset();
}

/* ---- 4. the room is the game's reserve for any image size and any alias mapped before nninitStartup ---- */
static void sweep(void) {
    static const uint64_t images[] = {0x4000000, MKW_IMAGE, 0x51d4000, 0x6000000, 0x7ff0000, 0x10000000};
    static const uint64_t before[] = {0, 0x200000, 0x1234000};
    uint64_t alias = get_info(2);
    for (unsigned i = 0; i < sizeof images / sizeof images[0]; i++) for (unsigned j = 0; j < sizeof before / sizeof before[0]; j++) {
        g_image = images[i];
        if (before[j]) CHECK(map_tracked(alias, before[j]) == 0, "alias mapped before nninitStartup");
        uint64_t heap = game_heap();
        CHECK(set_heap(heap) == 0, "SetHeapSize %#llx (image %#llx)", (unsigned long long)heap, (unsigned long long)g_image);
        uint64_t r = room();
        CHECK(r >= MKW_RESERVE && r < MKW_RESERVE + TWO_MIB, "image %#llx, before %#llx: room %#llx", (unsigned long long)g_image, (unsigned long long)before[j], (unsigned long long)r);
        CHECK(map_tracked(alias + MKW_NODE_AREA, r) == 0 && map(alias + MKW_NODE_AREA + r, 0x1000) == 0x10801, "image %#llx: the line is not at the room", (unsigned long long)g_image);
        reset();
    }
    g_image = MKW_IMAGE;
    /* Control: a heap sized from a smaller used figure (nxnative's 64 MB) leaves less than the reserve beside the real
       image. That is why GetInfo 22 has to count what alias_map counts. */
    uint64_t short_room = APP_POOL - MKW_IMAGE - NXN_HEAP;
    printf("control: nxnative's heap beside this image would leave %.1f MiB, %.1f MiB short of the reserve\n", mib(short_room), mib(MKW_RESERVE) - mib(short_room));
    CHECK(short_room < MKW_RESERVE, "control");
}

/* ---- 5. the MKW-only answers next to the accounting ---- */
static void answers(void) {
    g_threads = 1; CHECK(get_info(24) == 95, "FreeThreadCount with the main thread alone");
    g_threads = 40; CHECK(get_info(24) == 56, "FreeThreadCount with 40 threads");
    g_threads = 120; CHECK(get_info(24) == 0, "FreeThreadCount past the limit");
    CHECK(get_info(34) == 0, "GetInfo 34");
    /* UnmapTransferMemory: Atmosphere's checks in their order; with nothing mapped as transfer memory the last one is
       the page state. The ASLR region's start lies below the stack, heap and alias regions. */
    uint64_t aslr = get_info(12), stack = get_info(14), heap_at = get_info(4), alias = get_info(2);
    CHECK(aslr < stack && stack < heap_at && heap_at < alias, "layout order");
    struct { uint64_t h, a, n, want; const char *what; } um[] = {
        {0x1234, aslr + 0x1000, 0x2000, 0xd401, "nothing is mapped as transfer memory"},
        {0x1234, aslr + 0x800, 0x2000, 0xcc01, "unaligned address"},
        {0x1234, aslr + 0x1000, 0, 0xca01, "size 0"},
        {0x1234, aslr + 0x1000, 0x800, 0xca01, "unaligned size"},
        {0x1234, 0xfffffffffffff000ULL, 0x2000, 0xd401, "wrapping range"},
        {0x4321, aslr + 0x1000, 0x2000, 0xe401, "not a transfer memory handle"},
        {0x1234, heap_at + 0x1000, 0x2000, 0xdc01, "inside the heap region"},   /* InvalidMemoryRegion (110) */
        {0x1234, alias + 0x1000, 0x2000, 0xdc01, "inside the alias region"},
        {0x1234, aslr - 0x2000, 0x2000, 0xdc01, "below the ASLR region"},
        {0x1234, aslr + 0x1000, 0x1000, 0xca01, "not the object's size"}};
    for (unsigned i = 0; i < sizeof um / sizeof um[0]; i++) {
        uint64_t rc = svc(0x52, um[i].h, um[i].a, um[i].n, 0);
        CHECK(rc == um[i].want && g_r[0] == um[i].want, "UnmapTransferMemory, %s: %#llx", um[i].what, (unsigned long long)rc);
    }
    /* runtime_mkw_override is asked before this file's own table and the GAME_NS2 chain. */
    CHECK(runtime_override("_ZN2nn2oe10InitializeEv") == (void *)host_oe_init, "base table answer without an MKW one");
    g_mkw_name = "_ZN2nn2oe10InitializeEv";
    CHECK(runtime_override("_ZN2nn2oe10InitializeEv") == &g_sentinel, "the MKW answer does not come first");
    g_mkw_name = "_ZN2nn3mkw4TestEv";
    CHECK(runtime_override("_ZN2nn3mkw4TestEv") == &g_sentinel && runtime_override("_ZN2nn3mkw5OtherEv") == NULL, "a name only MKW answers");
    g_mkw_name = NULL;
    /* ExitProcess ends through runtime_fail; an id nobody answers still fails. */
    g_fail_armed = 1;
    if (!setjmp(g_fail_jump)) { svc(0x07, 0, 0, 0, 0); CHECK(0, "ExitProcess returned"); }
    CHECK(!strcmp(g_fail_message, "guest exited: ExitProcess (svc 0x7)"), "ExitProcess: %s", g_fail_message);
    g_fail_armed = 1;
    if (!setjmp(g_fail_jump)) { svc(0x29, 0, 35, 0, 0); CHECK(0, "GetInfo 35 answered"); }
    CHECK(!strcmp(g_fail_message, "GetInfo id not implemented"), "GetInfo 35: %s", g_fail_message);
    g_fail_armed = 0;
}

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    layout();
    startup();
    dense();
    sweep();
    answers();
    printf("%s: %d checks, %d failed\n", g_failed ? "FAIL" : "PASS", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
