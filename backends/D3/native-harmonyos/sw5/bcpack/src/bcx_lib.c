/* libbcx extra exports for the SW5 offline BC pack builder (../bcpack_build.py).
   The key hash is the one in native-harmonyos/overlay/android/gfx/vk_bcpack.h, included here as is (the phone's code, not a copy): XXH64 seed 0 and the
   xxh64-tree-64k slice hash, plus the format / kind / output-size helpers the phone uses to find an entry. The
   transcoders (bcx_transcode / bcx_out_size) come from phone_glue.c, linked into the same .so.
   vk_bcpack.h's runtime parts (bcpk_load, the lookup, the miss writer) are static and unused here, so the compiler drops
   them; the stubs below only satisfy their declarations. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include "nvn_hmap.h"
#define LOGV(...) do { } while (0)
#define RED(n, ...) do { } while (0)
static uint64_t host_now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
int vk_fmt_bc6_e5(int f) { return f == 0x50; }   /* the phone's default (TOTK_OHOS_BC6_E5); vk_fmt_bc_etc is phone_glue.c's */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#include "vk_bcpack.h"
#pragma GCC diagnostic pop

#ifndef BCX_VARIANT
#define BCX_VARIANT "?"
#endif
#ifndef BCX_FLAGS
#define BCX_FLAGS "?"
#endif
const char *bcx_lib_variant(void) { return BCX_VARIANT; }
const char *bcx_lib_flags(void) { return BCX_FLAGS; }
uint64_t bcx_xxh64(const void *p, size_t n) { return bcpk_xxh64(p, n); }
/* rows x row_bytes at src, pitch apart -> the slice key hash (xxh64-tree-64k) */
uint64_t bcx_tree_hash(const uint8_t *src, size_t pitch, size_t row_bytes, size_t rows) { return bcpk_slice_hash(src, pitch, row_bytes, rows); }
int bcx_pk_canon(int f) { return bcpk_canon(f); }
int bcx_pk_bpb(int f) { return bcpk_bpb(f); }
int bcx_pk_kind(int f, int etc, int e5) { return bcpk_kind(f, etc, e5); }
int bcx_pk_etc(int f) { return vk_fmt_bc_etc(f); }
size_t bcx_pk_out_bytes(int kind, uint32_t w, uint32_t h) { return bcpk_out_bytes(kind, w, h); }
int bcx_pk_sizes(void) { return (int)(sizeof(bcpk_header) << 8 | sizeof(bcpk_entry)); }   /* 64 << 8 | 32 */
