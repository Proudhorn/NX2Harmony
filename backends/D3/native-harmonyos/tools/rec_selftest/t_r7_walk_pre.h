/* P8 R7 host test of the walker's side (r7_gen.py): what vk_draw.c's lifted record_stage_impl, freeze memo, vk_draw_c9.inc
   and R7 code need around them. Single-threaded: this is the walker. Every resolution the walk makes is a pure function of
   its inputs here, as R7.md 4.1 assumes of the real ones:
     a texture view   f(texture id, target, the id's registration generation, its identity generation); the registry
                      revision moves with any registration, the identity revision with any identity change
                      (T_R7_RACE=1: a lookup may itself see an identity change, as if another thread made it then);
     a sampler        f(sampler id, its registration generation); the sampler revision moves with any registration;
     a uniform        raw (C9) where the clean map and the frozen spans allow, else a snapshot f(address, size, uniform
                      revision); the clean map can be dirtied at a uniform revision without the address changing;
     generated blocks f(kind, stage, driver revision, seal serial), push constants f(push revision, seal serial).
   The recorder is a model of vk_record.c's contract: chunk ids, an info mark per draw, descriptors only appended, every
   growth a move to new memory (freed old memory: ASan sees a stale pointer), abort rolls back to the mark and renews the id,
   a dispatch ends the chunk. vk_record_committed is the real rule (T_R7_STALE=1, or R7's r7chunk fault without
   T_R7_HONEST=1: no id or mark checked). */
#include "vk_record.h"
#include "vk_record_snaps.h"
#include "vk_c9_rules.h"
#include <time.h>

#define MAXV(a, b) ((a) > (b) ? (a) : (b))
#define MINV(a, b) ((a) < (b) ? (a) : (b))
static uint64_t t_mix(uint64_t h, uint64_t v) { h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2); h *= 0xff51afd7ed558ccdull; return h ^ (h >> 32); }
uint64_t host_now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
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
/* ---------- globals of vk_draw.c / nvn_vk.c / vk_res.c the lifted code reads ---------- */
vk_state S;
vk_dev V;
int vk_rec_profile_on, vk_rec_timing_on;
int vk_inflight_on, g_ic_k, g_pt_on, vk_fg_extract_active;
_Atomic int vk_lag_capture_state;   /* 0: no frame-lag capture */
int vk_lag_capture_init(void) { return 0; }
static struct { int open; uint32_t w, h; } R;
static vk_record_draw *g_record_draw;
static uint64_t g_push_rev[2] = {1, 1}, g_driver_revision[2][6], g_record_bind_revision[6], g_record_freeze_hits, g_record_freeze_misses, g_stat_passes;
static vk_tex *g_native_sample;
static inline int feedback_cut_refresh(void) { return 0; }
struct freeze_key;
static void xlate_stage(vk_shader *sh, int stage, const struct freeze_key *key, int hit, int disabled, const void *unused) { (void)sh; (void)stage; (void)key; (void)hit; (void)disabled; (void)unused; }
static void xlate_selected(vk_shader *sh, int stage, const vk_record_descriptor *input) { (void)sh; (void)stage; (void)input; }
static void xlate_texture_view(uint64_t texture, vk_tex *object, VkImageView view) { (void)texture; (void)object; (void)view; }
static void xlate_uncacheable(vk_shader *sh, int stage, int cacheable, int unwatched) { (void)sh; (void)stage; (void)cacheable; (void)unwatched; }
/* ---------- the world's revisions (the walk moves them) ---------- */
enum { T_TIDS = 64, T_SIDS = 32 };
static uint64_t t_sub = 1, t_treg_rev = 1, t_ident_rev = 1, t_samp_rev = 1, t_urev = 1;
static uint32_t t_reg_gen[T_TIDS], t_ident_gen[T_TIDS], t_samp_gen[T_SIDS];
static int t_race;                  /* T_R7_RACE */
static uint64_t t_race_rng = 0x6a09e667f3bcc909ull, t_races;
static uint64_t t_lookups, t_samp_lookups, t_memo_hits, t_memo_misses;
static struct { uint32_t key; uint64_t treg, ident, sub; } t_memo[256];   /* a model of the texture memo, for vk_tex_memo_thread */
uint64_t vk_submit_serial(void) { return t_sub; }
uint64_t vk_treg_revision(void) { return t_treg_rev; }
uint64_t vk_record_sampler_revision(void) { return t_samp_rev; }
uint64_t vk_record_uniform_revision(void) { return t_urev; }
uint64_t vk_tex_identity_revision(void) { return t_ident_rev; }
void vk_tex_memo_thread(uint64_t out[2]) { out[0] = t_memo_hits; out[1] = t_memo_misses; }
int vk_record_uniform_unchanged(uint64_t revision, uint64_t address, uint64_t size) { (void)address; (void)size; return revision == t_urev; }
uint64_t nvn_dirty_now(void) { return 0; }
uint64_t nvn_dirty_lag_epoch(void) { return 0; }
uint64_t vk_pt_generation(void) { return 0; }
uint64_t vk_lag_copy_unwatched(void) { return 0; }
uint64_t vk_gmem_generation(void) { return 1; }
VkImage vk_tex_native_image(vk_tex *x) { (void)x; return VK_NULL_HANDLE; }
VkDescriptorSet vk_bindless_set(void) { return (VkDescriptorSet)(uintptr_t)0xb1d1; }
#define T_H(x) ((uint64_t)(x) | 1ull << 40)   /* fake handles: never 0 */
VkImageView vk_dummy_view(int target, int is_int) { return (VkImageView)(uintptr_t)T_H(0xd0000 + target * 2 + is_int); }
VkSampler vk_dummy_sampler(void) { return (VkSampler)(uintptr_t)T_H(0xd5000); }
VkBufferView vk_dummy_tbuf(void) { return (VkBufferView)(uintptr_t)T_H(0xd7000); }
void vk_tex_mark_gpu_written(vk_tex *x) { (void)x; }
static uint64_t t_view(int tid, int want) {   /* the texture registry's answer (0: nothing registered) */
    if (tid <= 0 || tid >= T_TIDS || tid % 13 == 0) return 0;   /* every 13th id resolves to nothing: a dummy */
    return T_H(t_mix(t_mix(t_mix((uint64_t)tid, (uint64_t)(want + 3)), t_reg_gen[tid]), t_ident_gen[tid]) & 0xffffffffffull);
}
VkImageView vk_tex_by_id(int tid, int *target_out, vk_tex **x_out) {
    int want = target_out ? *target_out : -1;
    t_lookups++;
    if (t_race && tid > 0 && tid < T_TIDS) {   /* another thread changes this texture's identity right now (R7.md 4.4) */
        t_race_rng ^= t_race_rng << 13; t_race_rng ^= t_race_rng >> 7; t_race_rng ^= t_race_rng << 17;
        if (!(t_race_rng % 97)) { t_ident_gen[tid]++; t_ident_rev++; t_races++; }
    }
    uint32_t key = (uint32_t)tid * 8u + (uint32_t)(want + 3); unsigned at = key % 256;
    if (t_memo[at].key == key && t_memo[at].treg == t_treg_rev && t_memo[at].ident == t_ident_rev && t_memo[at].sub == t_sub) t_memo_hits++;
    else { t_memo_misses++; t_memo[at].key = key; t_memo[at].treg = t_treg_rev; t_memo[at].ident = t_ident_rev; t_memo[at].sub = t_sub; }
    uint64_t v = t_view(tid, want);
    if (x_out) *x_out = v ? (vk_tex *)(uintptr_t)(0x7e0000 + (uint64_t)tid * 64) : NULL;
    return (VkImageView)(uintptr_t)v;
}
static VkImageView native_texture_by_id(int tid, int *want, vk_tex **object) { return vk_tex_by_id(tid, want, object); }   /* no native sampling, no feedback cut */
VkSampler vk_samp_by_id(int sid) {
    t_samp_lookups++;
    if (sid <= 0 || sid >= T_SIDS || sid % 11 == 0) return VK_NULL_HANDLE;
    return (VkSampler)(uintptr_t)T_H(t_mix(t_mix((uint64_t)sid, 0x5a), t_samp_gen[sid]) & 0xffffffffffull);
}
VkBufferView vk_tbuf_by_id_record(int tid, int writable, VkDescriptorBufferInfo *live, uint32_t *reason) {
    (void)live; (void)reason; return (VkBufferView)(uintptr_t)T_H(t_mix((uint64_t)tid, (uint64_t)writable + t_treg_rev) & 0xffffffffull);
}
/* ---------- buffers ---------- */
#define T_POOLBUF ((VkBuffer)(uintptr_t)T_H(0xb0001))
#define T_SNAPBUF ((VkBuffer)(uintptr_t)T_H(0xb0002))
#define T_GENBUF ((VkBuffer)(uintptr_t)T_H(0xb0003))
#define T_ZEROBUF ((VkBuffer)(uintptr_t)T_H(0xb0004))
enum { T_POOL_LO = 0x10000000, T_POOL_HI = 0x18000000 };
static uint64_t t_dirty[16]; static int t_ndirty;   /* the clean map's dirty addresses (a uniform revision may add one) */
static int t_clean(uint64_t a, uint64_t n) { for (int i = 0; i < t_ndirty; i++) if (t_dirty[i] >= a && t_dirty[i] < a + n) return 0; return 1; }
static int t_spans_aligned(const vk_record_spans *s, uint64_t align) { (void)s; (void)align; return 1; }
static uint64_t t_snaps_generation(void) { return 1; }
static vk_record_snaps *t_snaps_build(void) { return NULL; }
static int t_rename_on(void) { return 1; }
static void t_nv_counts(uint64_t out[6]) { memset(out, 0, 6 * sizeof *out); }
static const vk_record_c9_nv t_nv = {t_snaps_generation, t_snaps_build, t_clean, t_spans_aligned, t_rename_on, t_nv_counts};
const vk_record_c9_nv *vk_record_c9_nv_ops = &t_nv;
int vk_record_resolve(const vk_record_spans *spans, uint64_t address, uint64_t size, VkBuffer *buffer, uint64_t *offset, uint64_t *available, int hints[64]) {
    (void)spans; (void)hints;
    if (address < T_POOL_LO || address + size > T_POOL_HI) return 0;
    *buffer = T_POOLBUF; *offset = address - T_POOL_LO; *available = T_POOL_HI - address; return 1;
}
int vk_record_storage_aligned(const vk_record_spans *spans, uint64_t address) { (void)spans; return address % 64 == 0; }
int vk_lag_uniform_read(uint64_t addr, uint64_t size, VkDeviceSize align, VkDescriptorBufferInfo *out) { (void)addr; (void)size; (void)align; (void)out; return 0; }
int vk_ub_snapshot_descriptor(uint64_t address, uint64_t size, VkDescriptorBufferInfo *out) {   /* a snapshot per uniform revision */
    if (address < T_POOL_LO || address >= T_POOL_HI) return 0;
    *out = (VkDescriptorBufferInfo){T_SNAPBUF, (t_mix(address, t_urev) % 4096) * 256, size}; return 1;
}
static int ubo_desc(uint64_t addr, uint64_t size, VkDescriptorBufferInfo *out, int storage, int rw, uint64_t extent, vk_record_descriptor *record) {
    (void)rw; (void)extent; (void)record;
    if (!addr || addr < T_POOL_LO || addr >= T_POOL_HI) return 0;
    *out = (VkDescriptorBufferInfo){T_POOLBUF, addr - T_POOL_LO, size ? size : (storage ? 4096 : 65536)}; return 1;
}
void vk_ub_read_record(uint64_t addr, void *dst, size_t size) { uint64_t v = T_POOL_LO + (t_mix(addr, 7) % 0x100000) * 64; memcpy(dst, &v, size < 8 ? size : 8); }
void vk_gpu_write(uint64_t addr, uint64_t n) { (void)addr; (void)n; }
void vk_inflight_gpu_wrote(uint64_t addr, uint64_t size, int tag) { (void)addr; (void)size; (void)tag; }
void vk_inflight_note(int kind, uint64_t addr, uint64_t size, VkBuffer bound) { (void)kind; (void)addr; (void)size; (void)bound; }
int vk_gmem_map(VkDescriptorBufferInfo *out) { (void)out; return 0; }
int vk_gmem_log(VkDescriptorBufferInfo *out) { (void)out; return 0; }
static uint8_t t_transient[1 << 16]; static size_t t_transient_at;
void *vk_transient(size_t size, size_t align, VkBuffer *buf, VkDeviceSize *off) {
    size_t at = (t_transient_at + align - 1) / align * align; if (at + size > sizeof t_transient) at = 0;
    t_transient_at = at + size; *buf = T_ZEROBUF; *off = at; return t_transient + at;
}
static void zero_buffer(VkDescriptorBufferInfo *out, size_t size) { *out = (VkDescriptorBufferInfo){T_ZEROBUF, 0, size}; }
static void alpha_desc(VkDescriptorBufferInfo *out) { uint32_t bits; memcpy(&bits, &S.alpha_ref, 4); *out = (VkDescriptorBufferInfo){T_GENBUF, 0x1000 + (uint64_t)(bits % 64) * 16, 16}; }
static void push_desc(int stage, VkDescriptorBufferInfo *out) { *out = (VkDescriptorBufferInfo){T_GENBUF, 0x2000 + (t_mix(g_push_rev[stage == 5], t_sub) % 256) * 256, 256}; }
static void generated_desc(int kind, int stage, const uint32_t grid[3], VkDescriptorBufferInfo *out) {
    (void)grid;
    uint64_t rev = kind == RB_SUPPORT ? t_mix(R.w, R.h) : g_driver_revision[kind == RB_DRV2][stage];
    *out = (VkDescriptorBufferInfo){T_GENBUF, 0x10000 + (t_mix(t_mix(t_mix((uint64_t)kind, (uint64_t)stage), rev), t_sub) % 1024) * 2560, 2560};
}
static void mesh_desc(int kind, VkDescriptorBufferInfo *out) { (void)kind; zero_buffer(out, 256); }
/* ---------- the recorder (vk_record.c's contract) ---------- */
static struct { uint64_t id; vk_record_descriptor *info, *c9o; uint32_t ninfo, cap, info_mark, count, limit; int open; } t_chunk;
static uint64_t t_next_id, t_chunks, t_moves, t_stale_asked, t_verify_fails;
static int t_oracle, t_stale, t_honest, t_die;   /* T_R7_ORACLE (VERIFY bit 16), T_R7_STALE, T_R7_HONEST, T_R7_DIE */
static unsigned t_kinds = VK_C9_UBO | VK_C9_SAMP;
static vk_record_draw t_packet;
unsigned vk_record_bind_kinds(void) { return t_kinds; }
int vk_record_bind_latched(void) { return 0; }
void vk_record_c9_dummies(VkSampler sampler) { (void)sampler; }
int vk_record_enabled(void) { return 1; }
uint64_t vk_record_chunk_id(void) { return t_chunk.open ? t_chunk.id : 0; }
static uint64_t t_memo_saved, t_memo_missed;
void vk_record_memo_saved(unsigned cause) { (void)cause; t_memo_saved++; }
void vk_record_memo_miss(unsigned program, unsigned causes) { (void)program; (void)causes; t_memo_missed++; }
VkDescriptorUpdateTemplate vk_record_template(VkDescriptorSetLayout layout, const vk_record_descriptor *input, uint32_t count) {
    (void)input; (void)count; return (VkDescriptorUpdateTemplate)(uintptr_t)T_H((uint64_t)(uintptr_t)layout);
}
vk_record_descriptor *vk_record_descriptors(vk_record_draw *draw, unsigned set, VkDescriptorSetLayout layout, uint32_t count) {
    uint32_t first = t_chunk.ninfo;
    if (first + count > t_chunk.cap || !t_chunk.info) {   /* every growth moves the array (the old memory is freed) */
        uint32_t cap = (first + count) * 2 + 4;
        vk_record_descriptor *info = calloc(cap, sizeof *info), *o = calloc(cap, sizeof *o);
        if (!info || !o) abort();
        if (first) { memcpy(info, t_chunk.info, first * sizeof *info); memcpy(o, t_chunk.c9o, first * sizeof *o); }
        free(t_chunk.info); free(t_chunk.c9o); t_chunk.info = info; t_chunk.c9o = o; t_chunk.cap = cap; t_moves++;
    }
    t_chunk.ninfo += count;
    draw->sets[set].layout = layout; draw->sets[set].first = first; draw->sets[set].count = count;
    memset(t_chunk.info + first, 0, count * sizeof *t_chunk.info); memset(t_chunk.c9o + first, 0, count * sizeof *t_chunk.c9o);
    return t_chunk.info + first;
}
vk_record_descriptor *vk_record_oracle(vk_record_draw *draw, unsigned set) { return t_oracle ? t_chunk.c9o + draw->sets[set & 1].first : NULL; }
static int t_stale_now(void);   /* t_r7_walk_main.inc: the stale rule is on (T_R7_STALE, or the r7chunk fault without T_R7_HONEST) */
const vk_record_descriptor *vk_record_committed(uint64_t chunk, uint32_t first, uint32_t count) {
    if (!t_chunk.open || !t_chunk.info) return NULL;
    if (t_stale_now()) { t_stale_asked++; return count <= t_chunk.ninfo && first <= t_chunk.ninfo - count ? t_chunk.info + first : NULL; }
    if (t_chunk.id != chunk || count > t_chunk.info_mark || first > t_chunk.info_mark - count) return NULL;
    return t_chunk.info + first;
}
void vk_record_verify_fail(const char *what) {
    t_verify_fails++;
    if (t_die) { fprintf(stderr, "[rec-verify] %s: T_R7_DIE stops\n", what); abort(); }
}
static uint32_t t_audit_launch; static int t_mode_launch;
int vk_record_freeze_delta(uint32_t *audit_every) { if (audit_every) *audit_every = t_audit_launch; return t_mode_launch; }
