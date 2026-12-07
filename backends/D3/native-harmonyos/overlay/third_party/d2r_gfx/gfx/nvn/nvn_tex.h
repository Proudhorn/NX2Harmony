// NVN 贴图存储布局（Tegra X1 块线性），见 nvn_tex.c。
// NVN texture storage layout (Tegra X1 block-linear), see nvn_tex.c.
// HarmonyOS overlay copy: the Android port's header plus five Mario Kart World declarations (TOTK_GAME_MKW only).
#pragma once
#include <stdint.h>

typedef struct {
    int target, format, flags, samples;   // NVNtextureTarget / NVNformat / NVNtextureFlags / 采样数（0 或 1 = 单采样） | NVNtextureTarget / NVNformat / NVNtextureFlags / sample count (0 or 1 = single-sampled)
    uint32_t width, height, depth, levels, stride;
    signed int pkg_block_h:8; unsigned int swizzle_r:3,swizzle_g:3,swizzle_b:3,swizzle_a:3,swizzle_pad:12;                      // 预排布贴图布局参数第 0 字节 + 1（低半字节块高 log2，高半字节块深 log2）；0 = 按自动算法 | Byte 0 of the packaged texture layout parameters + 1 (low nibble log2 block height, high nibble log2 block depth); 0 = use the automatic algorithm
} nvn_texdesc;

typedef struct {
    uint64_t size, layer_size;            // 总存储字节、每层字节 | Total storage bytes, bytes per layer
    uint32_t align, layers, bpb;          // 对齐、层数、每块字节 | Alignment, layer count, bytes per block
    unsigned tileH, tileD;                // 块高 / 块深（log2 GOB 数） | Block height / block depth (log2 of the GOB count)
} nvn_texlayout;

void nvn_tex_layout(const nvn_texdesc *d, nvn_texlayout *o);
uint64_t nvn_tex_level_offset(const nvn_texdesc *d, unsigned level);
int nvn_fmt_bpb(int format, int *bw, int *bh);   // 每块字节（0 = 未知格式），块宽高 | Bytes per block (0 = unknown format), block width and height
// 第 level 级实际使用的块高 / 块深（log2 GOB 数）：贴图级块高按该级行数（块行）收缩，解排布逐级用它
// Block height / block depth actually used by level `level` (log2 of the GOB count): the per-level block height shrinks with that level's row count (block rows), and deswizzling uses it level by level
void nvn_tex_level_tiles(const nvn_texdesc *d, unsigned level, unsigned *tileH, unsigned *tileD);
#ifdef TOTK_GAME_MKW
/* Mario Kart World (overlay nvn_tex.c, sparse rules): the GOB columns level `level` is laid out with (a sparse texture's
   tiled levels are padded to whole 64 KiB tiles; otherwise the level's own), and the 64 KiB tile of a sparse texture in
   texels with the count of its tiled levels (0 and zero sizes when not sparse): NVNtextureSparseTileLayout's numbers. */
uint32_t nvn_tex_level_gobs(const nvn_texdesc *d, unsigned level);
int nvn_tex_sparse_tiles(const nvn_texdesc *d, uint32_t *tw, uint32_t *th, uint32_t *td);
/* The bytes of the storage that hold texels (<= the storage size): a sparse texture's size less the 64 KiB padding after
   its last layer's last level; any other texture's storage size. What the host reads and writes of a texture's storage
   (hle_nvn.c host_extent sets tex_t.L.size from it). */
uint64_t nvn_tex_content_size(const nvn_texdesc *d);
/* What the host may touch of a texture's storage: outside a virtual pool its texels (nvn_tex_content_size), in one its
   storage size; never more than `room` (the bytes from its offset to its pool's end; UINT64_MAX: unbounded). */
uint64_t nvn_tex_host_size(const nvn_texdesc *d, int virtual_pool, uint64_t room);
/* A sparse texture laid out with its 64 KiB tile's block height / depth where the same descriptor without SPARSE takes
   another: 0x10000 | tileH | tileD << 4 | automatic tileH << 8 | automatic tileD << 12; else 0. */
uint32_t nvn_tex_sparse_block(const nvn_texdesc *d);
#endif

/* LINEAR_RENDER_TARGET (0x40) uses pitch storage even without LINEAR (0x10).
   TOTK's CPU-loaded water height/mask textures use that flag alone. */
static inline int nvn_tex_is_linear(const nvn_texdesc *d) { return (d->flags & 0x50) != 0; }
static inline uint32_t nvn_tex_linear_stride(const nvn_texdesc *d) {
    if (d->stride) return d->stride;
    int bw, bh; int bpb = nvn_fmt_bpb(d->format, &bw, &bh);
    uint32_t align = (d->flags & 0x40) ? 128 : 32;
    return (((d->width + bw - 1) / bw) * bpb + align - 1) & ~(align - 1);
}
