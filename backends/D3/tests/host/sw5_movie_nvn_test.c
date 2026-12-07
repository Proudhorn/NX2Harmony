/* Host test: hle_nvn.c's two functions for Samurai Warriors 5's movie decoder in the native-texture mode (its
   TOTK_GAME_SW5 block after nvnTextureWriteTexelsStrided: nvn_host_write_texture, nvn_host_signal_sync; docs/DESIGN-SW5.md
   5.11, section 10 P2). run_sw5_movie.py cuts the block out of the staged hle_nvn.c as it is (sw5_movie_nvn_block.inc);
   the stand-ins below are nvn_obj.h's texture and sync objects (their first fields, as hle_nvn.c reads them) and a
   write_texels that records what it is asked to write. Checks: the texture's format and size are answered and nothing is
   written without a source; a picture goes to level 0 as one whole region {0, 0, 0, w, h, 1} with the caller's row
   stride and no view; an object that is not a texture (another magic, misaligned) answers -1 and writes nothing; the sync
   object counts as done (fenced 1, fence 0: complete at once for nvnSyncWait) and another object answers -1, untouched;
   a write write_texels would stop the process on (a texture of another texel size or a block format, a region past the
   texture, a row shorter than the region) answers -2 and writes nothing. nvn_fmt_bpb is a stand-in with nvn_tex.c's
   values for the formats used here.
   A failed check prints "FAIL [nvn] ..."; the last line is the summary. */
#define TOTK_GAME_SW5 1
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef struct { int xoffset, yoffset, zoffset, width, height, depth; } NVNcopyRegion;   /* nvn.h */
typedef struct { int target, format, flags, samples; uint32_t width, height, depth, levels, stride; } nvn_texdesc;   /* nvn_tex.h (first fields) */
typedef struct { uint32_t magic; nvn_texdesc d; } tex_t;                                 /* nvn_obj.h: magic, then the description */
typedef struct { uint32_t magic, fenced; uint64_t fence; } sync_t;                       /* nvn_obj.h */
typedef struct view_t view_t;
#define MAGIC(a, b, c, d) ((uint32_t)(a) | (uint32_t)(b) << 8 | (uint32_t)(c) << 16 | (uint32_t)(d) << 24)
static struct { int calls; const tex_t *t; const view_t *v; NVNcopyRegion r; const uint8_t *src; ptrdiff_t row, img; } W;
static void write_texels(const char *op, const tex_t *o, const view_t *v, const NVNcopyRegion *r, const uint8_t *src, ptrdiff_t row, ptrdiff_t img) {
    (void)op; W.calls++; W.t = o; W.v = v; W.r = *r; W.src = src; W.row = row; W.img = img;
}
/* nvn_tex.c fmt_of for the formats below: RGBA8 0x25, RGBA16F-class 0x29 (8 bytes), BGRA8 0x9a, ASTC 4x4 0x79 */
static int nvn_fmt_bpb(int f, int *bw, int *bh) {
    int b = f == 0x25 || f == 0x9a ? 4 : f == 0x29 ? 8 : f == 0x79 ? 16 : 0, k = f == 0x79 ? 4 : 1;
    if (bw) *bw = k;
    if (bh) *bh = k;
    return b;
}
#include "sw5_movie_nvn_block.inc"

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; fprintf(stderr, "FAIL [nvn] %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
int main(void) {
    _Alignas(16) static tex_t tex; tex.magic = MAGIC('T', 'E', 'X', 0); tex.d.format = 0x25; tex.d.width = 1280; tex.d.height = 720;
    static uint8_t pic[64 * 4 * 8];
    int tw = 0, th = 0;
    CHECK(nvn_host_write_texture(&tex, NULL, 0, 0, 0, &tw, &th) == 0x25 && tw == 1280 && th == 720 && W.calls == 0);
    CHECK(nvn_host_write_texture(&tex, pic, 64, 8, 64 * 4 + 16, NULL, NULL) == 0x25);
    CHECK(W.calls == 1 && W.t == &tex && W.v == NULL && W.src == pic && W.row == 64 * 4 + 16 && W.img == 0);
    CHECK(W.r.xoffset == 0 && W.r.yoffset == 0 && W.r.zoffset == 0 && W.r.width == 64 && W.r.height == 8 && W.r.depth == 1);
    CHECK(nvn_host_write_texture(&tex, pic, 0, 8, 0, NULL, NULL) == 0x25 && W.calls == 1);   /* an empty picture writes nothing */
    _Alignas(16) static uint8_t other[sizeof(tex_t) + 8]; memset(other, 0, sizeof other);
    CHECK(nvn_host_write_texture(other, pic, 64, 8, 256, &tw, &th) == -1 && W.calls == 1);
    memcpy(other + 4, &tex, sizeof tex);   /* a texture's bytes, misaligned */
    CHECK(nvn_host_write_texture(other + 4, pic, 64, 8, 256, NULL, NULL) == -1 && W.calls == 1);
    CHECK(nvn_host_write_texture(NULL, pic, 64, 8, 256, NULL, NULL) == -1);
    /* writes that write_texels would die on, or that leave the texture: refused, nothing written */
    tex.d.format = 0x29; CHECK(nvn_host_write_texture(&tex, pic, 64, 8, 64 * 4, NULL, NULL) == -2 && W.calls == 1);   /* 8 bytes a texel */
    tex.d.format = 0x79; CHECK(nvn_host_write_texture(&tex, pic, 64, 8, 64 * 4, NULL, NULL) == -2 && W.calls == 1);   /* 4x4 blocks */
    tex.d.format = 0x9a; CHECK(nvn_host_write_texture(&tex, pic, 64, 8, 64 * 4, NULL, NULL) == 0x9a && W.calls == 2); /* BGRA8: written */
    CHECK(nvn_host_write_texture(&tex, pic, 64, 8, 64 * 4 - 4, NULL, NULL) == -2 && W.calls == 2);                    /* row too short */
    CHECK(nvn_host_write_texture(&tex, pic, 1281, 8, 1281 * 4, NULL, NULL) == -2 && W.calls == 2);                    /* past the width */
    CHECK(nvn_host_write_texture(&tex, pic, 64, 721, 64 * 4, NULL, NULL) == -2 && W.calls == 2);                      /* past the height */
    CHECK(nvn_host_write_texture(&tex, NULL, 0, 0, 0, &tw, &th) == 0x9a && W.calls == 2);                             /* the query: the format of any texture */
    _Alignas(16) static sync_t sy; sy.magic = MAGIC('S', 'Y', 'N', 'C'); sy.fenced = 0; sy.fence = 12345;
    CHECK(nvn_host_signal_sync(&sy) == 0 && sy.fenced == 1 && sy.fence == 0);
    _Alignas(16) static sync_t no; no.magic = MAGIC('T', 'E', 'X', 0); no.fenced = 7; no.fence = 9;
    CHECK(nvn_host_signal_sync(&no) == -1 && no.fenced == 7 && no.fence == 9);
    CHECK(nvn_host_signal_sync(NULL) == -1);
    fprintf(stderr, "%s: %d checks, %d failed\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures != 0;
}
