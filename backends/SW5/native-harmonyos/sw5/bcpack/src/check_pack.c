/* check_pack.c -- a built SW5 BC pack through the phone's own reader: vk_bcpack.h (bcpk_load with all its checks,
   the 65536-bucket table, bcpk_find, vk_bcpack_lookup on pitched source rows). Cases come from ../bcpack_check.py
   (slices re-derived from the RomFS, written at a random pitch, with the payload the Python reader read).
     gcc -O2 -std=gnu11 -Wall -I<lib>/include check_pack.c -o check_pack -lpthread   (nvn_hmap.h, vk_bcpack.h)
     ./check_pack PACK CASES EXPECT_COUNT EXPECT_CONFIG          one JSON line on stdout; exit 0 when every check passed
   cases file: u32 n, then n x {u32 fmt, w, h, kind, pitch; u64 hash; u32 in_pack, nsrc, npl; src[nsrc]; payload[npl]}
   (the layout of ../bcpack_ref.py mkcases' cases.bin). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "nvn_hmap.h"
#define LOGV(...) do { fprintf(stderr, "[nvn-vk] " __VA_ARGS__); fputc('\n', stderr); } while (0)
#define RED(n, ...) do { static int said_; if (said_++ < (n)) LOGV("RED " __VA_ARGS__); } while (0)
static uint64_t host_now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
/* vk_fmt.c on the Maleoon 935 (no BC, ETC2; TOTK_OHOS_BC_ETC / TOTK_OHOS_BC6_E5 at their defaults) */
int vk_fmt_bc_etc(int f) { return f == 0x41 || f == 0x45 ? 0 : (f >= 0x42 && f <= 0x48) || f == 0x4d || f == 0x4e ? 1 : -1; }
int vk_fmt_bc6_e5(int f) { return f == 0x50; }
size_t totk_etc_encode(int kind, const uint32_t *rgba, uint32_t w, uint32_t h, uint64_t *dst, int quality) {   /* strict-mode fill only */
    (void)rgba; (void)quality; memset(dst, 0, (size_t)(w / 4) * (h / 4) * (kind ? 16 : 8)); return (size_t)(w / 4) * (h / 4) * (kind ? 16 : 8);
}
#include "vk_bcpack.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { if (fails++ < 20) { fprintf(stderr, "FAIL: " __VA_ARGS__); fputc('\n', stderr); } } } while (0)
static int cmp_off(const void *a, const void *b) {
    const bcpk_entry *x = *(const bcpk_entry *const *)a, *y = *(const bcpk_entry *const *)b;
    return x->off < y->off ? -1 : x->off > y->off;
}
int main(int argc, char **argv) {
    if (argc < 5) { fprintf(stderr, "usage: check_pack PACK CASES EXPECT_COUNT EXPECT_CONFIG\n"); return 2; }
    setenv("TOTK_SW5_BCPACK_PATH", argv[1], 1);
    setenv("TOTK_SW5_BCPACK", "1", 1);
    setenv("TOTK_SW5_BCPACK_MISS", "/tmp/check_pack-miss.tsv", 1);
    remove("/tmp/check_pack-miss.tsv");
    uint64_t want_n = strtoull(argv[3], NULL, 0); uint32_t want_cfg = (uint32_t)strtoul(argv[4], NULL, 0);
    uint64_t t0 = host_now_ns();
    pthread_once(&g_bcpk_once, bcpk_load);   /* the phone's loader: header, config vs this device, checksum, every entry, order */
    uint64_t t1 = host_now_ns();
    CHECK(g_bcpk.n == want_n, "bcpk_load: %llu entries, expected %llu (the loader refused the pack?)", (unsigned long long)g_bcpk.n, (unsigned long long)want_n);
    CHECK(g_bcpk.config == want_cfg, "config %#x, expected %#x", g_bcpk.config, want_cfg);
    /* every entry found by its own key through the bucket table; payloads in the file, 16-aligned, not overlapping */
    uint64_t found = 0, aligned = 0, overlaps = 0;
    const bcpk_entry **byoff = malloc(sizeof *byoff * (g_bcpk.n ? g_bcpk.n : 1));
    for (uint64_t i = 0; i < g_bcpk.n; i++) {
        const bcpk_entry *e = g_bcpk.ix + i;
        found += bcpk_find(e->hash, e->w, e->h, e->fmt) == e;
        aligned += !(e->off & 15);
        byoff[i] = e;
    }
    qsort(byoff, g_bcpk.n, sizeof *byoff, cmp_off);
    for (uint64_t i = 1; i < g_bcpk.n; i++) overlaps += byoff[i - 1]->off + byoff[i - 1]->raw > byoff[i]->off;
    free(byoff);
    CHECK(found == g_bcpk.n, "bcpk_find found %llu of %llu entries by their own keys", (unsigned long long)found, (unsigned long long)g_bcpk.n);
    CHECK(aligned == g_bcpk.n, "%llu of %llu payloads 16-aligned", (unsigned long long)aligned, (unsigned long long)g_bcpk.n);
    CHECK(!overlaps, "%llu overlapping payloads", (unsigned long long)overlaps);
    FILE *f = fopen(argv[2], "rb");
    uint32_t n = 0;
    if (!f || fread(&n, 4, 1, f) != 1) { fprintf(stderr, "cannot read %s\n", argv[2]); return 3; }
    uint64_t hash_ok = 0, hits = 0, misses_ok = 0, equal = 0, kind_ok = 0, pitched = 0, look_ns = 0;
    for (uint32_t i = 0; i < n; i++) {
        struct __attribute__((packed)) { uint32_t f, w, h, k, pitch; uint64_t hs; uint32_t in_pack, nsrc, npl; } c;
        if (fread(&c, sizeof c, 1, f) != 1) { fprintf(stderr, "case %u: short\n", i); return 4; }
        uint8_t *src = malloc(c.nsrc ? c.nsrc : 1), *pl = malloc(c.npl ? c.npl : 1), *out = malloc(c.npl ? c.npl : 1);
        if (!src || !pl || !out || fread(src, 1, c.nsrc, f) != c.nsrc || fread(pl, 1, c.npl, f) != c.npl) { fprintf(stderr, "case %u: short data\n", i); return 5; }
        size_t rb = (size_t)((c.w + 3) / 4) * (size_t)bcpk_bpb((int)c.f), rows = (c.h + 3) / 4;
        pitched += c.pitch != rb;
        uint64_t h = bcpk_slice_hash(src, c.pitch, rb, rows);
        hash_ok += h == c.hs;
        CHECK(h == c.hs, "case %u fmt %#x %ux%u pitch %u: C hash %016llx, Python %016llx", i, c.f, c.w, c.h, c.pitch, (unsigned long long)h, (unsigned long long)c.hs);
        int k = bcpk_kind((int)c.f, vk_fmt_bc_etc((int)c.f), vk_fmt_bc6_e5((int)c.f));
        kind_ok += k == (int)c.k && bcpk_out_bytes(k, c.w, c.h) == c.npl;
        CHECK(k == (int)c.k && bcpk_out_bytes(k, c.w, c.h) == c.npl, "case %u: kind %d / %zu bytes, expected %u / %u", i, k, bcpk_out_bytes(k, c.w, c.h), c.k, c.npl);
        memset(out, 0xcd, c.npl);
        bcpk_why why = {"check", i, 0, 0, 0};
        uint64_t l0 = host_now_ns();
        int r = vk_bcpack_lookup((int)c.f, k, c.w, c.h, src, c.pitch, out, c.npl, &why);
        look_ns += host_now_ns() - l0;
        if (c.in_pack) {
            hits += r == 1;
            CHECK(r == 1, "case %u fmt %#x %ux%u: lookup %d, expected a hit", i, c.f, c.w, c.h, r);
            if (r == 1) { int eq = !memcmp(out, pl, c.npl); equal += eq; CHECK(eq, "case %u: payload differs from the Python reader's", i); }
        } else {
            misses_ok += r == 0;
            CHECK(r == 0, "case %u: lookup %d, expected a miss", i, r);
        }
        free(src); free(pl); free(out);
    }
    fclose(f);
    printf("{\"loaded\": %llu, \"config\": \"%#x\", \"load_ms\": %.1f, \"find_all\": %llu, \"aligned\": %llu, \"overlaps\": %llu, "
           "\"cases\": %u, \"pitched\": %llu, \"hash_equal\": %llu, \"kind_ok\": %llu, \"hits\": %llu, \"payload_equal\": %llu, \"misses_ok\": %llu, "
           "\"lookup_ms\": %.1f, \"fails\": %d}\n",
           (unsigned long long)g_bcpk.n, g_bcpk.config, (t1 - t0) / 1e6, (unsigned long long)found, (unsigned long long)aligned,
           (unsigned long long)overlaps, n, (unsigned long long)pitched, (unsigned long long)hash_ok, (unsigned long long)kind_ok,
           (unsigned long long)hits, (unsigned long long)equal, (unsigned long long)misses_ok, look_ns / 1e6, fails);
    return fails != 0;
}
