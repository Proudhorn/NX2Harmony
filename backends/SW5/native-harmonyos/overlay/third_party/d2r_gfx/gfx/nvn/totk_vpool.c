// TOTK: NVN physical / virtual memory pools.
// A virtual pool is a host VM range whose 64 KiB pages alias pages of physical pools via mach_vm_remap
// (copy=FALSE), so CPU and GPU writes through either view hit the same physical pages.
// Physical pools marked CPU_NO_ACCESS cannot be observed except through virtual mappings, so they get
// 16 KiB-aligned host storage (game storage may be only 4/8 KiB aligned, which Darwin cannot remap).
// CPU-visible physical pools must alias the game storage itself and therefore must be 16 KiB aligned.
// Linux / Android alias pages with mremap(old_size 0), which needs shared mappings: host storage is shared anonymous
// memory here, and the guest's own memory is too (runtime/services.c reserve_fixed). A backend that keeps pools in
// memory of its own (the Vulkan backend's dma-bufs) maps the pages itself (mtl_pool_alias).
// HarmonyOS overlay copy (Mario Kart World, P3 phase 1, docs/design/P3-phase1-plan.md N4): unchanged for every other game.
// Under TOTK_GAME_MKW a virtual pool has sparse state (nvn_sparse.c) and one of three modes. UNDECIDED until its first
// MapVirtual that maps a page (an empty or unmap-only call changes nothing and decides nothing); ALIAS when that maps
// the whole pool from offset 0 in one request (the path above, unchanged); SPARSE otherwise, from Initialize when larger
// than NVN_SP_EAGER_SIZE, or when a sparse texture is initialized in it first (totk_vpool_make_sparse): then MapVirtual
// only writes nvn_sparse's page table and change log (4 KiB aligned requests), with no host aliasing of a CPU_NO_ACCESS
// pool, no dirty tracking, no pool re-registration with the backend; the reservation of such a pool becomes PROT_NONE in
// place (TOTK_OHOS_SPARSE_RESERVE=zero makes it read-only zeros, =shared keeps the shared anonymous one). Physical pools
// are registered with nvn_sparse.
#include "totk_vpool.h"
#include "nvn_mtl.h"
#include "nvn_dirty.h"
#include "../../host/hle.h"
#if defined(TOTK_GAME_MKW) && !defined(__APPLE__)
#define TOTK_VPOOL_SPARSE 1
#include "nvn_sparse.h"
#include <stdlib.h>
/* nvn_vk.c (MKW, mkw-boot8): a second mapping of the guest's [src, src + size) at dst made piece by piece, one piece per
   object under it (android/gfx/vk_guest_map.h): the backend leaves finalized pools' ranges as objects of their own and maps
   live pools' memory over theirs, so a source range may be several objects, and a lone mremap(old_size 0) continues in the
   first one (past its end: SIGBUS). 1 when done, 0 with errno. Weak: the null backend and the host tests may lack it, and
   then the mremap is made as before. */
int mtl_guest_alias(void *dst, const void *src, uint64_t size) __attribute__((weak));
/* nvn_vk.c (MKW): zero pages at dst, unmapping first where MAP_FIXED is refused over a native buffer's mapping (an earlier
   alias of a pool of ours: EINVAL on HarmonyOS; review of the boot8 fix). 1 when done, 0 with errno. Weak, as above. */
int mtl_guest_zero(void *dst, uint64_t size) __attribute__((weak));
#endif
#if defined(__APPLE__)
#include <mach/mach.h>
#include "mach_vm_compat.h"
#else
#include <errno.h>
#include <string.h>
#include <sys/mman.h>
#endif
#include <pthread.h>
#include <unistd.h>

#define F_CPU_NO_ACCESS NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS
#define F_GPU_NO_ACCESS NVN_MEMORY_POOL_FLAGS_GPU_NO_ACCESS
#define F_PHYSICAL NVN_MEMORY_POOL_FLAGS_PHYSICAL
#define F_VIRTUAL NVN_MEMORY_POOL_FLAGS_VIRTUAL
#define POOL_MAGIC MAGIC('P', 'O', 'O', 'L')

static pthread_mutex_t g_map_mu = PTHREAD_MUTEX_INITIALIZER;

static uint64_t host_page(void) { return (uint64_t)getpagesize(); }
static uint64_t round_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }

#if !defined(__APPLE__)
static uint8_t *vm_fresh(uint64_t span) {
    void *p = mmap(NULL, span, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) { LOG("【红】vpool: mmap(%#llx) failed: %s", (unsigned long long)span, strerror(errno)); return NULL; }
    return p;
}
static void vm_release(uint8_t *p, uint64_t span) { munmap(p, span); }
#else
static void vm_release(uint8_t *p, uint64_t span) { mach_vm_deallocate(mach_task_self(), (mach_vm_address_t)(uintptr_t)p, span); }
static uint8_t *vm_fresh(uint64_t span) {
    mach_vm_address_t a = 0;
    kern_return_t kr = mach_vm_allocate(mach_task_self(), &a, span, VM_FLAGS_ANYWHERE);
    if (kr != KERN_SUCCESS) { LOG("【红】vpool: mach_vm_allocate(%#llx) failed kr=%d", span, kr); return NULL; }
    return (uint8_t *)(uintptr_t)a;
}
#endif

#ifdef TOTK_VPOOL_SPARSE
/* TOTK_OHOS_SPARSE_RESERVE: what a SPARSE CPU_NO_ACCESS pool's reservation becomes. Default (none): PROT_NONE, a stray
   host read faults at once and ohos_fault.c names the pool (N7). `zero`: read-only private anonymous pages, a stray read
   gets zeros (the shared zero page: no memory committed, as the GPU reads an unmapped page) and a write still faults.
   `shared`: the shared anonymous reservation stays (a stray read commits the pages it reads, P3 6.2.3). 0 none, 1 zero,
   2 shared. */
static int reserve_mode(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("TOTK_OHOS_SPARSE_RESERVE"); v = e && !strcmp(e, "shared") ? 2 : e && !strcmp(e, "zero") ? 1 : 0; }
    return v;
}
/* A SPARSE CPU_NO_ACCESS virtual pool: its reservation becomes PROT_NONE (or read-only zeros) in place, the address
   unchanged (P3 6.2.3: the CPU never touches it on hardware, nvnMemoryPoolMap returns NULL; a stray host read of a shared
   anonymous hole commits memory, of PROT_NONE it faults at once). Once per pool (sp_res bit 0), at Initialize or under
   g_map_mu. */
static void sparse_reserve(pool_t *o) {
    if ((o->sp_res & 1) || !o->host || !(o->flags & F_CPU_NO_ACCESS) || nvn_sparse_mode(o) != NVN_SP_MODE_SPARSE) return;
    o->sp_res |= 1;
    int m = reserve_mode();
    if (m == 2) { LOG("[sparse] virtual pool %p: reservation %p+%#llx stays shared (TOTK_OHOS_SPARSE_RESERVE=shared)", (void *)o, (void *)o->host, (unsigned long long)o->span); return; }
    const char *what = m == 1 ? "read-only zeros (TOTK_OHOS_SPARSE_RESERVE=zero)" : "PROT_NONE";
    void *got = mmap(o->host, o->span, m == 1 ? PROT_READ : PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
    if (got != (void *)o->host) { LOG("【红】[sparse] virtual pool %p: %s reservation at %p+%#llx failed: %s (stays shared)", (void *)o, what, (void *)o->host, (unsigned long long)o->span, strerror(errno)); return; }
    LOG("[sparse] virtual pool %p: reservation %p+%#llx is %s", (void *)o, (void *)o->host, (unsigned long long)o->span, what);
}
#endif

int totk_vpool_init(pool_t *o) {
    int phys = (o->flags & F_PHYSICAL) != 0, virt = (o->flags & F_VIRTUAL) != 0;
    o->game_mem = o->mem; o->host = NULL; o->span = 0;
    if (phys == virt) { LOG("【红】vpool: pool flags %#x must be exactly one of PHYSICAL/VIRTUAL", o->flags); return 0; }
    if (!o->size || o->size % TOTK_VPOOL_PAGE) { LOG("【红】vpool: pool size %#llx not a multiple of 64 KiB", o->size); return 0; }
    if (virt && o->mem) { LOG("【红】vpool: virtual pool given storage %p", (void *)o->mem); return 0; }
    if (phys && !o->mem) { LOG("【红】vpool: physical pool without storage"); return 0; }
    if (phys && !(o->flags & F_CPU_NO_ACCESS)) {
        if ((uintptr_t)o->mem % host_page()) { LOG("【红】vpool: CPU-visible physical pool %p not %#llx aligned; cannot alias", (void *)o->mem, host_page()); return 0; }
#ifdef TOTK_VPOOL_SPARSE
        nvn_sparse_phys_add(o);
#endif
        return 1;   // aliases the game storage directly
    }
    o->span = round_up(o->size, host_page());
    o->host = vm_fresh(o->span);
    if (!o->host) return 0;
    o->mem = o->host;
#ifdef TOTK_VPOOL_SPARSE
    if (phys) nvn_sparse_phys_add(o);
    else if (nvn_sparse_vpool_add(o)) sparse_reserve(o);   /* SPARSE from Initialize: larger than NVN_SP_EAGER_SIZE */
#endif
    return 1;
}

int totk_vpool_fini(pool_t *o) {
#ifdef TOTK_VPOOL_SPARSE
    if (o->sp_phys) nvn_sparse_phys_del(o);   /* before the storage goes: no reader is in it once this returns */
    if (o->sp) nvn_sparse_vpool_del(o);
    o->sp_res = 0;
#endif
    if (!o->host) return 0;
    vm_release(o->host, o->span);
    o->host = NULL; o->mem = o->game_mem; o->span = 0;
    return 1;
}

static int check_request(const pool_t *v, const totk_mapping_request *r, int i) {
    uint64_t end = (uint64_t)r->virtual_offset + r->size;
    if (r->virtual_offset < 0 || r->physical_offset < 0 || !r->size) { LOG("【红】vpool: request %d negative/empty range", i); return 0; }
    if ((r->virtual_offset | r->physical_offset | r->size) % TOTK_VPOOL_PAGE) { LOG("【红】vpool: request %d not 64 KiB aligned (v=%#llx p=%#llx n=%#llx)", i, r->virtual_offset, r->physical_offset, r->size); return 0; }
    if (end < r->size || end > v->size) { LOG("【红】vpool: request %d exceeds virtual pool (%#llx > %#llx)", i, end, v->size); return 0; }
    if (!r->physical_pool) return 1;   // unmap
    const pool_t *p = (const pool_t *)(const void *)r->physical_pool;
    if (p->magic != POOL_MAGIC || !(p->flags & F_PHYSICAL)) { LOG("【红】vpool: request %d source %p is not a physical pool", i, (const void *)p); return 0; }
    uint64_t pend = (uint64_t)r->physical_offset + r->size;
    if (pend < r->size || pend > p->size) { LOG("【红】vpool: request %d exceeds physical pool (%#llx > %#llx)", i, pend, p->size); return 0; }
    return 1;
}

// TOTK diagnostics: mapping table (virtual range -> CPU address of the physical backing) so a watch on a GPU
// address can protect the pages the CPU actually touches (the game reads/writes physical pools through their own view).
typedef struct { uintptr_t va, cpu; uint64_t size; } vmap_ent;
static vmap_ent g_vmap[512]; static int g_nvmap;
static void vmap_note(uintptr_t va, uint64_t size, uintptr_t cpu) {
    for (int i = 0; i < g_nvmap; i++) if (g_vmap[i].va == va) { g_vmap[i] = (vmap_ent){va, cpu, size}; return; }
    if (g_nvmap < 512) g_vmap[g_nvmap++] = (vmap_ent){va, cpu, size};
}
int totk_vpool_backing(uintptr_t va, uint64_t len, uintptr_t *cpu) {
    pthread_mutex_lock(&g_map_mu); int r = 0;
    for (int i = 0; i < g_nvmap; i++) { const vmap_ent *e = &g_vmap[i]; if (e->cpu && va >= e->va && va + len <= e->va + e->size) { *cpu = e->cpu + (va - e->va); r = 1; break; } }
    pthread_mutex_unlock(&g_map_mu); return r;
}
#if !defined(__APPLE__)
#ifdef TOTK_VPOOL_SPARSE
/* dst made a second mapping of [src, src + size): through the backend (mtl_guest_alias) when it has one, else mremap */
static void *guest_dup(uint8_t *src, uint64_t size, uint8_t *dst) {
    if (mtl_guest_alias) return mtl_guest_alias(dst, src, size) ? (void *)dst : MAP_FAILED;
    return mremap(src, 0, size, MREMAP_MAYMOVE | MREMAP_FIXED, dst);
}
/* zero pages at dst: through the backend (mtl_guest_zero) when it has one, else mmap */
static void *guest_zero(uint8_t *dst, uint64_t size) {
    if (mtl_guest_zero) return mtl_guest_zero(dst, size) ? (void *)dst : MAP_FAILED;
    return mmap(dst, size, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_SHARED | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
}
#endif
static int apply_request(pool_t *v, const totk_mapping_request *r) {
    uint8_t *dst = v->mem + r->virtual_offset;
    void *got;
    if (!r->physical_pool) {   /* unmap: fresh zero pages */
#ifdef TOTK_VPOOL_SPARSE
        got = guest_zero(dst, r->size);   /* MKW: over an alias of a pool of ours too (review of the boot8 fix) */
#else
        got = mmap(dst, r->size, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_SHARED | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
#endif
        if (got == dst) vmap_note((uintptr_t)dst, r->size, 0);
    } else {                   /* alias the physical pages: a second mapping of the same shared pages */
        const pool_t *p = (const pool_t *)(const void *)r->physical_pool;
        uint8_t *src = p->mem + r->physical_offset;
        got = mtl_pool_alias && mtl_pool_alias(dst, src, r->size) ? (void *)dst   /* the backend's own pool memory (nvn_mtl.h) */
#ifdef TOTK_VPOOL_SPARSE
            : guest_dup(src, r->size, dst);   /* MKW: one piece per object under the source (mkw-boot8) */
#else
            : mremap(src, 0, r->size, MREMAP_MAYMOVE | MREMAP_FIXED, dst);
#endif
        if (got == dst) vmap_note((uintptr_t)dst, r->size, (uintptr_t)src);
    }
    if (got != dst) {
        LOG("【红】vpool: %s at %p size %#llx failed: %s", r->physical_pool ? "alias" : "unmap", (void *)dst, (unsigned long long)r->size, strerror(errno));
        return 0;
    }
    return 1;
}
#else
static int apply_request(pool_t *v, const totk_mapping_request *r) {
    mach_vm_address_t dst = (mach_vm_address_t)(uintptr_t)(v->mem + r->virtual_offset);
    kern_return_t kr;
    if (!r->physical_pool) {
        kr = mach_vm_allocate(mach_task_self(), &dst, r->size, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE);
    } else {
        const pool_t *p = (const pool_t *)(const void *)r->physical_pool;
        vm_prot_t cur, max;
        kr = mach_vm_remap(mach_task_self(), &dst, r->size, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(),
                           (mach_vm_address_t)(uintptr_t)(p->mem + r->physical_offset), FALSE, &cur, &max, VM_INHERIT_NONE);
        if (kr == KERN_SUCCESS && (cur & (VM_PROT_READ | VM_PROT_WRITE)) != (VM_PROT_READ | VM_PROT_WRITE)) { LOG("【红】vpool: alias lost RW (prot=%d)", cur); return 0; }
        if (kr == KERN_SUCCESS) vmap_note((uintptr_t)(v->mem + r->virtual_offset), r->size, (uintptr_t)(p->mem + r->physical_offset));
    }
    if (!r->physical_pool && kr == KERN_SUCCESS) vmap_note((uintptr_t)(v->mem + r->virtual_offset), r->size, 0);
    if (kr != KERN_SUCCESS || dst != (mach_vm_address_t)(uintptr_t)(v->mem + r->virtual_offset)) {
        LOG("【红】vpool: remap at %#llx size %#llx failed kr=%d", (unsigned long long)dst, r->size, kr);
        return 0;
    }
    return 1;
}
#endif

#ifdef TOTK_VPOOL_SPARSE
/* nvn_vk.c (MKW): drops the backend's GPU aliases in [dst, dst + size) of a virtual pool (a SPARSE pool's range that is
   unmapped, or now aliases pages the backend does not own); weak: the null backend has none */
void mtl_pool_unalias(void *dst, uint64_t size) __attribute__((weak));
/* The CPU view of a SPARSE pool the CPU may access (not CPU_NO_ACCESS): the request's pages aliased (or zero pages for
   an unmap) at the virtual address, as apply_request does, and a failure is red, not fatal: the page table is right, the
   GPU side does not depend on it. Under g_map_mu.
   - A physical pool the GPU can access may have its pages in the backend's own memory (a dma-buf mapped over the pool:
     mremap of such a mapping fails); those go through mtl_pool_alias first, which also lets buffers at the virtual
     address resolve to the pool's GPU memory. mremap is the fallback, and the only way for GPU_NO_ACCESS pools.
   - mremap(old_size 0) copies the source mapping's protection: a source page the dirty tracker has write-protected (a
     CPU- and GPU-visible physical pool is tracked) would make the alias read-only, and the tracker does not know the
     alias (a SPARSE pool is not dirty-tracked): a CPU write through the virtual address would fault to the crash
     reporter. The alias is made read-write right after (nxnative hle_nvn.c:2391 does the same, "the source may be
     write-protected by the dirty tracker"). */
static void sparse_cpu_view(pool_t *v, const totk_mapping_request *r) {
    static int reds;
    uint8_t *dst = v->mem + r->virtual_offset;
    void *got;
    if (((uint64_t)r->virtual_offset | (uint64_t)r->physical_offset | r->size) % host_page()) {
        if (reds++ < 8) LOG("【红】[sparse] virtual pool %p: request voff %#llx size %#llx not host-page aligned; its CPU view is not updated", (void *)v, (unsigned long long)r->virtual_offset, (unsigned long long)r->size);
        return;
    }
    const pool_t *p = (const pool_t *)(const void *)r->physical_pool;
    if (p && !(p->flags & F_GPU_NO_ACCESS) && mtl_pool_alias && mtl_pool_alias(dst, p->mem + r->physical_offset, r->size)) {
        vmap_note((uintptr_t)dst, r->size, (uintptr_t)(p->mem + r->physical_offset));
        return;
    }
    if (mtl_pool_unalias) mtl_pool_unalias(dst, r->size);   /* no GPU alias of what was there before */
    if (!p) {
        got = guest_zero(dst, r->size);   /* over an alias of a pool of ours too (review of the boot8 fix) */
        if (got == dst) vmap_note((uintptr_t)dst, r->size, 0);
    } else {
        uint8_t *src = p->mem + r->physical_offset;
        got = guest_dup(src, r->size, dst);   /* one piece per object under the source (mkw-boot8) */
        if (got == dst) {
            vmap_note((uintptr_t)dst, r->size, (uintptr_t)src);
            if (mprotect(dst, r->size, PROT_READ | PROT_WRITE) && reds++ < 8)
                LOG("【红】[sparse] virtual pool %p: CPU view at %p size %#llx not made writable: %s", (void *)v, (void *)dst, (unsigned long long)r->size, strerror(errno));
        }
    }
    if (got != dst && reds++ < 8)
        LOG("【红】[sparse] virtual pool %p: CPU view %s at %p size %#llx failed: %s", (void *)v, r->physical_pool ? "alias" : "unmap", (void *)dst, (unsigned long long)r->size, strerror(errno));
}
/* MapVirtual of a SPARSE pool: the page table and change log only (nvn_sparse_check / nvn_sparse_map); no dirty
   tracking, no mtl_vpool_del / add. 0 (nothing changed) when a request is refused. */
static int sparse_map(pool_t *v, int count, const totk_mapping_request *r) {
    pthread_mutex_lock(&g_map_mu);
    sparse_reserve(v);   /* the call that made it SPARSE */
    pthread_mutex_unlock(&g_map_mu);
    if (!nvn_sparse_check(v, count, r)) return 0;
    if (v->flags & F_CPU_NO_ACCESS) return nvn_sparse_map(v, count, r);
    pthread_mutex_lock(&g_map_mu);   /* the page table and the CPU view change in the same order */
    int ok = nvn_sparse_map(v, count, r);
    for (int i = 0; ok && i < count; i++) sparse_cpu_view(v, &r[i]);
    pthread_mutex_unlock(&g_map_mu);
    return ok;
}
nvn_sp_mode totk_vpool_make_sparse(pool_t *v, const char *why) {
    if (!v || !v->sp) return NVN_SP_MODE_NONE;
    pthread_mutex_lock(&g_map_mu);
    nvn_sp_mode m = nvn_sparse_force(v, why);
    if (m == NVN_SP_MODE_SPARSE) sparse_reserve(v);   /* PROT_NONE for a CPU_NO_ACCESS pool, once */
    pthread_mutex_unlock(&g_map_mu);
    return m;
}
#endif

int totk_vpool_map(pool_t *v, int count, const totk_mapping_request *r) {
    if (!v || v->magic != POOL_MAGIC || !(v->flags & F_VIRTUAL) || !v->mem) { LOG("【红】vpool: MapVirtual target %p is not a virtual pool", (void *)v); return 0; }
    if (count < 0 || (count && !r)) { LOG("【红】vpool: invalid request count %d", count); return 0; }
#ifdef TOTK_VPOOL_SPARSE
    if (v->sp) {
        nvn_sp_mode m = nvn_sparse_decide(v, count, r);
        if (m == NVN_SP_MODE_SPARSE) return sparse_map(v, count, r);
        /* still UNDECIDED: the call maps nothing (empty, or unmaps of a pool nothing was ever mapped into), so it changes
           nothing; validated as a SPARSE call would be. Not the old path: that would register the pool for dirty tracking
           and with the backend before its mode is known. */
        if (m == NVN_SP_MODE_UNDECIDED) return nvn_sparse_check(v, count, r);
    }
#endif
    for (int i = 0; i < count; i++) if (!check_request(v, &r[i], i)) return 0;
    pthread_mutex_lock(&g_map_mu);
    // GPU page tables of the old zero-copy buffer and dirty-page protections refer to the replaced pages.
    nvn_dirty_remove_range(v->mem);
#if defined(__APPLE__)
    mtl_pool_del(v->mem);
#else
    if (mtl_vpool_del) mtl_vpool_del(v->mem); else mtl_pool_del(v->mem);
#endif
    int ok = 1;
    for (int i = 0; ok && i < count; i++) ok = apply_request(v, &r[i]);
#if defined(__APPLE__)
    mtl_pool_add(v->mem, v->size);
#else
    if (mtl_vpool_add) mtl_vpool_add(v->mem, v->size); else mtl_pool_add(v->mem, v->size);
#endif
    nvn_dirty_add_range(v->mem, v->size);
    pthread_mutex_unlock(&g_map_mu);
    if (!ok) die("vpool: mapping failed after validation; virtual pool %p is inconsistent", (void *)v);
    return 1;
}
