/* Host test: Samurai Warriors 5 1.03's heap accounting through the real services.c (docs/DESIGN-SW5.md 8.1 "O2 的判据",
   10 P1 item 11; P1a O13, docs/review/p1a-services-heap.md 2.2), after tests/host/mkw_mem_accounting_test.c (Mario Kart
   World's, the same services.c functions with MKW's macros).

   The startup is replayed in the game's order with its own arithmetic (main+0xcbfbe0 nninitStartup, no conditional
   branch, none of the three results checked):
     0. before it: nothing in the heap or the alias region. The sdk asks GetInfo 16 at sdk+0x343f28 (VammManager::
        InitializeIfEnabled); 0 skips virtual address memory at +0x343f34, so nothing is mapped there before nninitStartup.
     1. nn::os::QueryMemoryInfo (sdk+0x33bdd0 -> +0x3453e0) reads GetInfo 22 (used) and 21 (total); the heap is
        (total - used) & ~(2 MiB - 1), no reserve (MKW subtracts 0x5dc00000, SW5 does not).
     2. SetMemoryHeapSize(heap): svc 0x01.
     3. AllocateMemoryBlock(&block, heap): the SDK's own memory heap manager over the range svc 0x01 returned. What the host
        owns of it is checked: the range is the heap region GetInfo 4 names, it is mapped read-write (its first and last
        pages are written and read back), and QueryMemory (svc 0x06) describes it as one heap block (state 5, RW), so the
        SDK finds the whole heap free. StandardAllocator::Initialize(block, heap) follows (main+0xada890).
     4. nnMain takes its root block, malloc(0xC1800000) (main+0x142ffe8), out of that allocator; 122 MiB stay for every
        other malloc, the 8 MiB graphics pool among them (main+0xcc0018).
   Checked (the host's side of the O2 criteria): SetHeapSize is not refused and returns the heap region's start, heap =
   0xc9200000 (3,218 MiB), 2 MiB aligned, <= HEAP_CAP, heap + image <= pool; what AllocateMemoryBlock finds of the host
   (step 3: the range mapped read-write, one heap block in QueryMemory); that the accounting leaves the alias region
   exactly the rest of the pool (a page more is LimitReached); Horizon's refusals around it, in its order (0xca01
   unaligned, 0xd001 past HEAP_CAP, 0x10801 past the pool), each without changing the heap; and the same formula for
   other image sizes. Not checked here: the SDK's own AllocateMemoryBlock and StandardAllocator::Initialize, which are the
   game's code and do not run on the host; they wait for P5's log (`[totk-mem] SetHeapSize 0xc9200000` with TOTK_MEM_LOG
   set, services.c:619,729; and the 8 MiB
   graphics pool without gfx_bridge.c's "invalid graphics work memory"; docs/DESIGN-SW5.md 10 P1 "离线验证" O2).

   Groups (a failed check prints "FAIL [group]"): layout, heap, alias, refuse, sweep.
   The image: the four modules' key_off (loader.c runtime_image_bytes, rounded to the 16 KiB key page): main 0x255c000,
   subsdk0 0x90c000, subsdk1 0x6b4000, sdk 0xd2c000 (prepared/sw5/game-data/runtime-layout.json KEY_PAGE_OFF; P1a O13).
   run_sw5_host.py checks these four against that file when it is there.
   Built and run by run_sw5_host.py (the staged runtime, the SW5 build's macros, plain and with UBSan: the guest's fixed
   regions lie in AddressSanitizer's shadow gap on x86_64, so there is no ASan build; the guest address space is reserved,
   only the heap's first and last pages are touched). Exit status 0: every check passed. */
#if !defined(TOTK_GAME_SW5) || !defined(GAME_SDK_OLD)
#error "this test is for the Samurai Warriors 5 build of services.c (run_sw5_host.py gives the SW5 build's macros)"
#endif
#include "services.c"
#include <setjmp.h>

/* ---- the game's figures (sources in the header) ---- */
#define SW5_POOL        0xcd500000ULL    /* services.c APP_POOL_DEFAULT, AoC's game.tsv app_pool (DESIGN S7, 4.4) */
#define SW5_MAIN        0x255c000ULL
#define SW5_SUBSDK0     0x90c000ULL
#define SW5_SUBSDK1     0x6b4000ULL
#define SW5_SDK         0xd2c000ULL
#define SW5_IMAGE       (SW5_MAIN + SW5_SUBSDK0 + SW5_SUBSDK1 + SW5_SDK)   /* 0x4248000, 66.28 MiB */
#define SW5_HEAP        0xc9200000ULL    /* (0xcd500000 - 0x4248000) & ~0x1fffff = 3,218 MiB (DESIGN 8.1, O13) */
#define SW5_ROOT        0xc1800000ULL    /* main+0x142ffe8: nnMain's root block, 3,096 MiB */
#define SW5_GFX_POOL    0x800000ULL      /* main+0xcc0018: aligned_alloc(0x1000, 0x800000) for nv::InitializeGraphics */
#define SW5_PROGRAM_ID  0x010089a0117d4000ULL
#define TWO_MIB         0x200000ULL

/* ---- stubs for what services.c calls outside this file ---- */
static uint64_t g_image = SW5_IMAGE;
static jmp_buf g_fail_jump;
static int g_fail_armed;
static char g_fail_message[256];
_Noreturn void runtime_fail(const char *message) {
    snprintf(g_fail_message, sizeof g_fail_message, "%s", message);
    if (g_fail_armed) { g_fail_armed = 0; longjmp(g_fail_jump, 1); }
    fprintf(stderr, "sw5_mem_accounting_test: unexpected runtime_fail: %s\n", message);
    exit(2);
}
void *runtime_symbol(const char *name) { (void)name; runtime_fail("runtime_symbol called"); }
uint64_t runtime_image_bytes(void) { return g_image; }
uint64_t runtime_output_res_extra_bytes(void) { return 0; }   /* game_patches_sw5.c has no texture heap overlay */
int svc_thread(int num, uint64_t *regs) { (void)num; (void)regs; return 0; }
int runtime_ipc_svc(unsigned num, uint64_t *regs) { (void)num; (void)regs; return 0; }
void runtime_core_checkpoint(void) {}
uint64_t runtime_module_permission(uint64_t address, uint64_t size, unsigned permission) { (void)address; (void)size; (void)permission; return 0; }
uint64_t runtime_module_lock_permission(uint64_t address, uint64_t size, unsigned mask, unsigned attribute) { (void)address; (void)size; (void)mask; (void)attribute; return 0; }
int runtime_module_query(uint64_t address, uint64_t *base, uint64_t *size, unsigned *state, unsigned *permission, unsigned *attribute) {
    (void)address; (void)base; (void)size; (void)state; (void)permission; (void)attribute; return 0; }
void runtime_trace_guest(uint64_t fp, uint64_t lr) { (void)fp; (void)lr; }
void runtime_fs_init(void) {}
void runtime_startup_checkpoint(uintptr_t caller) { (void)caller; }
int runtime_front_focus(void) { return 1; }
#define NO_OVERRIDE(f) void *f(const char *name) { (void)name; return NULL; }
NO_OVERRIDE(runtime_sw5_override) NO_OVERRIDE(runtime_ksa_override) NO_OVERRIDE(runtime_offline_override)
NO_OVERRIDE(runtime_input_override) NO_OVERRIDE(runtime_font_override) NO_OVERRIDE(runtime_codec_override)
NO_OVERRIDE(runtime_movie_override) NO_OVERRIDE(runtime_time_override) NO_OVERRIDE(runtime_applet_override)
NO_OVERRIDE(runtime_swkbd_override) NO_OVERRIDE(runtime_account_override) NO_OVERRIDE(runtime_fs_override)
NO_OVERRIDE(runtime_front_override) NO_OVERRIDE(runtime_gfx_override)

/* ---- helpers ---- */
static int g_failed, g_checks;
static const char *group = "?";
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_failed++; printf("FAIL [%s] %s:%d: ", group, __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static uint64_t g_r[32];
static uint64_t svc(unsigned num, uint64_t x0, uint64_t x1, uint64_t x2, uint64_t x3) {
    memset(g_r, 0, sizeof g_r); g_r[0] = x0; g_r[1] = x1; g_r[2] = x2; g_r[3] = x3;
    return runtime_svc(num, g_r, "sdk", 0);
}
static uint64_t get_info(unsigned id) { uint64_t rc = svc(0x29, 0, id, 0xffff8001, 0); CHECK(rc == 0, "GetInfo %u result %#llx", id, (unsigned long long)rc); return g_r[1]; }
static uint64_t set_heap(uint64_t size, uint64_t *at) { uint64_t rc = svc(0x01, 0, size, 0, 0); if (at) *at = g_r[1]; return rc; }
static uint64_t map(uint64_t at, uint64_t size) { return svc(0x2c, at, size, 0, 0); }
static uint64_t unmap(uint64_t at, uint64_t size) { return svc(0x2d, at, size, 0, 0); }
struct mem_info { uint64_t base, size; uint32_t state, attr, perm, ipc, device, pad; };
static struct mem_info query(uint64_t addr) { struct mem_info i; memset(&i, 0xee, sizeof i); svc(0x06, (uint64_t)(uintptr_t)&i, 0, addr, 0); return i; }
static double mib(uint64_t v) { return v / 1048576.0; }
/* What nninitStartup computes (main+0xcbfbf8..+0xcbfc00: the MemoryInfo's +0x0 minus +0x8, and #0xffffffffffe00000) */
static uint64_t game_heap(void) {
    uint64_t used = get_info(22), total = get_info(21);   /* QueryMemoryInfo asks 22 first, then 21 (sdk+0x3453e0) */
    CHECK(get_info(6) == total && get_info(7) == used, "GetInfo 6/7 differ from 21/22");
    return (total - used) & ~(TWO_MIB - 1);
}
static void reset(void) {
    CHECK(set_heap(0, NULL) == 0, "reset heap");
    CHECK(alias_bytes == 0 && heap_size == 0, "reset left alias %#llx heap %#zx", (unsigned long long)alias_bytes, heap_size);
}

/* ---- 1. the layout the game asks about before nninitStartup ---- */
static void layout(void) {
    group = "layout";
    CHECK(APP_POOL == SW5_POOL && get_info(6) == SW5_POOL && get_info(21) == SW5_POOL, "pool %#llx", (unsigned long long)APP_POOL);
    /* system resource 0: GetInfo 16 = 0 keeps virtual address memory off (sdk+0x343f34), and 17 is 0 with it */
    CHECK(get_info(16) == 0, "GetInfo 16 (system resource) %#llx: virtual address memory would turn on", (unsigned long long)get_info(16));
    CHECK(get_info(17) == 0, "GetInfo 17 %#llx without a system resource", (unsigned long long)get_info(17));
    CHECK(get_info(18) == SW5_PROGRAM_ID, "GetInfo 18 (program id) %#llx", (unsigned long long)get_info(18));
    CHECK(get_info(5) == HEAP_CAP && HEAP_CAP == (4ULL << 30), "heap region size %#llx", (unsigned long long)get_info(5));
    CHECK(heap_size == 0 && alias_bytes == 0 && get_info(22) == SW5_IMAGE, "used before nninitStartup %#llx (image %#llx)",
          (unsigned long long)get_info(22), (unsigned long long)SW5_IMAGE);
    CHECK(SW5_IMAGE == 0x4248000ULL, "image %#llx", (unsigned long long)SW5_IMAGE);
    printf("layout: pool %#llx, image %#llx (%.2f MiB), heap region %#llx at %#llx, alias %#llx at %#llx, system resource %#llx\n",
           (unsigned long long)APP_POOL, (unsigned long long)SW5_IMAGE, mib(SW5_IMAGE), (unsigned long long)get_info(5),
           (unsigned long long)get_info(4), (unsigned long long)get_info(3), (unsigned long long)get_info(2), (unsigned long long)get_info(16));
}

/* ---- 2. nninitStartup: the heap, SetHeapSize, AllocateMemoryBlock's range, nnMain's root block ---- */
static void startup(void) {
    group = "heap";
    uint64_t hsize = game_heap(), at = 0;
    printf("nninitStartup: total %#llx - used %#llx -> heap %#llx (%.0f MiB)\n", (unsigned long long)get_info(21),
           (unsigned long long)get_info(22), (unsigned long long)hsize, mib(hsize));
    CHECK(hsize == SW5_HEAP, "heap %#llx, expected 0xc9200000 for a %#llx image", (unsigned long long)hsize, (unsigned long long)SW5_IMAGE);
    CHECK(hsize % TWO_MIB == 0 && hsize <= HEAP_CAP && hsize + SW5_IMAGE <= SW5_POOL, "heap %#llx: aligned, under the cap, in the pool", (unsigned long long)hsize);
    uint64_t rc = set_heap(hsize, &at);
    CHECK(rc == 0, "SetHeapSize %#llx refused %#llx", (unsigned long long)hsize, (unsigned long long)rc);
    CHECK(heap_size == hsize && at == get_info(4) && at == (uint64_t)(uintptr_t)heap, "SetHeapSize: size %#zx at %#llx",
          heap_size, (unsigned long long)at);
    /* AllocateMemoryBlock(&block, size): the whole range is the heap block, read-write */
    struct mem_info q0 = query(at), q1 = query(at + hsize - 1), q2 = query(at + hsize);
    CHECK(q0.base == at && q0.size == hsize && q0.state == 5 && q0.perm == 3, "QueryMemory at the heap: base %#llx size %#llx state %u perm %u",
          (unsigned long long)q0.base, (unsigned long long)q0.size, q0.state, q0.perm);
    CHECK(q1.base == at && q1.size == hsize && q1.state == 5, "QueryMemory at the heap's last byte: base %#llx size %#llx state %u",
          (unsigned long long)q1.base, (unsigned long long)q1.size, q1.state);
    CHECK(q2.base == at + hsize && q2.state != 5, "QueryMemory past the heap: base %#llx state %u", (unsigned long long)q2.base, q2.state);
    volatile uint64_t *first = (volatile uint64_t *)(uintptr_t)at, *last = (volatile uint64_t *)(uintptr_t)(at + hsize - 8);
    *first = 0x5357354845415031ULL; *last = 0x5357354845415032ULL;   /* the allocator's first header and the block's end */
    CHECK(*first == 0x5357354845415031ULL && *last == 0x5357354845415032ULL, "the heap's first and last pages are not read-write");
    /* nnMain: the root block out of the StandardAllocator on this heap, then the rest for every other malloc */
    CHECK(hsize > SW5_ROOT && hsize - SW5_ROOT == 0x7a00000ULL, "left after the root block %#llx (122 MiB expected)", (unsigned long long)(hsize - SW5_ROOT));
    CHECK(hsize - SW5_ROOT >= SW5_GFX_POOL, "no room for the 8 MiB graphics pool");
    printf("AllocateMemoryBlock: [%#llx, %#llx) read-write, one heap block; nnMain's root block %.0f MiB, %.0f MiB left for the other mallocs\n",
           (unsigned long long)at, (unsigned long long)(at + hsize), mib(SW5_ROOT), mib(hsize - SW5_ROOT));

    /* ---- 3. the alias region keeps exactly the rest of the pool (the game does not use it: virtual address memory off) ---- */
    group = "alias";
    uint64_t room = APP_POOL - runtime_image_bytes() - heap_size - alias_bytes, alias = get_info(2);
    CHECK(room == SW5_POOL - SW5_IMAGE - SW5_HEAP && room < TWO_MIB, "room %#llx after SetHeapSize", (unsigned long long)room);
    CHECK(map(alias, room) == 0 && get_info(22) == APP_POOL, "the rest of the pool (%#llx) does not map", (unsigned long long)room);
    CHECK(map(alias + room, 0x1000) == 0x10801 && alias_bytes == room, "a page past the pool was not refused with LimitReached");
    CHECK(unmap(alias, room) == 0 && alias_bytes == 0, "unmap");
    printf("alias: %#llx (%.0f KiB) of the pool left after the heap; a page more is LimitReached\n", (unsigned long long)room, room / 1024.0);

    /* ---- 4. Horizon's refusals, in its order, none of which changes the heap ---- */
    group = "refuse";
    struct { uint64_t size, want; const char *what; } bad[] = {
        {hsize + 0x1000, 0xca01, "not 2 MiB aligned"}, {HEAP_CAP + TWO_MIB, 0xd001, "past HEAP_CAP"},
        {hsize + TWO_MIB, 0x10801, "2 MiB past the pool"},
        {SW5_POOL & ~(TWO_MIB - 1), 0x10801, "the whole pool (2 MiB aligned) beside the image"}};
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) {
        uint64_t r = set_heap(bad[i].size, NULL);
        CHECK(r == bad[i].want && heap_size == hsize, "SetHeapSize %#llx (%s): %#llx, heap %#zx", (unsigned long long)bad[i].size, bad[i].what,
              (unsigned long long)r, heap_size);
    }
    CHECK(*first == 0x5357354845415031ULL && *last == 0x5357354845415032ULL, "the heap changed under a refused SetHeapSize");
    reset();
}

/* ---- 5. the formula for other image sizes: aligned, accepted, within the pool ---- */
static void sweep(void) {
    group = "sweep";
    static const uint64_t images[] = {SW5_IMAGE, SW5_IMAGE + 0x4000, 0x4400000, 0x4600000 /* RTK14's 70 MB */, 0x4800000, 0x6000000};
    for (unsigned i = 0; i < sizeof images / sizeof *images; i++) {
        g_image = images[i];
        uint64_t hsize = game_heap(), at = 0;
        CHECK(set_heap(hsize, &at) == 0 && heap_size == hsize && hsize % TWO_MIB == 0 && hsize + g_image <= APP_POOL && APP_POOL - g_image - hsize < TWO_MIB,
              "image %#llx: heap %#llx", (unsigned long long)g_image, (unsigned long long)hsize);
        reset();
    }
    g_image = SW5_IMAGE;
}

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    layout();
    startup();
    sweep();
    printf("%s: %d checks, %d failed\n", g_failed ? "FAIL" : "PASS", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
