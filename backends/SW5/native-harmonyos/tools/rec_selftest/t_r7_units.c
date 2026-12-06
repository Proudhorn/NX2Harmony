/* P8 R7 unit tests (docs/design/p8-third/R7.md 6.1 item 1): the pure header vk_r7_rules.h, built with the overlay's files
   (run.py stages them):
     classes  vk_r7_copyable over every descriptor type x binding kind x written, against the table of R7.md 2.3 written out
              here independently: only sampled textures (SAMPLED_IMAGE / COMBINED_IMAGE_SAMPLER of kind RB_TEX / RB_TEXSAMP)
              and plain samplers (SAMPLER of kind RB_SAMP), never written;
     bits     vk_r7_bits against vk_draw.c's rule (every SAMPLER and COMBINED_IMAGE_SAMPLER element under a gate with
              VK_C9_SAMP sets it; nothing else sets anything);
     apply    vk_r7_apply over random stages (1-40 bindings of 0-4 elements, random types and keep masks, both gates): the
              kept bindings' elements equal the source byte for byte, every other byte of the destination is untouched,
              the returned bits and the copied count are the reference's.
   -DR7_UNITS_BAD (negative control, run.py): the header's classification takes uniform buffers too, and vk_r7_apply copies
   one element past a kept binding; both checks must FAIL. PASS / FAIL lines; exit 0 when all passed. */
#include "vk_record.h"
#include "vk_record_snaps.h"
#include "vk_r7_rules.h"
#include <stdio.h>
#ifdef R7_UNITS_BAD
static inline int bad_copyable(unsigned dtype, unsigned kind, unsigned rw) {
    return vk_r7_copyable(dtype, kind, rw) || (dtype == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && !rw);
}
static inline unsigned bad_apply(void *dst, const void *src, size_t elem, const uint32_t *counts, const uint32_t *dtypes, unsigned nb,
                                 const uint64_t keep[4], unsigned gate, uint64_t *copied) {
    unsigned bits = vk_r7_apply(dst, src, elem, counts, dtypes, nb, keep, gate, copied);
    size_t k = 0;
    for (unsigned i = 0; i < nb; k += counts[i], i++)
        if (vk_r7_kept(keep, i) && counts[i] && i + 1 < nb && counts[i + 1] && !vk_r7_kept(keep, i + 1)) {   /* one element too many */
            memcpy((char *)dst + (k + counts[i]) * elem, (const char *)src + (k + counts[i]) * elem, elem); break;
        }
    return bits;
}
#define vk_r7_copyable bad_copyable
#define vk_r7_apply bad_apply
#endif

static uint64_t g_rng = 0x7f4a7c15f39cc060ull;
static uint64_t rnd(void) { g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17; return g_rng; }
static uint64_t rn(uint64_t n) { return n ? rnd() % n : 0; }
static int failed;
static void report(int ok, const char *name, const char *text) { printf("%s %s: %s\n", ok ? "PASS" : "FAIL", name, text); if (!ok) failed++; }

/* R7.md 2.3, written out without the header */
static int expect_copyable(unsigned dtype, unsigned kind, unsigned rw) {
    if (rw) return 0;
    switch (dtype) {
    case 2 /* SAMPLED_IMAGE */: case 1 /* COMBINED_IMAGE_SAMPLER */: return kind == 9 /* RB_TEX */ || kind == 13 /* RB_TEXSAMP */;
    case 0 /* SAMPLER */: return kind == 12 /* RB_SAMP */;
    default: return 0;   /* uniform / storage buffers (all kinds), texel buffers, storage images */
    }
}
static void t_classes(void) {
    _Static_assert(RB_TEX == 9 && RB_TEXSAMP == 13 && RB_SAMP == 12, "vk_int.h RB_* (the table above)");
    _Static_assert(VK_DESCRIPTOR_TYPE_SAMPLER == 0 && VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER == 1 && VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE == 2, "Vulkan types");
    unsigned checked = 0, bad = 0, yes = 0; char first[160] = "";
    for (unsigned dtype = 0; dtype <= 10; dtype++) for (unsigned kind = 0; kind <= 26; kind++) for (unsigned rw = 0; rw <= 1; rw++) {
        int got = vk_r7_copyable(dtype, kind, rw), want = expect_copyable(dtype, kind, rw);
        checked++; yes += (unsigned)want;
        if (got != want) { if (!bad) snprintf(first, sizeof first, "dtype %u kind %u rw %u: %d, the table says %d", dtype, kind, rw, got, want); bad++; }
    }
    char text[320]; snprintf(text, sizeof text, "%u combinations, %u copyable, %u differ from R7.md 2.3%s%s", checked, yes, bad, bad ? ": " : "", first);
    report(!bad, "r7 classes", text);
}
static unsigned expect_bits(unsigned dtype, unsigned gate) { return (gate & 2u) && (dtype == 0 || dtype == 1) ? 2u : 0u; }
static void t_bits(void) {
    unsigned bad = 0, n = 0;
    for (unsigned dtype = 0; dtype <= 10; dtype++) for (unsigned gate = 0; gate < 8; gate++, n++) bad += vk_r7_bits(dtype, gate) != expect_bits(dtype, gate);
    char text[160]; snprintf(text, sizeof text, "%u type x gate pairs, %u differ from record_stage_impl's rule (VK_C9_SAMP = %u)", n, bad, (unsigned)VK_C9_SAMP);
    report(!bad && VK_C9_SAMP == 2u, "r7 bits", text);
}
static void t_apply(void) {
    enum { ELEM = sizeof(vk_record_descriptor), MAXN = 40 * 4 };
    static const uint32_t types[] = {0, 1, 2, 3, 6, 7, 4, 5};
    uint8_t *src = malloc(MAXN * ELEM), *dst = malloc(MAXN * ELEM), *was = malloc(MAXN * ELEM), *want = malloc(MAXN * ELEM);
    uint64_t stages = 0, copied_total = 0, bad = 0, bad_bits = 0, bad_count = 0;
    for (int t = 0; t < 200000; t++) {
        unsigned nb = 1 + (unsigned)rn(40), gate = (unsigned)rn(4) & 3;
        uint32_t counts[40], dtypes[40]; uint64_t keep[4] = {0, 0, 0, 0}; size_t total = 0;
        for (unsigned i = 0; i < nb; i++) {
            counts[i] = rn(8) ? 1 + (uint32_t)rn(4) : 0; dtypes[i] = types[rn(8)]; total += counts[i];
            if (rn(2)) vk_r7_keep(keep, i);
        }
        for (size_t k = 0; k < total * ELEM; k++) { src[k] = (uint8_t)rnd(); was[k] = dst[k] = (uint8_t)rnd(); }
        memcpy(want, was, total * ELEM);
        unsigned bits_want = 0; uint64_t count_want = 0; size_t k = 0;
        for (unsigned i = 0; i < nb; k += counts[i], i++) if (vk_r7_kept(keep, i) && counts[i]) {
            memcpy(want + k * ELEM, src + k * ELEM, counts[i] * ELEM); count_want += counts[i]; bits_want |= expect_bits(dtypes[i], gate);
        }
        uint64_t copied = 0;
        unsigned bits = vk_r7_apply(dst, src, ELEM, counts, dtypes, nb, keep, gate, &copied);
        stages++; copied_total += copied;
        bad += memcmp(dst, want, total * ELEM) != 0; bad_bits += bits != bits_want; bad_count += copied != count_want;
    }
    /* the keep mask's edges: bit 63 / 64, the last of 256, beyond 256 never kept */
    uint64_t keep[4] = {0, 0, 0, 0}; vk_r7_keep(keep, 63); vk_r7_keep(keep, 64); vk_r7_keep(keep, 255); vk_r7_keep(keep, 256); vk_r7_keep(keep, 1000);
    int edges = vk_r7_kept(keep, 63) && vk_r7_kept(keep, 64) && vk_r7_kept(keep, 255) && !vk_r7_kept(keep, 256) && !vk_r7_kept(keep, 62) &&
                keep[0] == 1ull << 63 && keep[1] == 1 && keep[3] == 1ull << 63 && !keep[2];
    char text[320];
    snprintf(text, sizeof text, "%llu random stages, %llu elements copied: %llu with other bytes than the reference, %llu wrong bits, %llu wrong counts; mask edges %s",
             (unsigned long long)stages, (unsigned long long)copied_total, (unsigned long long)bad, (unsigned long long)bad_bits, (unsigned long long)bad_count,
             edges ? "right" : "WRONG");
    report(!bad && !bad_bits && !bad_count && edges && copied_total, "r7 apply", text);
    free(src); free(dst); free(was); free(want);
}
int main(void) {
    t_classes(); t_bits(); t_apply();
    return failed ? 1 : 0;
}
