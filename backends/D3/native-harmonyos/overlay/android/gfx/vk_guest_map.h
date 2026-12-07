/* vk_guest_map.h -- a second mapping of a range of the guest's memory that is not one mapping (Mario Kart World; mkw-boot8,
   the SIGBUS at 134 s). Header only, free of the backend's state: nvn_vk.c includes it under TOTK_GAME_MKW and the host
   tests (tools/sparse_selftest t_guest_map.c, T8) run the same code on real mappings.

   The guest's memory is one shared anonymous object per reservation (runtime/services.c reserve_fixed). A second mapping of
   a range of it is mremap(range, 0, size) (old_size 0: a duplicate of a shared mapping), which takes the object and offset
   of the mapping holding the range's FIRST address and continues in that object for the whole length, whatever is mapped
   at the later addresses. The backend breaks the "one object" premise twice:
     - a live pool of ours has its own memory (a dma-buf) mapped over its range (nvn_vk.c back_pool): an "owner";
     - a finalized pool's bytes go back as an object of their own of exactly the pool's size (unback_pool: a memfd on
       HarmonyOS, a fresh shared object elsewhere), mapped over the pool's range, and it stays there after the pool is
       gone: a "patch". The guest itself never notices (every access lands in the mapping at its address).
   A range across a patch's edge is several objects. A duplicate from inside a patch runs past the end of the patch's
   object: SIGBUS (BUS_ADRERR) on the first access there. mkw-boot8 :7353: lazy_back_units_now's snapshot of the pool
   0x442e68000+0x27000 faulted at alias + 0xb000 = 0x442e73000, the end of the patch the pool 0x442e43000+0x30000 left at
   :7051 (0x442e68000 lies 0x25000 into it). A duplicate from the reservation into a patch does not fault: it reads the
   reservation's pages under the patch (holes back_pool punched: zeros) instead of the patch's bytes, which a snapshot then
   writes over the guest's data in silence.

   vk_gm_patches keeps the patches: disjoint, sorted by lo; a newer patch over part of an older one clips it (what is left
   of the older one keeps its object and its offsets, so it stays one piece). vk_gm_pieces cuts a range at every patch edge
   and every owner edge inside it, so each piece lies in one object; vk_gm_alias maps the pieces: an owner's piece is the
   owner's memory (its fd) mapped at the piece's offset, every other piece a duplicate of its range. A range that is one
   shared piece takes exactly the call it took before (one mremap(old_size 0)). */
#pragma once
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/types.h>

typedef struct { uintptr_t lo, hi; } vk_gm_range;
typedef struct { vk_gm_range *v; int n, cap; } vk_gm_patches;
/* a live pool of ours with its own memory mapped over [base, end): its fd, and the offset of base in it */
typedef struct { uintptr_t base, end; int fd; uint64_t fd_off; } vk_gm_owner;
/* [off, off + len) of the range; owner: index into the owners, or -1 (the guest's shared memory: a patch or a reservation) */
typedef struct { size_t off, len; int owner; } vk_gm_piece;

/* the first patch that ends past a */
static inline int vk_gm_first_after(const vk_gm_patches *p, uintptr_t a) {
    int lo = 0, hi = p->n;
    while (lo < hi) { int m = lo + (hi - lo) / 2; if (p->v[m].hi <= a) lo = m + 1; else hi = m; }
    return lo;
}
/* Records the patch [lo, hi). 0 when the table could not grow (nothing changed: the caller reports it). */
static inline int vk_gm_note(vk_gm_patches *p, uintptr_t lo, uintptr_t hi) {
    if (lo >= hi) return 1;
    int i = vk_gm_first_after(p, lo), j = i;
    while (j < p->n && p->v[j].lo < hi) j++;   /* [i, j) overlap [lo, hi) */
    vk_gm_range put[3]; int n = 0;
    if (i < j && p->v[i].lo < lo) put[n++] = (vk_gm_range){p->v[i].lo, lo};
    put[n++] = (vk_gm_range){lo, hi};
    if (i < j && p->v[j - 1].hi > hi) put[n++] = (vk_gm_range){hi, p->v[j - 1].hi};
    int count = p->n - (j - i) + n;
    if (count > p->cap) {
        int cap = p->cap ? p->cap : 64;
        while (cap < count) cap *= 2;
        vk_gm_range *v = realloc(p->v, (size_t)cap * sizeof *v);
        if (!v) return 0;
        p->v = v; p->cap = cap;
    }
    memmove(p->v + i + n, p->v + j, (size_t)(p->n - j) * sizeof *p->v);
    memcpy(p->v + i, put, (size_t)n * sizeof *put);
    p->n = count;
    return 1;
}
/* The pieces of [src, src + size): their count (0: no memory), *out malloc'd (the caller frees it). Inside an owner the
   owner decides (its memory is mapped over whatever patch lies under it); elsewhere a piece ends at the next patch edge or
   owner start. Owners are disjoint (nvn_vk.c: a pool overlapping one of ours gets no memory of its own, K_CPU, at
   registration and, since the boot8 review, at lazy backing too), so the owner containing an address is the only one;
   gm_owners_locked reports it in red if two ever overlap. */
static inline int vk_gm_pieces(const vk_gm_patches *p, const vk_gm_owner *own, int nown, uintptr_t src, size_t size, vk_gm_piece **out) {
    uintptr_t a = src, end = src + size;
    int n = 0, cap = 4, k = p && p->n ? vk_gm_first_after(p, a) : 0;
    vk_gm_piece *v = malloc((size_t)cap * sizeof *v);
    *out = NULL;
    if (!v) return 0;
    while (a < end) {
        uintptr_t b = end; int o = -1;
        for (int i = 0; i < nown && o < 0; i++) if (a >= own[i].base && a < own[i].end) { o = i; if (own[i].end < b) b = own[i].end; }
        if (o < 0) {
            for (int i = 0; i < nown; i++) if (own[i].base > a && own[i].base < b) b = own[i].base;
            while (p && k < p->n && p->v[k].hi <= a) k++;
            if (p && k < p->n) {
                if (p->v[k].lo <= a) { if (p->v[k].hi < b) b = p->v[k].hi; }
                else if (p->v[k].lo < b) b = p->v[k].lo;
            }
        }
        if (n == cap) {
            vk_gm_piece *w = realloc(v, (size_t)(cap *= 2) * sizeof *v);
            if (!w) { free(v); return 0; }
            v = w;
        }
        v[n++] = (vk_gm_piece){(size_t)(a - src), (size_t)(b - a), o};
        a = b;
    }
    *out = v;
    return n;
}
/* Over an existing mapping at dst (a virtual pool's view): on HarmonyOS neither mmap(MAP_FIXED) nor mremap(MREMAP_FIXED)
   replaces a native buffer's mapping (EINVAL: nvn_vk.c unback_pool, "native buffer unmapped first", 333 times in mkw-boot8),
   and a view that aliased a pool of ours (mtl_pool_alias) is one. A piece refused there is unmapped and mapped again, as
   unback_pool does (the caller has registered [dst, dst + size) with ohos_fault_moving: a game thread touching it in between
   retries). vk_gm_fixed_retries counts them. Host tests (VK_GM_TESTS): vk_gm_test_einval stands for the phone's refusal. */
static uint64_t vk_gm_fixed_retries;
#ifdef VK_GM_TESTS
static int (*vk_gm_test_einval)(void *at, size_t len);
#endif
static inline void *vk_gm_map_piece(void *want, size_t len, uintptr_t from, const vk_gm_owner *o, int over) {
    for (int k = 0;; k++) {
        void *got;
#ifdef VK_GM_TESTS
        if (over && vk_gm_test_einval && vk_gm_test_einval(want, len)) { errno = EINVAL; got = MAP_FAILED; } else
#endif
        got = o ? mmap(want, len, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, o->fd, (off_t)(o->fd_off + (from - o->base)))
                : mremap((void *)from, 0, len, MREMAP_MAYMOVE | MREMAP_FIXED, want);
        if (got == want || !over) return got;
        int e = errno;
        if (k) {   /* refused again over the hole: zero pages keep the view's range reserved (as an unmap request leaves it) */
            mmap(want, len, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
            errno = e; return MAP_FAILED;
        }
        if (e != EINVAL) return got;   /* only the native buffer's refusal is retried; anything else leaves dst as it was */
        if (munmap(want, len)) { errno = e; return MAP_FAILED; }
        vk_gm_fixed_retries++;
    }
}
/* Maps the pieces as a second mapping of [src, src + size): at dst (each piece MAP_FIXED / MREMAP_FIXED over what is there;
   refused once: unmapped first, vk_gm_map_piece) or, dst NULL, in a range reserved for it. Returns the alias, or MAP_FAILED
   with errno: a NULL-dst failure leaves nothing mapped, a dst failure leaves the pieces before the failing one in place. */
static inline void *vk_gm_alias(void *dst, uintptr_t src, size_t size, const vk_gm_piece *pc, int n, const vk_gm_owner *own) {
    if (n == 1 && pc[0].owner < 0)   /* one object: the call as before (over dst: retried once unmapped first) */
        return dst ? vk_gm_map_piece(dst, size, src, NULL, 1) : mremap((void *)src, 0, size, MREMAP_MAYMOVE);
    uint8_t *at = dst;
    if (!at) {
        void *r = mmap(NULL, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (r == MAP_FAILED) return MAP_FAILED;
        at = r;
    }
    for (int i = 0; i < n; i++) {
        void *want = at + pc[i].off;
        void *got = vk_gm_map_piece(want, pc[i].len, src + pc[i].off, pc[i].owner >= 0 ? &own[pc[i].owner] : NULL, dst != NULL);
        if (got != want) {
            int e = errno;
            if (!dst) munmap(at, size);
            errno = e;
            return MAP_FAILED;
        }
    }
    return at;
}
/* MADV_REMOVE of an alias's shared pieces (an owner's memory is never punched): the old pages of a range whose mapping was
   replaced. A piece the alias has read-only (mremap copies the protection of the guest's page, which may be write-protected)
   is made writable first: MADV_REMOVE needs a writable shared mapping (EACCES). Returns how many pieces stayed unpunched. */
static inline int vk_gm_punch(void *alias, const vk_gm_piece *pc, int n) {
    int bad = 0;
    for (int i = 0; i < n; i++) {
        if (pc[i].owner >= 0) continue;
        uint8_t *a = (uint8_t *)alias + pc[i].off;
        if (!madvise(a, pc[i].len, MADV_REMOVE)) continue;
        if (errno == EACCES && !mprotect(a, pc[i].len, PROT_READ | PROT_WRITE) && !madvise(a, pc[i].len, MADV_REMOVE)) continue;
        bad++;
    }
    return bad;
}
