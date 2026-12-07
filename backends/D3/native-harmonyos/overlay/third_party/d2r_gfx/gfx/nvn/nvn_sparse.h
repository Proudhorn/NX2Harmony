/* nvn_sparse.h -- the NVN side of sparse virtual memory pools (Mario Kart World, P3 phase 1).

   Design: docs/design/P3-sparse-memory.md 6.2.3 (modes, reservation), 6.2.4 (data structures), 6.2.5 (interface),
   6.3.9 (ASTC native sparse), 6.4 (RT-F1 + RT-D1); plan: docs/design/P3-phase1-plan.md. This file only declares;
   nvn_sparse.c implements. It is platform independent (no Vulkan, no mmap): the host reservation and the CPU view of
   a virtual pool stay in totk_vpool.c (overlay copy), the GPU side is vk_sparse.c (android/gfx/vk_sparse.h).

   Build rule. Everything here is Mario Kart World's: nvn_sparse.c is wrapped whole in #ifdef TOTK_GAME_MKW (other
   games compile it to an empty object), and every file shared with other games includes this header and calls it only
   inside #ifdef TOTK_GAME_MKW, so their preprocessed text stays byte for byte what it was (the plan's OoT check).
   TOTK_OHOS_SPARSE=0 at run time turns the whole thing off: every virtual pool keeps the old totk_vpool path.

   Model.
   - A virtual pool (NVN flag VIRTUAL, 0x200) is UNDECIDED until its first MapVirtual that maps something. One request
     mapping the whole pool from offset 0 makes it ALIAS (the existing host aliases of totk_vpool.c, unchanged); anything
     else that maps a page makes it SPARSE. An empty or unmap-only call leaves it UNDECIDED (nothing is mapped then; as
     NX-H:2401, which decides only when n > 0). A pool larger than NVN_SP_EAGER_SIZE is SPARSE from Initialize (it cannot
     be one alias of a physical pool), and so is a pool a sparse texture (flag SPARSE) is initialized in while UNDECIDED
     (nvn_sparse_force: a pool holding sparse textures is a sparse pool, and their first use may come before the first
     MapVirtual; without this the texture would be made whole, as in mkw-p4-boot4). (NX-H:2311-2331, 2401-2404.)
   - A SPARSE pool keeps a page table at the NVN mapping granularity (4 KiB), stored as one 16-byte entry per 64 KiB
     tile: a tile whose 16 pages map one contiguous run of one physical pool (RUN) is one entry; anything else (pages
     of several pools or not consecutive, or partly unmapped) points at a 16-page sub-table (SCATTER). Leaves of 512
     entries (32 MiB of pool) are allocated on first use.
   - Every request of a SPARSE pool is appended to the pool's change log (a ring of NVN_SP_LOG_N ranges) under a
     monotonic sequence number. Readers (vk_sparse.c, once per submission per image) keep their own cursor and look
     at the page table only for the ranges logged since; a reader the ring has overtaken rescans its whole range
     (NO:105 "more requests than the log holds still end right").
   - Physical pools (flag PHYSICAL, 0x100) are registered at Initialize and get a 32-bit handle: registry slot in
     bits 0-19, slot generation in bits 20-31. Finalize bumps the generation, so page-table entries and device pages
     keyed by the old handle read as stale (unmapped) from then on, even if a new pool reuses the slot or the address.
     A pool finalized while still mapped somewhere leaves its slot retired for good (never reused), so the 12-bit
     generation of a slot that stale entries name can never come round to theirs again.
   - No host aliasing, no dirty tracking and no GPU pool registration change per MapVirtual in SPARSE mode (the costs
     of 6.0 item 1: UP-VP:153-166, MN-V:1762-1764, MN-D:1239-1251). The reservation of a CPU_NO_ACCESS SPARSE pool is
     PROT_NONE (totk_vpool.c; TOTK_OHOS_SPARSE_RESERVE=zero makes it read-only zeros, =shared keeps the old shared
     anonymous one): any host read of
     t->mem that bypasses the page table faults at once (R7) instead of committing memory (S1 sparse_platform.csv:7-8).

   Threads and locks.
   - Writers: MapVirtual / Initialize / Finalize on game threads. Readers: the replay (recording) thread, and
     vk_sparse.c's helpers. Each SPARSE pool has its own mutex (writers and multi-entry readers); the change-log
     sequence and the mode are atomics read without it. The physical registry has a reader-writer lock: readers of
     physical bytes (nvn_sparse_copy, nvn_sparse_phys_read) hold it shared while they read, nvn_sparse_phys_del holds
     it exclusive, so a pool's host storage is never released under a reader (totk_vpool_fini frees it after
     nvn_sparse_phys_del returns).
   - Lock order (outer to inner): vk_res g_tex_mu -> vk_sparse g_sp_mu -> pool mutex -> physical registry lock.
     Backend hooks (mtl_sparse_*) are called with no nvn_sparse lock held.
   - Visibility: a submission sees the page table as of the image's sync in that submission (NO:605: once per
     submission). With synchronous replay that is the state at nvnQueueSubmitCommands; with the translation thread it
     may include mappings made after the submit call (plan, risks). */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "nvn_obj.h"      /* pool_t (MKW adds: struct nvn_sp_vpool *sp; uint32_t sp_phys), tex_t, nvn_texdesc, nvn_texlayout */
#include "totk_vpool.h"   /* totk_mapping_request (0x28 bytes), TOTK_VPOOL_PAGE */

/* ---------- constants ---------- */
#define NVN_SP_PAGE        0x1000u                  /* NVN's mapping granularity: SPARSE pools accept 4 KiB aligned requests (NX-H:2372) */
#define NVN_SP_PAGE_SHIFT  12
#define NVN_SP_TILE        0x10000u                 /* a sparse tile, one page-table entry, one device page (64 KiB) */
#define NVN_SP_TILE_SHIFT  16
#define NVN_SP_TILE_PAGES  16u                      /* 4 KiB pages in a tile */
#define NVN_SP_LEAF_TILES  512u                     /* entries per page-table leaf: 32 MiB of pool */
#define NVN_SP_LOG_N       4096u                    /* change-log ring per SPARSE pool (NX-H:2306) */
#define NVN_SP_EAGER_SIZE  (9ull << 30)             /* larger than MKW's application pool (services.c MKW branch, DESIGN-MKW 3 item 3): SPARSE at Initialize */
#define NVN_SP_MAX_LEVELS  16u
#define NVN_SP_HANDLE_SLOT(h)  ((h) & 0xFFFFFu)     /* physical handle: registry slot (1-based; 0 = none) */
#define NVN_SP_HANDLE_GEN(h)   ((h) >> 20)          /* physical handle: the slot's generation (12 bits, wraps) */
#define NVN_SP_KEY(handle, ppage) ((uint64_t)(handle) << 32 | (uint32_t)(ppage))   /* a 64 KiB run of physical memory: handle, first 4 KiB page */
#define NVN_SP_KEY_HANDLE(k)   ((uint32_t)((k) >> 32))
#define NVN_SP_KEY_PPAGE(k)    ((uint32_t)(k))

/* ---------- switches (read once; logged once) ---------- */
int nvn_sparse_on(void);          /* TOTK_OHOS_SPARSE (default 1): 0 = every virtual pool on the old totk_vpool path */
int nvn_sparse_log_level(void);   /* TOTK_OHOS_SPARSE_LOG (default 0): 1 = census lines (pools, first requests of each pool), 2 = every MapVirtual request (capped) */

/* ---------- pool modes ---------- */
typedef enum {
    NVN_SP_MODE_NONE = 0,         /* not a tracked virtual pool (physical, plain, or TOTK_OHOS_SPARSE=0): the old path */
    NVN_SP_MODE_UNDECIDED,        /* a virtual pool before its first MapVirtual: old reservation, nothing mapped */
    NVN_SP_MODE_ALIAS,            /* its first MapVirtual mapped it whole from offset 0 in one request: totk_vpool's host aliases */
    NVN_SP_MODE_SPARSE            /* page table + change log */
} nvn_sp_mode;

/* ---------- page table (stored; exposed for the host tests and diagnostics) ---------- */
typedef enum { NVN_SP_PTE_UNMAPPED = 0, NVN_SP_PTE_RUN = 1, NVN_SP_PTE_SCATTER = 2 } nvn_sp_pte_kind;
typedef struct nvn_sp_pte {
    uint32_t phys;                /* RUN: physical handle; SCATTER: sub-table index + 1; UNMAPPED: 0 */
    uint32_t ppage;               /* RUN: 4 KiB page of that physical pool behind page 0 of the tile (page i: ppage + i) */
    uint32_t seq;                 /* low 32 bits of the change-log sequence of the request that last changed the tile */
    uint16_t mask;                /* bit i: page i of the tile is mapped (RUN: 0xFFFF) */
    uint8_t kind;                 /* nvn_sp_pte_kind */
    uint8_t flags;                /* reserved (0) */
} nvn_sp_pte;
_Static_assert(sizeof(nvn_sp_pte) == 16, "one page-table entry per 64 KiB tile is 16 bytes (6.2.4)");
typedef struct nvn_sp_pg { uint32_t phys, ppage; } nvn_sp_pg;   /* one 4 KiB page of a SCATTER tile; phys 0 = unmapped */
typedef struct nvn_sp_scatter { nvn_sp_pg pg[NVN_SP_TILE_PAGES]; } nvn_sp_scatter;   /* 128 bytes, only for SCATTER tiles */

typedef struct nvn_sp_vpool nvn_sp_vpool;   /* opaque: a virtual pool's sparse state (pool_t.sp, MKW) */

/* ---------- physical pools ---------- */
typedef struct nvn_sp_phys_info {
    uint32_t handle;              /* registry slot | generation << 20 */
    uint32_t flags;               /* the pool's NVN flags (MKW 1.0.0 probe: 0x189 / 0x18c, CPU_NO_ACCESS and GPU_NO_ACCESS, 6.1.2) */
    const pool_t *pool;           /* the NVN object, identity only */
    uint8_t *cpu;                 /* its host bytes (pool->mem): the game's storage, or totk_vpool's vm_fresh pages for CPU_NO_ACCESS */
    uint64_t size;
    int cpu_readable;             /* !(flags & CPU_NO_ACCESS): the host may read the bytes. Never read the others: a read of
                                     vm_fresh holes commits memory (6.2.3 reason 2; S1 sparse_platform.csv:7-8) */
    int gpu_visible;              /* !(flags & GPU_NO_ACCESS): the pool also has a Vulkan backing of its own; GPU writes through
                                     it as a buffer are not seen by device pages (6.3.7, census only in phase 1) */
} nvn_sp_phys_info;

/* totk_vpool_init (overlay), PHYSICAL pools, after the host storage is settled: registers the pool, stores the handle
   in p->sp_phys and returns it (0 when sparse is off or the registry is full: such a pool is never a sparse source and
   requests naming it are refused, red). */
uint32_t nvn_sparse_phys_add(pool_t *p);
/* totk_vpool_fini (overlay), PHYSICAL pools, BEFORE the host storage is released: bumps the slot's generation (entries
   naming the old handle read as stale = unmapped), drops it from the registry under the exclusive registry lock (so no
   reader is inside its bytes when this returns), then calls mtl_sparse_phys_gone(old handle) with no lock held. A pool
   still mapped somewhere is reported red once (the game unmaps first on hardware) and its slot is never reused. */
void nvn_sparse_phys_del(pool_t *p);
/* The registry entry for handle; 0 when stale. Read under the registry lock (shared): exact at the time of the call,
   valid until the pool's Finalize. */
int nvn_sparse_phys_get(uint32_t handle, nvn_sp_phys_info *out);

/* ---------- virtual pools ---------- */
/* totk_vpool_init (overlay), VIRTUAL pools: allocates the state (leaf directory, log, mutex) and sets p->sp; the mode is
   NONE when sparse is off, SPARSE when p->size > NVN_SP_EAGER_SIZE, else UNDECIDED. Does not touch the reservation
   (totk_vpool.c makes it PROT_NONE when the pool is or becomes SPARSE and has CPU_NO_ACCESS). 0 on allocation failure. */
int nvn_sparse_vpool_add(pool_t *v);
/* totk_vpool_fini (overlay), VIRTUAL pools, before the reservation is released: calls mtl_sparse_vpool_gone(v) with no
   lock held (the backend retires the images over it), drops the physical page references, frees everything, p->sp = NULL. */
void nvn_sparse_vpool_del(pool_t *v);
/* The pool's mode; lock-free (an atomic in the state). NONE for every pool without sparse state. Per texture lookup. */
nvn_sp_mode nvn_sparse_mode(const pool_t *p);
/* totk_vpool_map (overlay), first thing for a pool with p->sp: an UNDECIDED pool's first call that maps a page decides
   (one request, virtual offset 0, size == pool size, a physical pool -> ALIAS; anything else -> SPARSE). An empty call or
   one of unmaps only decides nothing (UNDECIDED is returned: nothing is mapped, so the call changes nothing; totk_vpool
   validates it with nvn_sparse_check and returns). Returns the mode after the call. A census line per decision. */
nvn_sp_mode nvn_sparse_decide(pool_t *v, int n, const totk_mapping_request *r);
/* An UNDECIDED pool becomes SPARSE now (nvnTextureInitialize of a sparse texture in it, through totk_vpool_make_sparse,
   which also makes a CPU_NO_ACCESS pool's reservation PROT_NONE). Returns the mode after the call; a census line naming
   `why` when it decided. */
nvn_sp_mode nvn_sparse_force(pool_t *v, const char *why);
/* Implemented by totk_vpool.c (overlay), not nvn_sparse.c: nvn_sparse_force under totk_vpool's mapping lock, then the
   PROT_NONE reservation of a CPU_NO_ACCESS pool that became SPARSE (as at a deciding MapVirtual). */
nvn_sp_mode totk_vpool_make_sparse(pool_t *v, const char *why);
/* SPARSE or UNDECIDED pools: validates the whole call before anything changes (4 KiB alignment of offsets and size,
   inside the virtual pool, the physical pool registered, current and large enough). Red per failure (first few); 0 = the
   call fails and nothing changed (as totk_vpool's check_request). */
int nvn_sparse_check(const pool_t *v, int n, const totk_mapping_request *r);
/* SPARSE pools, after nvn_sparse_check: applies the requests in order (later ones win where they overlap, as hardware):
   page-table entries (RUN / SCATTER / UNMAPPED normalised per tile), physical page references, one log entry per request
   (adjacent requests of one call coalesced), the global epoch. O(requests x 4 KiB pages), under the pool mutex. The
   physical pools the requests name are looked up again under the locks first: one finalized (or made again with less
   storage) since nvn_sparse_check fails the whole call, red, with nothing changed (0); never applied as an unmap.
   Allocation failure dies (as totk_vpool's "inconsistent pool"). Returns 1 when applied. */
int nvn_sparse_map(pool_t *v, int n, const totk_mapping_request *r);
/* The CPU wrote [voff, voff + n) of a SPARSE pool through its CPU view (nvnTextureWriteTexels into a CPU-visible sparse
   pool): a log entry for the range and the tiles' sequence numbers moved on, the mapping unchanged, so readers look at
   those tiles again (hash, gather) at their next sync. 0 when v is not SPARSE. */
int nvn_sparse_touch(pool_t *v, uint64_t voff, uint64_t n);

/* ---------- change log ---------- */
typedef struct nvn_sp_range { uint64_t lo, hi; } nvn_sp_range;   /* virtual pool offsets [lo, hi), 4 KiB aligned */
/* Requests logged so far in this pool (0 for a pool that is not SPARSE); lock-free acquire load. A reader whose cursor
   equals it has nothing to do: the steady-state cost of a sync is this one comparison (NXMKW README:51-52). */
uint64_t nvn_sparse_log_seq(const pool_t *v);
/* The ranges of the requests from *seq on (at most max), *seq moved to the current end. Returns the count, or -1 when
   the ring no longer holds them all or there are more than max: the reader rescans its whole range (*seq is moved all
   the same). Under the pool mutex. */
int nvn_sparse_log_read(const pool_t *v, uint64_t *seq, nvn_sp_range *out, int max);
/* MapVirtual calls on SPARSE pools so far, all pools (lock-free): a cheap "anything changed anywhere" for reports. */
uint64_t nvn_sparse_epoch(void);

/* ---------- tile queries (the backend's read-only view) ---------- */
typedef enum {
    NVN_SP_TILE_UNMAPPED = 0,     /* no page mapped (or only stale ones) */
    NVN_SP_TILE_WHOLE,            /* 16 pages, one contiguous run of one live physical pool: may share a device page by key */
    NVN_SP_TILE_SCATTER,          /* 16 pages mapped, not one run: a device page of the place's own, content gathered */
    NVN_SP_TILE_PARTIAL           /* 1-15 pages mapped: as SCATTER, the unmapped pages read 0 */
} nvn_sp_tile_state;
typedef struct nvn_sp_tile {
    uint8_t state;                /* nvn_sp_tile_state */
    uint8_t readable;             /* every mapped page is in a CPU-readable physical pool (content can be uploaded) */
    uint16_t mask;                /* mapped live 4 KiB pages */
    uint32_t seq;                 /* low 32 bits of the log sequence that last changed the tile (0: never mapped) */
    uint64_t key;                 /* WHOLE: NVN_SP_KEY(handle, first page): the memory's identity; 0 otherwise */
    const uint8_t *cpu;           /* WHOLE: host address of the 64 KiB run (identity; read it only when readable); NULL otherwise */
} nvn_sp_tile;
/* n consecutive tiles from the 64 KiB-aligned pool offset voff, under one hold of the pool mutex (a rescan of an ASTC
   array is one call of ~23,300 entries). Returns n, 0 when v is not SPARSE or the range is outside it. */
uint32_t nvn_sparse_tiles(const pool_t *v, uint64_t voff, uint32_t n, nvn_sp_tile *out);

/* ---------- bytes ---------- */
enum { NVN_SP_READ_UNREADABLE = 1 };   /* also read pages of CPU_NO_ACCESS physical pools (diagnostics only: commits memory) */
/* Gathers [voff, voff + n) of a SPARSE pool through the page table into dst: unmapped, stale and (without the flag)
   unreadable pages read 0 (NO:95). Holds the pool mutex and the registry lock (shared) while copying. Returns the
   bytes filled with 0. For SCATTER / PARTIAL tiles, the tail, and the WHOLE route's whole-texture uploads. */
uint64_t nvn_sparse_copy(const pool_t *v, void *dst, uint64_t voff, uint64_t n, unsigned flags);
/* As nvn_sparse_copy, voff 4 KiB aligned, and zero[i] = 1 for each 4 KiB page i of the range that read as 0 (unmapped,
   stale, or not readable): the Vulkan side fills those of an ASTC tile with void-extent blocks of colour 0, since an
   all-zero ASTC block is a reserved encoding (error colour) where hardware reads 0 texels. zero may be NULL. */
uint64_t nvn_sparse_copy_pages(const pool_t *v, void *dst, uint64_t voff, uint64_t n, unsigned flags, uint8_t *zero);
/* n bytes (<= 64 KiB) of the physical memory a WHOLE tile's key names, read from that memory and not through a page
   table the game may remap meanwhile (NO:116). Registry lock shared while copying. -1 when the key is stale or the pool
   is not CPU-readable (nothing written). */
int nvn_sparse_phys_read(uint64_t key, void *dst, uint32_t n);
/* 128-bit content hash of n bytes (n a multiple of 64; 64 KiB tiles): CRC32C in four lanes (6.6.3; S1 sparse_hash.csv:4,
   ~2.8 us a tile on a middle core). ARMv8 CRC32 instructions on the device, a portable table version on the host. */
void nvn_sparse_hash(const void *p, size_t n, uint64_t out[2]);

/* ---------- texture geometry (the storage layout of nvn_tex.c, MKW sparse rules) ---------- */
/* A sparse-laid-out 2D texture or 2D array (flag SPARSE, block-linear, single-sampled) in 64 KiB tiles: tiled levels in
   whole tiles (level width padded to whole tiles), then each layer's mip tail; layers 64 KiB aligned (MM-T:96-171). */
typedef struct nvn_sp_geom {
    nvn_texdesc d;                /* the descriptor it was made from */
    nvn_texlayout L;              /* nvn_tex_layout(d): size, layer_size, align (0x10000), tileH */
    uint32_t layers, levels;      /* array layers (1 for 2D), mip levels */
    uint32_t tiled;               /* levels laid out in whole tiles (= numTiledLevels of the tile layout); levels - tiled form the tail */
    uint32_t tw, th;              /* a tile in texels (ASTC 8x8 512x512, BC6H 256x256, RGBA8 128x128, R8 256x256 for standard shapes) */
    uint32_t bw, bh, bpb;         /* format block width / height in texels, bytes per block */
    uint32_t sh;                  /* the block height (log2 GOBs) shaping the tiles: standard for the block size, or the packaged one */
    uint32_t tx[NVN_SP_MAX_LEVELS], ty[NVN_SP_MAX_LEVELS];       /* tiles across / down of each tiled level */
    uint32_t first[NVN_SP_MAX_LEVELS];                           /* index of level l's first tile among a layer's tiles */
    uint64_t loff[NVN_SP_MAX_LEVELS + 1];                        /* byte offset of each level in a layer; loff[tiled] = tail start */
    uint32_t per_layer;           /* tiles of the tiled levels in a layer */
    uint64_t tail_off, tail_bytes;/* the tail in a layer (tail_bytes 0: every level tiled); whole 64 KiB pages */
    int standard;                 /* the tile shape is the standard 64 KiB shape of its block size (a Vulkan standard block can match it, 6.3.8) */
    int edge;                     /* some tiled level is not a whole number of tiles high or wide in texels: EDGE tiles exist (private pages) */
} nvn_sp_geom;
/* Fills g; 0 on success, -1 when d is not such a texture (not SPARSE, linear, 3D, multisampled, buffer, unknown format,
   more than NVN_SP_MAX_LEVELS levels). */
int nvn_sparse_geom(const nvn_texdesc *d, nvn_sp_geom *g);
typedef struct nvn_sp_loc { uint32_t layer, level, tx, ty; int tail; } nvn_sp_loc;   /* tail: 1 = the layer's mip tail (level = tiled) */
/* The place of the tile at texture offset toff (64 KiB aligned, < L.size): its layer and either (level, tx, ty) of a tiled
   level or the tail. 0 on success, -1 outside the texture. */
int nvn_sparse_locate(const nvn_sp_geom *g, uint64_t toff, nvn_sp_loc *loc);
/* The inverse: texture offset of tile (tx, ty) of tiled level `level` in `layer`, or of the layer's tail (level >= tiled). */
uint64_t nvn_sparse_tile_offset(const nvn_sp_geom *g, uint32_t layer, uint32_t level, uint32_t tx, uint32_t ty);
/* NVNtextureSparseTileLayout (NVN2: 32 bytes {numTiledLevels, tileWidth, tileHeight, tileDepth, reserved[16]}) from the same
   layout code as the storage (6.2.2; NX-H:376-380): out[0..3] from nvn_tex_sparse_tiles, out[4..7] = 0. A descriptor that is
   not sparse gets the standard tile of its block size (the P1 table, MM-H:545-559), as before; so does a sparse one whose
   layout gives no tile (a format nvn_tex.c does not know: never 0, a game divides by it, 6.2.1) and a sparse 3D one whose
   storage tile is not the standard 3D shape (smaller than one tile: all mip tail). hle_nvn.c's two entries call it. The
   first answer for each new descriptor shape is logged ("[sparse] tile layout", 6.13 items 20 and 27). */
void nvn_sparse_tile_layout(const nvn_texdesc *d, int32_t out[8]);

/* ---------- deswizzle (block-linear with the Switch 2 GOB order of nvn_deswizzle.c under GAME_NS2) ---------- */
/* One 64 KiB tile (tx, ty) of tiled level `level`, given as its own 64 KiB (`tile`), into linear block rows in dst (pitch
   bytes per block row, >= tw / bw * bpb): *wb bytes x *rows block rows, the part inside the level (a tile is one block row
   of 128 >> sh GOB columns, 8 << sh rows high: NO:103). 0 on success. */
int nvn_sparse_deswizzle_tile(const nvn_sp_geom *g, uint32_t level, uint32_t tx, uint32_t ty, const void *tile,
                              void *dst, size_t pitch, uint32_t *wb, uint32_t *rows);
/* The inverse (host tests build tiles from linear patterns). */
int nvn_sparse_swizzle_tile(const nvn_sp_geom *g, uint32_t level, uint32_t tx, uint32_t ty, const void *src, size_t pitch,
                            void *tile);
/* Level `level` (>= g->tiled) of one layer's mip tail from the tail's own bytes (g->tail_bytes, starting at loff[tiled]),
   into linear block rows. 0 on success. */
int nvn_sparse_deswizzle_tail(const nvn_sp_geom *g, uint32_t level, const void *tail, void *dst, size_t pitch);

/* ---------- backend hooks (weak: the null backend has none) ---------- */
/* A physical pool is gone (nvn_sparse_phys_del): device pages keyed by the handle go once no place maps them and the GPU is
   past the last submission that used them, drawn ones included (mtl_sp_phys_gone, NO:116). Game thread, no lock held. */
void mtl_sparse_phys_gone(uint32_t handle) __attribute__((weak));
/* A SPARSE or UNDECIDED virtual pool is being finalized (nvn_sparse_vpool_del): the images over it are retired. */
void mtl_sparse_vpool_gone(const pool_t *v) __attribute__((weak));

/* ---------- statistics, census, diagnostics ---------- */
typedef struct nvn_sp_stats {
    uint64_t vpools[4];           /* virtual pools by nvn_sp_mode (live) */
    uint64_t vbytes_sparse;       /* size of the live SPARSE pools */
    uint64_t phys, phys_bytes;    /* live registered physical pools */
    uint64_t phys_retired;        /* registry slots retired for good: their pool was finalized while still mapped */
    uint64_t forced;              /* UNDECIDED pools made SPARSE by a sparse texture (nvn_sparse_force) */
    uint64_t touches;             /* nvn_sparse_touch calls (CPU texel writes into CPU-visible SPARSE pools) */
    uint64_t calls, requests, unmaps, max_requests;   /* MapVirtual on SPARSE pools: calls, requests, unmap requests, most requests in a call */
    uint64_t req_4k;              /* requests not 64 KiB aligned (offset or size): only the page table can hold them (6.13 item 18) */
    uint64_t tiles_run, tiles_scatter, tiles_partial; /* live mapped tiles by kind */
    uint64_t phys_pages_mapped;   /* distinct physical 64 KiB pages with a mapping (the 976 MB of NO:111) */
    uint64_t log_overflows;       /* nvn_sparse_log_read returned -1 */
    uint64_t stale_lookups;       /* entries met that name a finalized physical pool */
    uint64_t pt_bytes;            /* page tables, sub-tables and logs */
} nvn_sp_stats;
void nvn_sparse_stats(nvn_sp_stats *out);
/* Census of one texture of a sparse pool (6.13 item 20): one line per new (format, size, layers, levels, flags,
   pkg_block_h, route) the first time; the backend calls it with its route decision. */
void nvn_sparse_census_texture(const tex_t *t, const char *route, const char *why);
/* Crash diagnostics (ohos_fault, before the fault goes to the old handler): when addr lies in a sparse reservation,
   writes "virtual pool <p> +<off> (<mode>)" into buf and returns 1. */
int nvn_sparse_describe(uintptr_t addr, char *buf, size_t n);

#ifdef NVN_SPARSE_TESTS
/* Host tests only: the stored entry of the tile at voff (0 when none) and the scatter sub-table behind it. */
int nvn_sparse_test_pte(const pool_t *v, uint64_t voff, nvn_sp_pte *pte, nvn_sp_scatter *sub);
/* Host tests only: physical page references (4 KiB mappings) of the 64 KiB physical page `page64` of handle. */
uint32_t nvn_sparse_test_phys_refs(uint32_t handle, uint32_t page64);
#endif
