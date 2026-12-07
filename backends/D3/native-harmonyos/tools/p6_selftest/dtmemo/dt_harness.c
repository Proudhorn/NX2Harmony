/* P6 C3 host check: vk_shader_depth_tests of the staged vk_shader.c (TOTK_OHOS, TOTK_GAME_MKW) with its 64-entry memo
   against the same calls with TOTK_VK_OFF=dtmemo. No Vulkan device: the twins a draw may take are put into the shader map
   first (as shader_load_k would after loading them); the bases without one find no seed files, so their load fails and
   the base is drawn (the memo must not keep that). 200 bases (so many share a memo slot), every flag combination that
   decides "twin or not", 200000 calls in a seeded order; each call's result is printed as a number (base i: i, twin of
   base i: 1000 + i), then the count of shader map lookups. Run once with the memo and once without: the results must be
   the same line for line, the lookups fewer with it. */
#include "nvn_hmap.h"
static unsigned long long g_lookups;
static inline void *counted_hm_get(const nvn_hmap *m, const void *k) { g_lookups++; return nvn_hm_get(m, k); }
#define nvn_hm_get(m, k) counted_hm_get(m, k)
#include "vk_shader.c"
#undef nvn_hm_get

/* vk_seed_io.c's (not linked here): no seed pack, and no seed file is found */
int vk_seed_io_active(void) { return 0; }
char *vk_seed_file_read(const char *path, size_t *size) { (void)path; *size = 0; return NULL; }
uint64_t host_now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
/* nvn_vk.c's (not linked here) */
int vk_off(const char *name) {
    const char *e = getenv("TOTK_VK_OFF"); if (!e || !*e) return 0;
    size_t n = strlen(name);
    for (const char *p = e; *p; ) {
        const char *q = strchr(p, ','); size_t l = q ? (size_t)(q - p) : strlen(p);
        if ((l == n && !strncmp(p, name, n)) || (l == 3 && !strncmp(p, "all", 3))) return 1;
        p += l; if (*p == ',') p++;
    }
    return 0;
}

enum { NB = 200 };
static vk_shader *base[NB], *twin[NB];
static uint64_t rng = 0x9e3779b97f4a7c15ull;
static unsigned rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (unsigned)(rng >> 11); }

int main(void) {
    unsetenv("TOTK_SHADER_SEED_DIR");   /* the default seed folder, ./shaders, absent here: a base without a twin in the map fails to load */
    pthread_once(&g_position_once, position_init);
    for (int i = 0; i < NB; i++) {
        vk_shader *s = calloc(1, sizeof *s);
        char v[80]; for (int k = 0; k < 64; k++) v[k] = "0123456789abcdef"[(unsigned)(i * 7919 + k * 31 + (k * k) % 13) & 15];
        v[64] = 0; memcpy(s->key, v, sizeof s->key < sizeof v ? sizeof s->key : sizeof v);
        s->stage = (uint8_t)(i % 23 == 0 ? 0 : 1);            /* a few vertex shaders: returned as they are */
        s->early_flip = (uint8_t)(i % 19 == 0);                /* a twin itself: returned as it is */
        s->auto_early = (uint8_t)(i % 3 == 0);                 /* has the mode: a twin only with alpha to coverage writing depth or stencil */
        s->early_candidate = (uint8_t)(!s->auto_early && i % 3 == 1);   /* can discard: a twin when the draw writes nothing and tests depth */
        s->early_tests = (uint8_t)(s->auto_early);
        s->alpha_func = (uint8_t)(i % 7 == 0 ? 3 : 0);
        s->stencil_mask = i % 5 == 0 ? 0xff00ull << (i % 3) : 0;
        base[i] = s;
        if (i % 4 != 3) {   /* three of four have their twin in the map; the fourth fails to load (no seed) */
            vk_shader *t = calloc(1, sizeof *t); memcpy(t->key, s->key, sizeof t->key); t->stage = 1; t->early_flip = 1;
            shader_key key = {0}; snprintf(key.variant, sizeof key.variant, "%s", v);
            key.early_tests = (uint32_t)((int)(s->early_tests | s->alpha_func << 1) | 16); key.position_policy = g_position_policy; key.stencil = s->stencil_mask;
            nvn_hm_put(&g_shaders, &key, t);
            twin[i] = t;
        }
    }
    const char *e = getenv("TOTK_OHOS_EARLYZ_AUTO");
    printf("TOTK_VK_OFF=%s TOTK_OHOS_EARLYZ_AUTO=%s\n", getenv("TOTK_VK_OFF") ? getenv("TOTK_VK_OFF") : "", e ? e : "");
    unsigned long long twins = 0, calls = 0;
    for (int n = 0; n < 200000; n++) {
        unsigned r = rnd();
        int i = (int)(r % NB), dt = r >> 8 & 1, dw = r >> 9 & 1, st = r >> 10 & 1, a2c = r >> 11 & 1;
        if (r >> 12 & 1) i = (int)(r >> 13) % 24;   /* half the calls on a few hot shaders */
        vk_shader *fs = (r >> 20 & 63) == 0 ? NULL : base[i];
        vk_shader *got = vk_shader_depth_tests(fs, dt, dw, st, a2c);
        int id = -1;
        if (!got) id = -2;
        else for (int k = 0; k < NB; k++) { if (got == base[k]) { id = k; break; } if (got == twin[k]) { id = 1000 + k; break; } }
        printf("%d\n", id);
        calls++; twins += id >= 1000;
    }
    fprintf(stderr, "calls %llu, twins returned %llu, shader map lookups %llu\n", calls, twins, g_lookups);
    printf("lookups %llu\n", g_lookups);
    return 0;
}
