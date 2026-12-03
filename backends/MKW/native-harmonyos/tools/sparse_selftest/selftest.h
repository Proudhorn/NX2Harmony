/* Shared helpers of the P3 phase 1 host tests (run.py builds and runs them). Each test prints one line per item:
   "PASS <id> <what>", "FAIL <id> <what>" or "SKIP <id> <what> (<why>)"; the exit status is non-zero when an item failed. */
#pragma once
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned long g_fail_total, g_fail_item;
#define CHECK(cond, ...) do { if (!(cond)) { g_fail_item++; g_fail_total++; if (g_fail_item <= 12) { fprintf(stderr, "    %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } } while (0)
static void item_begin(void) { g_fail_item = 0; }
static void item_end(const char *id, const char *what) {
    if (g_fail_item > 12) fprintf(stderr, "    (%lu failures in all)\n", g_fail_item);
    printf("%s %s %s\n", g_fail_item ? "FAIL" : "PASS", id, what);
    fflush(stdout);
}
static void item_skip(const char *id, const char *what, const char *why) { printf("SKIP %s %s (%s)\n", id, what, why); fflush(stdout); }
static int finish(void) { return g_fail_total ? 1 : 0; }

/* xorshift64*: deterministic patterns and random sweeps */
static uint64_t g_rng = 0x9E3779B97F4A7C15ull;
static uint64_t rnd(void) { g_rng ^= g_rng >> 12; g_rng ^= g_rng << 25; g_rng ^= g_rng >> 27; return g_rng * 0x2545F4914F6CDD1Dull; }
static uint32_t rnd_below(uint32_t n) { return n ? (uint32_t)(rnd() % n) : 0; }
static void fill_rnd(void *p, size_t n) { uint8_t *b = p; for (size_t i = 0; i < n; i++) b[i] = (uint8_t)(rnd() >> 56); }
