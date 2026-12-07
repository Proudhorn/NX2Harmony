/* T8 (mkw-boot8, the SIGBUS at 134 s): second mappings of guest ranges that are not one mapping. Runs the code nvn_vk.c
   runs under TOTK_GAME_MKW (overlay android/gfx/vk_guest_map.h: lazy_back_units_now's second mapping, mtl_guest_alias for
   totk_vpool.c) on real mappings made as the backend makes them on the phone: the guest's memory is one shared anonymous
   reservation (runtime/services.c reserve_fixed); a pool of ours is backed by other memory mapped over its range (a memfd
   stands for the dma-buf: back_pool); a finalized pool's bytes go back as a memfd of exactly its size mapped over its range
   (unback_pool on HarmonyOS): a patch, which stays.

   T8.1  boot8 on the host: patches 0x43000+0x30000 and 0x74000+0x30000 left by finalized pools (boot8 :7051, :7053), a pool
         at 0x68000+0x27000 (:7344): one mremap(old_size 0) of it faults with SIGBUS at +0xb000, the first patch's end, as the
         snapshot did on the phone (:7353); piece by piece it is three pieces, reads what the guest reads, sees a later guest
         write, and the punch frees each piece in its own object (the patches' and the reservation's other pages keep theirs).
   T8.2  a range from the reservation into a patch: one mremap reads the reservation's holes under the patch (zeros) where the
         guest reads the patch's bytes (what a snapshot would then write over the guest's data); piece by piece: the bytes.
   T8.3  a live pool of ours inside the range: its piece is its memory at the right offset, never punched.
   T8.4  random rounds on real mappings (pools backed, finalized, kept; lazy backings done as lazy_back_units_now does them,
         with guest writes during the move): every second mapping reads what the guest reads, every lazy backing keeps the
         guest's bytes (carry-over included), the patch table stays disjoint and sorted; how often one mremap would have faulted
         or read other bytes is counted from a model of the objects.
   T8.5  totk_vpool.c with mtl_guest_alias (this file's: the header, as nvn_vk.c's): a CPU-visible physical pool across a
         patch's end, mapped into an ALIAS virtual pool and into a SPARSE one's CPU view: both read and write the guest's
         bytes; the same with one mremap (the weak symbol's fallback, before the fix) faults in a child (SIGBUS).
   T8.6  review of the boot8 fix: a view's piece over a native buffer's mapping (HarmonyOS refuses MAP_FIXED / MREMAP_FIXED
         there with EINVAL; simulated through vk_gm_test_einval) is unmapped first and mapped again, an owner's piece and a
         single shared piece alike; refused again, the range keeps zero pages (no hole); other errors are not retried.
   Not covered here (no host build of nvn_vk.c): nvn_vk.c's wiring (unback_pool's patch notes, gm_owners_locked,
   mtl_guest_alias's alias_replace, lazy_back_units_now's flow and its refusal of a run over a pool of ours,
   lazy_over_owner_locked); the header's code they call is.

   Built by run.py with -DTOTK_GAME_MKW -DGAME_NS2 -DNVN_SPARSE_TESTS, nvn_tex.c, nvn_deswizzle.c, nvn_sparse.c, totk_vpool.c
   and the overlay's android/gfx/vk_guest_map.h. */
#include "selftest.h"
#include "nvn_sparse.h"
#include "totk_vpool.h"
#define VK_GM_TESTS 1   /* vk_gm_test_einval: the phone's refusal of MAP_FIXED / MREMAP_FIXED over a native buffer (T8.6) */
#include "vk_guest_map.h"
#include <signal.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#define POOL_MAGIC MAGIC('P', 'O', 'O', 'L')
#define PG 4096u

/* what totk_vpool.c needs from the runtime and the backend: nothing happens, except the guest alias (below) */
void nvn_dirty_add_range(const void *mem, size_t size) { (void)mem; (void)size; }
void nvn_dirty_remove_range(const void *mem) { (void)mem; }
void mtl_pool_add(const void *mem, uint64_t size) { (void)mem; (void)size; }
void mtl_pool_del(const void *mem) { (void)mem; }

/* ---------- the "backend": patches and owners as nvn_vk.c keeps them ---------- */
static vk_gm_patches g_patch;
#define MAXOWN 16
static vk_gm_owner g_own[MAXOWN]; static int g_nown;
static int g_gm_mode = 1;   /* 1: piece by piece (nvn_vk.c's mtl_guest_alias); 0: one mremap (before the fix) */
int mtl_guest_alias(void *dst, const void *src, uint64_t size) {
    if (!g_gm_mode) return mremap((void *)src, 0, size, MREMAP_MAYMOVE | MREMAP_FIXED, dst) == dst;
    vk_gm_piece *pc = NULL;
    int n = vk_gm_pieces(&g_patch, g_own, g_nown, (uintptr_t)src, (size_t)size, &pc);
    void *r = n ? vk_gm_alias(dst, (uintptr_t)src, (size_t)size, pc, n, g_own) : MAP_FAILED;
    free(pc);
    return r == dst;
}
static int memfd(size_t n) {
    int fd = (int)syscall(SYS_memfd_create, "t8", 0);
    if (fd < 0 || ftruncate(fd, (off_t)n)) { perror("memfd"); exit(2); }
    return fd;
}
/* back_pool: the range's bytes into a memfd mapped over it; the old pages punched (src: a snapshot to fill it from instead,
   as lazy backing does, which leaves the old pages to the punch of its second mapping) */
static int back(uint8_t *base, size_t n, const uint8_t *src) {
    int fd = memfd(n);
    uint8_t *tmp = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (tmp == MAP_FAILED) { perror("back tmp"); exit(2); }
    memcpy(tmp, src ? src : base, n);
    if (!src) madvise(base, n, MADV_REMOVE);
    if (mmap(base, n, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0) != base) { perror("back"); exit(2); }
    munmap(tmp, n);
    if (g_nown < MAXOWN) g_own[g_nown++] = (vk_gm_owner){(uintptr_t)base, (uintptr_t)base + n, fd, 0};
    return fd;
}
/* unback_pool (HarmonyOS): a memfd of the pool's size with its bytes over the range; the pool's memory goes; a patch */
static void unback(uint8_t *base, size_t n) {
    int fd = memfd(n);
    uint8_t *tmp = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (tmp == MAP_FAILED) { perror("unback tmp"); exit(2); }
    memcpy(tmp, base, n);
    if (mmap(base, n, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0) != base) { perror("unback"); exit(2); }
    munmap(tmp, n); close(fd);
    for (int i = 0; i < g_nown; i++) if (g_own[i].base == (uintptr_t)base) { close(g_own[i].fd); g_own[i] = g_own[--g_nown]; break; }
    if (!vk_gm_note(&g_patch, (uintptr_t)base, (uintptr_t)base + n)) { fprintf(stderr, "no memory\n"); exit(2); }
}
static void fill(uint8_t *p, size_t n, uint64_t seed) { uint64_t x = seed * 0x9E3779B97F4A7C15ull + 1; for (size_t i = 0; i < n; i += 8) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; memcpy(p + i, &x, 8); } }

/* ---------- a child that may fault: the signal and the fault address ---------- */
static volatile uintptr_t *g_box;   /* shared: [0] fault address, [1] signal, [2] the alias the child made */
static void on_fault(int sig, siginfo_t *si, void *uc) { (void)uc; g_box[0] = (uintptr_t)si->si_addr; g_box[1] = (uintptr_t)sig; _exit(100 + sig); }
static int in_child(void (*what)(void *), void *arg) {
    fflush(stdout); fflush(stderr);
    g_box[0] = g_box[1] = g_box[2] = 0;
    pid_t p = fork();
    if (p < 0) return -1;
    if (!p) {
        struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_sigaction = on_fault; sa.sa_flags = SA_SIGINFO;
        sigaction(SIGBUS, &sa, NULL); sigaction(SIGSEGV, &sa, NULL);
        what(arg); _exit(0);
    }
    int st = 0; waitpid(p, &st, 0);
    if (WIFSIGNALED(st)) return 2000 + WTERMSIG(st);
    int c = WEXITSTATUS(st);
    return c >= 100 ? c - 100 : c ? 1000 + c : 0;
}
typedef struct { uintptr_t src; size_t n; } job;
static void old_dup_read(void *a) {   /* lazy_back_units_now before the fix: mremap(base, 0, size), then the snapshot */
    const job *j = a;
    uint8_t *al = mremap((void *)j->src, 0, j->n, MREMAP_MAYMOVE);
    if (al == MAP_FAILED) _exit(3);
    g_box[2] = (uintptr_t)al;
    /* the snapshot's copy, front to back as the phone's memcpy went (x86 glibc copies the tail first: the fault address
       would be the copy's, not the object's end) */
    volatile uint64_t s = 0;
    for (size_t i = 0; i < j->n; i += 8) s += *(const uint64_t *)(al + i);
    (void)s;
}
static size_t first_diff(const uint8_t *a, const uint8_t *b, size_t n) { for (size_t i = 0; i < n; i++) if (a[i] != b[i]) return i; return n; }
static int resident(const void *p, size_t n) {   /* pages of [p, p + n) in memory */
    unsigned char v[1024]; size_t pages = (n + PG - 1) / PG; int k = 0;
    if (pages > sizeof v || mincore((void *)p, n, v)) return -1;
    for (size_t i = 0; i < pages; i++) k += v[i] & 1;
    return k;
}

static uint8_t *R; static size_t RS;   /* the guest's reservation */

static void t1(void) {
    item_begin();
    uint8_t *A = R + 0x43000, *B = R + 0x74000, *N = R + 0x68000;
    const size_t AN = 0x30000, BN = 0x30000, NN = 0x27000;
    fill(R, 0x100000, 1);
    back(A, AN, NULL); fill(A, AN, 2); unback(A, AN);   /* pool A lived with GPU memory, the game wrote it, it was finalized */
    back(B, BN, NULL); fill(B, BN, 3); unback(B, BN);
    CHECK(g_patch.n == 2 && g_patch.v[0].lo == (uintptr_t)A && g_patch.v[1].hi == (uintptr_t)B + BN, "patch table: %d entries", g_patch.n);
    fill(N, NN, 4);   /* the game made a pool at 0x68000+0x27000 and wrote it through its own view */
    /* before the fix */
    job j = {(uintptr_t)N, NN};
    int sig = in_child(old_dup_read, &j);
    uintptr_t at = g_box[0], al = g_box[2];
    CHECK(sig == SIGBUS && al && at - al == 0xb000, "one mremap(old_size 0): signal %d at +%#llx (want SIGBUS at +0xb000, the patch's end)", sig, (unsigned long long)(at - al));
    printf("  one mremap of 0x68000+0x27000: signal %d at +%#llx (boot8: SIGBUS at +0xb000)\n", sig, (unsigned long long)(at - al));
    /* piece by piece */
    vk_gm_piece *pc = NULL; int n = vk_gm_pieces(&g_patch, NULL, 0, (uintptr_t)N, NN, &pc);
    CHECK(n == 3 && pc[0].off == 0 && pc[0].len == 0xb000 && pc[1].off == 0xb000 && pc[1].len == 0x1000 && pc[2].off == 0xc000 && pc[2].len == 0x1b000,
          "pieces: %d (%#zx+%#zx, ...)", n, n ? pc[0].off : 0, n ? pc[0].len : 0);
    uint8_t *alias = vk_gm_alias(NULL, (uintptr_t)N, NN, pc, n, NULL);
    CHECK(alias != MAP_FAILED, "vk_gm_alias: %s", strerror(errno));
    if (alias != MAP_FAILED) {
        size_t d = first_diff(alias, N, NN);
        CHECK(d == NN, "the second mapping differs from the guest at +%#zx", d);
        N[0x100] ^= 0x5a; N[0xb008] ^= 0x5a; N[0x26ff8] ^= 0x5a;   /* the guest writes during the move */
        CHECK(alias[0x100] == N[0x100] && alias[0xb008] == N[0xb008] && alias[0x26ff8] == N[0x26ff8], "a guest write is not seen in the second mapping");
        /* backed as lazy_back_units_now does: snapshot, GPU memory over the range, the old pages punched in their objects */
        uint8_t *snap = malloc(NN); memcpy(snap, alias, NN);
        int fd = back(N, NN, snap);
        int before_a = resident(A, 0x25000), before_b = resident(N + NN, (size_t)(B + BN - (N + NN)));
        CHECK(vk_gm_punch(alias, pc, n) == 0, "punch: %s", strerror(errno));
        CHECK(resident(alias, NN) == 0, "pages of the old objects still resident after the punch: %d", resident(alias, NN));
        CHECK(resident(A, 0x25000) == before_a && resident(N + NN, (size_t)(B + BN - (N + NN))) == before_b, "the punch freed pages outside the range");
        CHECK(!memcmp(N, snap, NN), "the backed range lost the guest's bytes");
        munmap(alias, NN); free(snap);
        unback(N, NN); (void)fd;
    }
    free(pc);
    item_end("T8.1", "mkw-boot8 on the host: one mremap(old_size 0) of 0x68000+0x27000 across the patches of 0x43000 and 0x74000 faults (SIGBUS) at +0xb000, the patch's end; piece by piece: 3 pieces, the guest's bytes and writes, each piece punched in its own object");
}

static void t2(void) {
    item_begin();
    uint8_t *C = R + 0x200000, *N = R + 0x1f0000; const size_t CN = 0x40000, NN = 0x20000;
    fill(R + 0x1e0000, 0x80000, 11);
    back(C, CN, NULL); fill(C, CN, 12); unback(C, CN);   /* the reservation's pages under C were punched when C was backed */
    uint8_t *old = mremap(N, 0, NN, MREMAP_MAYMOVE);
    CHECK(old != MAP_FAILED, "one mremap: %s", strerror(errno));
    if (old != MAP_FAILED) {
        CHECK(!memcmp(old, N, 0x10000), "one mremap: the reservation's part differs");
        size_t zeros = 0; for (size_t i = 0x10000; i < NN; i++) zeros += !old[i];
        CHECK(memcmp(old + 0x10000, N + 0x10000, 0x10000) && zeros == 0x10000, "one mremap read the patch's bytes (%zu zeros): the hazard is not reproduced", zeros);
        printf("  one mremap of 0x1f0000+0x20000: the patch's 64 KiB read as %zu zero bytes, the guest reads its data there\n", zeros);
        munmap(old, NN);
    }
    vk_gm_piece *pc = NULL; int n = vk_gm_pieces(&g_patch, NULL, 0, (uintptr_t)N, NN, &pc);
    uint8_t *al = n ? vk_gm_alias(NULL, (uintptr_t)N, NN, pc, n, NULL) : MAP_FAILED;
    CHECK(n == 2 && al != MAP_FAILED && !memcmp(al, N, NN), "piece by piece: %d pieces, %s", n, al == MAP_FAILED ? "failed" : "bytes differ");
    if (al != MAP_FAILED) munmap(al, NN);
    free(pc);
    item_end("T8.2", "a range from the reservation into a patch: one mremap reads the reservation's holes (zeros) under the patch, piece by piece reads the guest's bytes");
}

static void t3(void) {
    item_begin();
    uint8_t *D = R + 0x300000, *N = R + 0x2f8000; const size_t DN = 0x20000, NN = 0x30000;
    fill(R + 0x2f0000, 0x40000, 21);
    int fd = back(D, DN, NULL); fill(D, DN, 22);   /* a live pool of ours: the game writes its GPU memory */
    vk_gm_piece *pc = NULL; int n = vk_gm_pieces(&g_patch, g_own, g_nown, (uintptr_t)N, NN, &pc);
    CHECK(n == 3 && pc[1].owner >= 0 && pc[1].off == 0x8000 && pc[1].len == DN, "pieces: %d", n);
    uint8_t *al = n ? vk_gm_alias(NULL, (uintptr_t)N, NN, pc, n, g_own) : MAP_FAILED;
    CHECK(al != MAP_FAILED && !memcmp(al, N, NN), "the second mapping differs from the guest");
    if (al != MAP_FAILED) {
        D[0x1234] ^= 0xa5; CHECK(al[0x8000 + 0x1234] == D[0x1234], "a write into the pool's memory is not seen");
        uint8_t keep[64]; memcpy(keep, D, sizeof keep);
        vk_gm_punch(al, pc, n);
        CHECK(!memcmp(D, keep, sizeof keep), "the punch reached the live pool's memory");
        munmap(al, NN);
    }
    free(pc);
    unback(D, DN); (void)fd;
    item_end("T8.3", "a live pool of ours inside the range: its piece is its own memory at the right offset (writes seen), never punched");
}

/* ---------- T8.4: random rounds against a model of the objects ---------- */
static int *g_obj; static uint32_t *g_ooff; static uint32_t g_objsize[1 << 16]; static int g_nobj = 1;   /* object 0: the reservation */
static uint8_t *g_shadow;   /* what the guest must read everywhere */
static void model_set(size_t lo, size_t n, int obj) {   /* obj < 0: a live pool's own memory */
    for (size_t i = 0; i < n; i++) { g_obj[lo + i] = obj; g_ooff[lo + i] = (uint32_t)i; }
    if (obj >= 0) g_objsize[obj] = (uint32_t)n;
}
/* one mremap from page lo for n pages, as the model sees it: 0 right, 1 other bytes, 2 a fault */
static int model_old(size_t lo, size_t n) {
    int o = g_obj[lo]; uint32_t off0 = g_ooff[lo]; int wrong = 0;
    for (size_t i = 0; i < n; i++) {
        if (off0 + i >= g_objsize[o]) return 2;
        if (g_obj[lo + i] != o || g_ooff[lo + i] != off0 + i) wrong = 1;
    }
    return wrong;
}
static int overlaps_owner(uintptr_t a, uintptr_t b) { for (int i = 0; i < g_nown; i++) if (a < g_own[i].end && b > g_own[i].base) return 1; return 0; }
static void t4(int rounds) {
    item_begin();
    size_t pages = RS / PG;
    g_obj = calloc(pages, sizeof *g_obj); g_ooff = calloc(pages, sizeof *g_ooff); g_shadow = malloc(RS);
    for (size_t i = 0; i < pages; i++) g_ooff[i] = (uint32_t)i;
    g_objsize[0] = (uint32_t)pages;
    /* start over: no patches, no owners */
    while (g_nown) { close(g_own[g_nown - 1].fd); g_nown--; }
    g_patch.n = 0;
    if (mmap(R, RS, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0) != R) { perror("reset"); exit(2); }
    fill(R, RS, 31); memcpy(g_shadow, R, RS);
    unsigned dups = 0, multi = 0, old_wrong = 0, old_fault = 0, lazies = 0, carried_total = 0, bad = 0;
    for (int it = 0; it < rounds && bad < 8; it++) {
        uint32_t op = rnd_below(100);
        size_t lo = rnd_below((uint32_t)pages - 1), n = 1 + rnd_below(96); if (lo + n > pages) n = pages - lo;
        uint8_t *base = R + lo * PG; size_t bytes = n * PG;
        if (op < 35) {   /* a pool gets GPU memory; finalized now or later (a live one finalized when there are many) */
            int room = !overlaps_owner((uintptr_t)base, (uintptr_t)base + bytes) && g_nown < MAXOWN;
            if (room) { back(base, bytes, NULL); model_set(lo, n, -1 - it); }
            if (g_nown && (!room || rnd_below(2) || g_nown > 4)) {
                int k = (int)rnd_below((uint32_t)g_nown); uintptr_t b = g_own[k].base, e = g_own[k].end;
                unback((uint8_t *)b, e - b);
                if (g_nobj == (1 << 16)) { CHECK(0, "model full"); break; }
                model_set((b - (uintptr_t)R) / PG, (e - b) / PG, g_nobj++);
            }
        } else if (op < 45) {   /* the game writes somewhere */
            fill(base, bytes, (uint64_t)it * 7 + 3); memcpy(g_shadow + lo * PG, base, bytes);
        } else {   /* a second mapping of a range; for some, a lazy backing as lazy_back_units_now makes it */
            int lazy = op >= 75 && !overlaps_owner((uintptr_t)base, (uintptr_t)base + bytes) && g_nown < MAXOWN;
            /* the old way, from the model (its own object ids for owners: negative, never past the end of a reservation) */
            int m = g_obj[lo] < 0 ? 0 : model_old(lo, n);
            old_wrong += m == 1; old_fault += m == 2;
            vk_gm_piece *pc = NULL; int np = vk_gm_pieces(&g_patch, g_own, g_nown, (uintptr_t)base, bytes, &pc);
            for (int i = 0; i < np; i++) {   /* each piece in one object, its offsets running on */
                size_t p0 = lo + pc[i].off / PG, pn = pc[i].len / PG;
                for (size_t q = 1; q < pn; q++) if (g_obj[p0 + q] != g_obj[p0] || g_ooff[p0 + q] != g_ooff[p0] + q) { CHECK(0, "round %d: piece %d crosses an object edge at page %zu", it, i, p0 + q); bad++; break; }
            }
            uint8_t *al = np ? vk_gm_alias(NULL, (uintptr_t)base, bytes, pc, np, g_own) : MAP_FAILED;
            if (al == MAP_FAILED) { CHECK(0, "round %d: alias of %zu pages: %s", it, n, strerror(errno)); bad++; free(pc); continue; }
            dups++; multi += np > 1;
            if (memcmp(al, base, bytes) || memcmp(al, g_shadow + lo * PG, bytes)) { CHECK(0, "round %d: the second mapping of page %zu+%zu differs from the guest", it, lo, n); bad++; }
            if (lazy) {
                uint64_t *snap = malloc(bytes); memcpy(snap, al, bytes);
                size_t w = rnd_below((uint32_t)(bytes / 8)); ((uint64_t *)base)[w] ^= 0x1111111111111111ull;   /* written during the move */
                memcpy(g_shadow + lo * PG, base, bytes);
                back(base, bytes, (const uint8_t *)snap);
                const uint64_t *o = (const uint64_t *)al; uint64_t *nw = (uint64_t *)base; size_t carried = 0;
                for (size_t k = 0; k < bytes / 8; k++) if (o[k] != snap[k] && nw[k] == snap[k]) { nw[k] = o[k]; carried++; }
                if (vk_gm_punch(al, pc, np)) { CHECK(0, "round %d: punch: %s", it, strerror(errno)); bad++; }
                if (memcmp(base, g_shadow + lo * PG, bytes)) { CHECK(0, "round %d: the lazy backing of page %zu+%zu lost the guest's bytes", it, lo, n); bad++; }
                model_set(lo, n, -1 - it);
                lazies++; carried_total += (unsigned)carried;
                free(snap);
            }
            munmap(al, bytes); free(pc);
        }
        for (int i = 1; i < g_patch.n; i++) if (g_patch.v[i - 1].hi > g_patch.v[i].lo || g_patch.v[i].lo >= g_patch.v[i].hi) { CHECK(0, "round %d: patch table not disjoint and sorted at %d", it, i); bad++; break; }
        if (!(it & 63) && memcmp(R, g_shadow, RS)) { CHECK(0, "round %d: the guest's memory differs from what it wrote", it); bad++; }
    }
    CHECK(!memcmp(R, g_shadow, RS), "the guest's memory differs from what it wrote");
    CHECK(old_fault > 0 && old_wrong > 0, "the rounds never made a range one mremap gets wrong (%u faults, %u wrong)", old_fault, old_wrong);
    CHECK(carried_total >= lazies, "lazy backings carried %u words over in %u backings (each wrote one during the move)", carried_total, lazies);
    printf("  %u second mappings (%u of several pieces; %u lazy backings, %u words carried over), %d patches in the table; one mremap would have faulted %u times and read other bytes %u times\n",
           dups, multi, lazies, carried_total, g_patch.n, old_fault, old_wrong);
    char what[200]; snprintf(what, sizeof what, "%d random rounds on real mappings: every second mapping reads the guest's bytes, every lazy backing keeps them (carry-over included); the patch table disjoint and sorted", rounds);
    item_end("T8.4", what);
}

/* ---------- T8.5: totk_vpool.c's views through mtl_guest_alias ---------- */
static pool_t *mk_pool(uint32_t flags, uint64_t size, uint8_t *mem) {
    pool_t *p = calloc(1, sizeof *p);
    p->magic = POOL_MAGIC; p->flags = flags; p->size = size; p->mem = mem;
    if (!totk_vpool_init(p)) { fprintf(stderr, "totk_vpool_init failed\n"); exit(2); }
    return p;
}
typedef struct { pool_t *phys; uint64_t size; } vjob;
static void old_alias_read(void *a) {   /* the ALIAS virtual pool's view with one mremap (the weak symbol's fallback) */
    const vjob *j = a;
    g_gm_mode = 0;
    pool_t *v = mk_pool(NVN_MEMORY_POOL_FLAGS_VIRTUAL | NVN_MEMORY_POOL_FLAGS_CPU_CACHED, j->size, NULL);
    totk_mapping_request r; memset(&r, 0, sizeof r);
    r.physical_pool = (const NVNmemoryPool *)(const void *)j->phys; r.physical_offset = 0; r.virtual_offset = 0; r.size = (int64_t)j->size;
    if (!totk_vpool_map(v, 1, &r)) _exit(4);
    g_box[2] = (uintptr_t)v->mem;
    volatile uint64_t s = 0; for (uint64_t i = 0; i < j->size; i += 8) s += *(const uint64_t *)(v->mem + i);
    (void)s;
}
static void t5(void) {
    item_begin();
    while (g_nown) { close(g_own[g_nown - 1].fd); g_nown--; }
    g_patch.n = 0;
    if (mmap(R, RS, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0) != R) { perror("reset"); exit(2); }
    uint8_t *E = R + 0x500000, *S = R + 0x508000; const size_t EN = 0x18000, SN = 0x40000;
    fill(R + 0x4f0000, 0x80000, 41);
    back(E, EN, NULL); fill(E, EN, 42); unback(E, EN);   /* a finalized pool's patch; a physical pool now starts 0x8000 into it */
    pool_t *P = mk_pool(NVN_MEMORY_POOL_FLAGS_PHYSICAL | NVN_MEMORY_POOL_FLAGS_CPU_CACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED, SN, S);
    vjob j = {P, SN};
    int sig = in_child(old_alias_read, &j);
    CHECK(sig == SIGBUS && g_box[2] && g_box[0] - g_box[2] == 0x10000, "the ALIAS view with one mremap: signal %d at +%#llx (want SIGBUS at +0x10000)", sig,
          (unsigned long long)(g_box[0] - g_box[2]));
    printf("  ALIAS view with one mremap: signal %d at +%#llx\n", sig, (unsigned long long)(g_box[0] - g_box[2]));
    g_gm_mode = 1;
    /* ALIAS: the whole virtual pool from offset 0 in one request */
    pool_t *V = mk_pool(NVN_MEMORY_POOL_FLAGS_VIRTUAL | NVN_MEMORY_POOL_FLAGS_CPU_CACHED, SN, NULL);
    totk_mapping_request r; memset(&r, 0, sizeof r);
    r.physical_pool = (const NVNmemoryPool *)(const void *)P; r.size = (int64_t)SN;
    CHECK(totk_vpool_map(V, 1, &r) == 1 && nvn_sparse_mode(V) == NVN_SP_MODE_ALIAS, "ALIAS map: mode %d", (int)nvn_sparse_mode(V));
    CHECK(!memcmp(V->mem, S, SN), "the ALIAS view differs from the physical pool's bytes at +%#zx", first_diff(V->mem, S, SN));
    V->mem[0x100] ^= 0x33; V->mem[0x30000] ^= 0x33;
    CHECK(V->mem[0x100] == S[0x100] && V->mem[0x30000] == S[0x30000], "a write through the ALIAS view is not the guest's");
    /* SPARSE: a request into the middle of a bigger CPU-visible virtual pool; its CPU view (sparse_cpu_view) */
    pool_t *W = mk_pool(NVN_MEMORY_POOL_FLAGS_VIRTUAL | NVN_MEMORY_POOL_FLAGS_CPU_CACHED, 4 * SN, NULL);
    r.virtual_offset = 0x10000;
    CHECK(totk_vpool_map(W, 1, &r) == 1 && nvn_sparse_mode(W) == NVN_SP_MODE_SPARSE, "SPARSE map: mode %d", (int)nvn_sparse_mode(W));
    CHECK(!memcmp(W->mem + 0x10000, S, SN), "the SPARSE CPU view differs from the physical pool's bytes at +%#zx", first_diff(W->mem + 0x10000, S, SN));
    W->mem[0x10000 + 0x20000] ^= 0x44;
    CHECK(W->mem[0x30000] == S[0x20000] && V->mem[0x20000] == S[0x20000], "a write through the SPARSE view is not the guest's");
    item_end("T8.5", "totk_vpool.c through mtl_guest_alias: a physical pool across a patch's end aliased into an ALIAS virtual pool and a SPARSE pool's CPU view reads and writes the guest's bytes; with one mremap (before the fix) the ALIAS view faults (SIGBUS) at the patch's end");
}

/* ---------- T8.6: over a native buffer's mapping at dst (review of the boot8 fix) ----------
   On HarmonyOS mmap(MAP_FIXED) and mremap(MREMAP_FIXED) over a native buffer's mapping fail with EINVAL (unback_pool's
   "native buffer unmapped first", 333 times in mkw-boot8), and a virtual pool's view that aliased a pool of ours
   (mtl_pool_alias) is one. The host maps over anything: vk_gm_test_einval refuses while a range marked "native" is still
   mapped (mincore answers ENOMEM once it is not). */
static uintptr_t g_nat_lo, g_nat_hi; static int g_nat_always;
static int nat_einval(void *at, size_t len) {
    uintptr_t a = (uintptr_t)at, b = a + len;
    if (b <= g_nat_lo || a >= g_nat_hi) return 0;
    if (g_nat_always) return 1;
    uintptr_t lo = a > g_nat_lo ? a : g_nat_lo, hi = b < g_nat_hi ? b : g_nat_hi;
    unsigned char v[256];
    return (hi - lo) / PG <= sizeof v && !mincore((void *)lo, hi - lo, v);   /* still mapped there */
}
static int mapped(const void *p, size_t n) { unsigned char v[256]; return n / PG <= sizeof v && !mincore((void *)p, n, v); }
static void t6(void) {
    item_begin();
    while (g_nown) { close(g_own[g_nown - 1].fd); g_nown--; }
    g_patch.n = 0;
    if (mmap(R, RS, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0) != R) { perror("reset"); exit(2); }
    fill(R + 0x600000, 0x100000, 61);
    uint8_t *P = R + 0x600000, *Q = R + 0x640000, *S = R + 0x620000; const size_t PN = 0x30000, QN = 0x20000, SN = 0x40000;
    back(P, PN, NULL); fill(P, PN, 62); unback(P, PN);   /* a patch 0x600000+0x30000 */
    back(Q, QN, NULL); fill(Q, QN, 63);                  /* a live pool of ours 0x640000+0x20000 */
    /* a virtual pool's view (its own reservation) whose second half aliased the live pool: a native buffer's mapping there */
    uint8_t *D = mmap(NULL, SN, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (D == MAP_FAILED) { perror("view"); exit(2); }
    if (mmap(D + 0x20000, QN, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, g_own[g_nown - 1].fd, 0) != D + 0x20000) { perror("alias"); exit(2); }
    g_nat_lo = (uintptr_t)D + 0x20000; g_nat_hi = g_nat_lo + QN; g_nat_always = 0; vk_gm_test_einval = nat_einval;
    /* the source 0x620000+0x40000: the patch's last 0x10000, the reservation, the live pool: three pieces, the owner's (at
       D + 0x20000) over the native buffer */
    uint64_t r0 = vk_gm_fixed_retries;
    vk_gm_piece *pc = NULL; int n = vk_gm_pieces(&g_patch, g_own, g_nown, (uintptr_t)S, SN, &pc);
    CHECK(n == 3 && pc[2].owner >= 0 && pc[2].off == 0x20000, "pieces: %d", n);
    void *r = n ? vk_gm_alias(D, (uintptr_t)S, SN, pc, n, g_own) : MAP_FAILED;
    CHECK(r == D && !memcmp(D, S, SN), "over a native buffer: %s", r == D ? "bytes differ" : strerror(errno));
    CHECK(vk_gm_fixed_retries == r0 + 1, "retries counted: %llu, want 1 (the owner's piece)", (unsigned long long)(vk_gm_fixed_retries - r0));
    if (r == D) { S[0x30010] ^= 0x7e; CHECK(D[0x30010] == S[0x30010], "a write into the live pool is not seen through the view"); }
    free(pc);
    /* the native buffer at the view's first half for the next two */
    g_nat_lo = (uintptr_t)D; g_nat_hi = g_nat_lo + QN;
    /* one shared piece over a native buffer (the single mremap path) */
    if (mmap(D, QN, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, g_own[g_nown - 1].fd, 0) != D) { perror("alias 2"); exit(2); }
    uint8_t *S2 = R + 0x6a0000; fill(S2, QN, 64);
    pc = NULL; n = vk_gm_pieces(&g_patch, g_own, g_nown, (uintptr_t)S2, QN, &pc);
    r0 = vk_gm_fixed_retries;
    r = n == 1 ? vk_gm_alias(D, (uintptr_t)S2, QN, pc, n, g_own) : MAP_FAILED;
    CHECK(r == D && !memcmp(D, S2, QN) && vk_gm_fixed_retries == r0 + 1, "one piece over a native buffer: %s, %llu retries", r == D ? "ok" : strerror(errno),
          (unsigned long long)(vk_gm_fixed_retries - r0));
    free(pc);
    /* refused again after the unmap: MAP_FAILED, and the view's range is not left a hole (zero pages) */
    g_nat_always = 1;
    pc = NULL; n = vk_gm_pieces(&g_patch, g_own, g_nown, (uintptr_t)S2, QN, &pc);
    r = vk_gm_alias(D, (uintptr_t)S2, QN, pc, n, g_own);
    int e = errno, hole = !mapped(D, QN);
    CHECK(r == MAP_FAILED && e == EINVAL && !hole && D[0] == 0 && D[QN - 1] == 0, "refused twice: %s, errno %d, %s", r == MAP_FAILED ? "failed" : "mapped", e,
          hole ? "a hole left" : "zero pages");
    free(pc);
    /* another error is not retried: dst stays as it was (an unmapped source: EFAULT / EINVAL from the kernel's own check, no unmap) */
    vk_gm_test_einval = NULL;
    memset(D, 0x5a, QN);
    vk_gm_piece one = {0, QN, -1};
    r0 = vk_gm_fixed_retries;
    r = vk_gm_alias(D, (uintptr_t)D + 0x100000000ull, QN, &one, 1, NULL);
    e = errno;
    CHECK(r == MAP_FAILED && mapped(D, QN) && (e == EINVAL || (vk_gm_fixed_retries == r0 && D[0] == 0x5a)), "an unmapped source: %s, errno %d, %llu retries",
          r == MAP_FAILED ? "failed" : "mapped", e, (unsigned long long)(vk_gm_fixed_retries - r0));
    munmap(D, SN);
    unback(Q, QN);
    item_end("T8.6", "review of the boot8 fix: over a native buffer's mapping (the phone's EINVAL, simulated) a view's owner piece and a single shared piece are unmapped first and mapped again; refused twice, the range keeps zero pages, not a hole");
}

int main(int argc, char **argv) {
    int rounds = argc > 1 ? atoi(argv[1]) : 2000;
    g_box = mmap(NULL, PG, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    RS = 8u << 20;
    R = mmap(NULL, RS, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);   /* reserve_fixed's kind of memory */
    if (R == MAP_FAILED || g_box == MAP_FAILED) { perror("mmap"); return 2; }
    t1();
    t2();
    t3();
    t4(rounds);
    t5();
    t6();
    return finish();
}
