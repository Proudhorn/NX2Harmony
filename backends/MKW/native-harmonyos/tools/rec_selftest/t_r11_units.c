/* P8 R11a unit tests (docs/design/p8-third/R11.md 13.4): the pure header vk_r11.h, built with the overlay's files (run.py
   stages them):
     gate     vk_r11_drained over the modes full, drained and an unknown 2 x every one of the 2^11 inputs, against R11.md 5.3's
              gate without "nopost", written out here independently: 1 only in mode drained at an asynchronous game
              submission's end (with_posts, in_sub, end) with no lag captures, private uniforms, native lag guard, external
              semaphores or PROTECT, and A1 not configured or let through by TOTK_VK_REC_JOIN_A1=1;
     refused  a refused game submission end counts exactly one reason, the first of lag, private uniforms, native lag,
              external, PROTECT, A1; nothing else (mode full, the present, a CPU wait, a mid-submission slot) counts any.
   -DR11_UNITS_BAD (negative control, run.py): the gate without its A1 rule; both checks must FAIL. PASS / FAIL lines; exit 0
   when all passed. */
#include "vk_r11.h"
#include <stdio.h>
#include <string.h>
#ifdef R11_UNITS_BAD
static inline int bad_drained(unsigned mode, vk_r11_in in, uint64_t refused[VK_R11_REF_N]) { in.a1 = 0; return vk_r11_drained(mode, in, refused); }
#define vk_r11_drained bad_drained
#endif

static int failed;
static void report(int ok, const char *name, const char *text) { printf("%s %s: %s\n", ok ? "PASS" : "FAIL", name, text); if (!ok) failed++; }

/* R11.md 5.3 items 1-9 as a set of refusals: the lowest one present is what is counted */
static int expect(unsigned mode, unsigned bits, int *reason) {
    int async = bits & 1, posts = bits >> 1 & 1, in_sub = bits >> 2 & 1, end = bits >> 3 & 1;
    unsigned why = (bits >> 4 & 1 ? 1u << VK_R11_REF_PUBLISH : 0) | (bits >> 5 & 1 ? 1u << VK_R11_REF_LAG : 0) |
                   (bits >> 6 & 1 ? 1u << VK_R11_REF_NATIVE : 0) | (bits >> 7 & 1 ? 1u << VK_R11_REF_EXTERNAL : 0) |
                   (bits >> 8 & 1 ? 1u << VK_R11_REF_PROTECT : 0) | ((bits >> 9 & 1) && !(bits >> 10 & 1) ? 1u << VK_R11_REF_A1 : 0);
    int sub_end = mode == 1 && async && posts && in_sub && end;
    *reason = sub_end && why ? __builtin_ctz(why) : -1;
    return sub_end && !why;
}
static vk_r11_in input(unsigned bits) {
    vk_r11_in in; memset(&in, 0, sizeof in);
    in.async = bits & 1; in.with_posts = bits >> 1 & 1; in.in_sub = bits >> 2 & 1; in.end = bits >> 3 & 1; in.publish = bits >> 4 & 1;
    in.lag = bits >> 5 & 1; in.native_lag = bits >> 6 & 1; in.external = bits >> 7 & 1; in.protect = bits >> 8 & 1; in.a1 = bits >> 9 & 1;
    in.a1_allow = bits >> 10 & 1;
    return in;
}
int main(void) {
    _Static_assert(VK_R11_REF_LAG < VK_R11_REF_PUBLISH && VK_R11_REF_PUBLISH < VK_R11_REF_NATIVE && VK_R11_REF_NATIVE < VK_R11_REF_EXTERNAL &&
                   VK_R11_REF_EXTERNAL < VK_R11_REF_PROTECT && VK_R11_REF_PROTECT < VK_R11_REF_A1 && VK_R11_REF_N == 6, "the refusal order of R11.md 5.3");
    _Static_assert(VK_R11_FULL == 0 && VK_R11_DRAINED == 1, "TOTK_VK_REC_JOIN's values");
    unsigned checked = 0, bad_gate = 0, bad_ref = 0, drained = 0, refused_n = 0, full_ones = 0; char first[200] = "", first_ref[200] = "";
    for (unsigned mode = 0; mode <= 2; mode++) for (unsigned bits = 0; bits < 1u << 11; bits++) {
        uint64_t ref[VK_R11_REF_N]; memset(ref, 0, sizeof ref);
        int reason, want = expect(mode, bits, &reason), got = vk_r11_drained(mode, input(bits), ref);
        checked++; drained += (unsigned)want; full_ones += (unsigned)(mode != 1 && got);
        if (got != want) { if (!bad_gate) snprintf(first, sizeof first, "mode %u inputs %#x: %d, R11.md 5.3 says %d", mode, bits, got, want); bad_gate++; }
        int ok = 1;
        for (int k = 0; k < VK_R11_REF_N; k++) if (ref[k] != (uint64_t)(k == reason)) ok = 0;
        refused_n += reason >= 0;
        if (!ok) { if (!bad_ref) snprintf(first_ref, sizeof first_ref, "mode %u inputs %#x: reason %d expected, counts %llu %llu %llu %llu %llu %llu",
                                          mode, bits, reason, (unsigned long long)ref[0], (unsigned long long)ref[1], (unsigned long long)ref[2],
                                          (unsigned long long)ref[3], (unsigned long long)ref[4], (unsigned long long)ref[5]); bad_ref++; }
    }
    char text[400];
    snprintf(text, sizeof text, "%u combinations (3 modes x 2^11 inputs), %u drained (mode drained, game submission end, gate clear), "
             "%u differ from R11.md 5.3, %u drained outside mode drained%s%s", checked, drained, bad_gate, full_ones, bad_gate ? ": " : "", first);
    report(!bad_gate && !full_ones && drained == 3, "r11a gate", text);
    snprintf(text, sizeof text, "%u refused game submission ends, each counted once under its first reason; %u combinations counted otherwise%s%s",
             refused_n, bad_ref, bad_ref ? ": " : "", first_ref);
    report(!bad_ref && refused_n, "r11a refused", text);
    return failed ? 1 : 0;
}
