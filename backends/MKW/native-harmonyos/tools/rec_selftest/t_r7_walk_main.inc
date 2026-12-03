/* P8 R7 host test of the walker's side (r7_gen.py, R7.md 6.2): the lifted record_stage_impl walked over a random stream.
   One process is one run; its configuration from the environment as on the device (TOTK_VK_REC_FREEZE_DELTA,
   TOTK_VK_REC_FREEZE_DELTA_AUDIT, TOTK_VK_REC_BIND_PROFILE, TOTK_VK_REC_TEST_INJECT=r7ident|r7uniform|r7chunk) plus
   T_R7_SEED (the walk), T_R7_DRAWS, T_R7_KINDS (C9 kinds, default 3), T_R7_ORACLE=1 (VERIFY bit 16: an oracle array),
   T_R7_RACE=1, T_R7_STALE=1, T_R7_HONEST=1, T_R7_DIE=1 (t_r7_walk_pre.h).
       t_r7_walk <summary-out>
   The summary is one line per frozen stage: draw, stage, the hit, the set's first / count, a hash of the bytes of its
   descriptors (all of them, padding included), the draw's C9 bits, and a hash of what the shader's freeze-memo slot holds
   after the stage (valid, the set's first / count, C9 kinds, every stored binding value: the final review). Equal
   summaries: the walk handed the recorder the same bytes and left the memo the same. The walk draws its random numbers in
   the same order whatever R7 does (no R7 path draws any). Prints one "r7-walk:" line with the R7 counts and the [rec-r7]
   lines; built from HEAD's vk_draw.c (r7_gen.py --head, T_R7_HEAD) one "r7-walk-head:" line instead. */
static uint64_t t_rng = 0x51a7c0de2545f491ull;
static uint64_t rnd(void) { t_rng ^= t_rng << 13; t_rng ^= t_rng >> 7; t_rng ^= t_rng << 17; return t_rng; }
static uint32_t rn(uint32_t n) { return (uint32_t)(rnd() % n); }
#ifndef T_R7_HEAD
static int t_stale_now(void) { return t_stale || (R7.inject == R7I_CHUNK && !t_honest); }
#else
static int t_stale_now(void) { return t_stale; }   /* HEAD: no R7 */
#endif
enum { T_VS = 6, T_FS = 9 };
static vk_shader *t_sh[2][T_FS];
static int t_nsh[2] = {T_VS, T_FS};
static void bind_add(vk_shader *sh, uint8_t kind, VkDescriptorType dtype, int reg, int sreg, uint16_t count) {
    sh->b = realloc(sh->b, (size_t)(sh->nb + 1) * sizeof *sh->b);
    vk_bind *b = &sh->b[sh->nb]; memset(b, 0, sizeof *b);
    b->binding = (uint16_t)sh->nb; b->count = count; b->kind = kind; b->dtype = (uint8_t)dtype; b->target = (uint8_t)(reg % 3); b->reg = (int16_t)reg;
    b->sreg = (int16_t)sreg; b->off = 16; b->extent = 0;
    sh->nb++;
}
static void shaders_init(void) {
    for (int s = 0; s < 2; s++) for (int i = 0; i < t_nsh[s]; i++) {
        vk_shader *sh = calloc(1, sizeof *sh); if (!sh) abort();
        snprintf(sh->key, sizeof sh->key, "%s%02d-r7test", s ? "fs" : "vs", i);
        sh->stage = s; sh->dsl = (VkDescriptorSetLayout)(uintptr_t)T_H(0x9000 + s * 64 + i);
        bind_add(sh, RB_CBUF, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 0, -1, 1);
        if (!s) {   /* vertex: uniforms, often a driver bank, sometimes storage and a texture */
            bind_add(sh, RB_CBUF, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, -1, 1);
            if (i % 2) bind_add(sh, RB_DRV0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, -1, -1, 1);
            if (i % 3 == 1) bind_add(sh, RB_SBUF, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 0, -1, 1);
            if (i % 2 == 0) bind_add(sh, RB_TEX, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 + i, -1, 1);
            if (i == 4) bind_add(sh, RB_PUSH, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, -1, -1, 1);
        } else if (i == 8) {   /* a fragment shader without any texture or sampler: never tries */
            bind_add(sh, RB_SUPPORT, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, -1, -1, 1);
            bind_add(sh, RB_CBUF, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2, -1, 1);
        } else {   /* fragment: uniforms, generated blocks, combined arrays, sampled images, samplers, storage pointers */
            if (i % 2) bind_add(sh, RB_SUPPORT, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, -1, -1, 1);
            bind_add(sh, RB_TEX, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 + i, i % 3 ? -1 : 3, (uint16_t)(1 + i % 3));
            bind_add(sh, RB_TEX, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 10 + i, -1, 1);
            bind_add(sh, RB_SAMP, VK_DESCRIPTOR_TYPE_SAMPLER, 20 + i % 4, i % 4 == 3 ? -2 : -1, 1);
            if (i % 3 == 2) bind_add(sh, RB_TEXSAMP, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 30 + i, -1, 1);
            if (i % 4 == 1) bind_add(sh, RB_SBUF_UBO, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, -1, 1);
            if (i == 5) bind_add(sh, RB_ALPHA, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, -1, -1, 1);
            if (i == 6) bind_add(sh, RB_DRV2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, -1, -1, 1);
            bind_add(sh, RB_CBUF, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, -1, 1);
        }
        t_sh[s][i] = sh;
    }
}
static uint64_t tex_handle(void) { return (uint64_t)(1 + rn(T_TIDS - 1)) | (uint64_t)(1 + rn(T_SIDS - 1)) << 20; }
static uint64_t ubo_address(void) {
    uint32_t r = rn(100);
    if (r < 85) return T_POOL_LO + (uint64_t)rn(0x40000) * 256;   /* aligned: C9 may defer it */
    if (r < 93) return T_POOL_LO + (uint64_t)rn(0x40000) * 256 + 64;   /* unaligned: the walker's own */
    if (r < 97) return 0;
    return 0x70000000ull + (uint64_t)rn(1024) * 256;   /* outside the pools */
}
static void world_init(void) {
    for (int st = 0; st < 2; st++) {
        for (int r = 0; r < 16; r++) { S.ubo[st][r] = (p_bind_buf){0}; S.ubo[st][r].addr = ubo_address(); S.ubo[st][r].size = 256 * (1 + rn(16));
                                       S.ssbo[st][r].addr = T_POOL_LO + (uint64_t)rn(0x40000) * 64; S.ssbo[st][r].size = 4096; }
        for (int r = 0; r < 128; r++) { S.tex[st][r] = tex_handle(); S.samp[st][r] = (uint64_t)(1 + rn(T_SIDS - 1)) << 20; }
    }
    S.alpha_ref = 0.5f;
}
/* the summary */
static FILE *t_out; static uint64_t t_digest = 0x8a5cd789635d2dffull, t_stages, t_draws, t_aborts;
static void stage_line(vk_shader *sh, uint64_t draw, int stage, uint32_t set, int hit) {
    const __typeof__(g_record_draw->sets[0]) *s = &g_record_draw->sets[set];
    uint64_t h = 0xcbf29ce484222325ull, mh = 0xcbf29ce484222325ull;
    const uint8_t *p = s->count ? (const uint8_t *)(t_chunk.info + s->first) : NULL;
    for (size_t i = 0; p && i < (size_t)s->count * sizeof(vk_record_descriptor); i++) h = (h ^ p[i]) * 0x100000001b3ull;
    const __typeof__(g_freeze_memo[0]) *m = &g_freeze_memo[((uintptr_t)sh >> 4) % 128];   /* record_stage_impl's slot */
    if (m->valid && m->key.shader == sh) {
        uint64_t w[3] = {m->set.first, m->set.count, m->c9};
        for (size_t i = 0; i < sizeof w; i++) mh = (mh ^ ((const uint8_t *)w)[i]) * 0x100000001b3ull;
        for (size_t i = 0; i < (size_t)sh->nb * sizeof *m->bindings; i++) mh = (mh ^ ((const uint8_t *)m->bindings)[i]) * 0x100000001b3ull;
    }
    fprintf(t_out, "draw %llu stage %d hit %d first %u count %u bytes %016llx c9 %u memo %016llx\n", (unsigned long long)draw, stage, hit, s->first, s->count,
            (unsigned long long)h, g_record_draw->c9, (unsigned long long)mh);
    t_digest = t_mix(t_mix(t_mix(t_digest, h), (uint64_t)s->first << 32 | s->count), mh); t_stages++;
}
int main(int argc, char **argv) {
    if (argc != 2) { fprintf(stderr, "usage: %s <summary-out>\n", argv[0]); return 2; }
    const char *e;
    if ((e = getenv("T_R7_SEED"))) t_rng = strtoull(e, NULL, 0) | 1;
    uint32_t draws = (e = getenv("T_R7_DRAWS")) ? (uint32_t)atoi(e) : 60000;
    t_kinds = (e = getenv("T_R7_KINDS")) ? (unsigned)atoi(e) & 3 : VK_C9_UBO | VK_C9_SAMP;
    t_oracle = (e = getenv("T_R7_ORACLE")) && atoi(e); t_race = (e = getenv("T_R7_RACE")) && atoi(e);
    t_stale = (e = getenv("T_R7_STALE")) && atoi(e); t_honest = (e = getenv("T_R7_HONEST")) && atoi(e); t_die = (e = getenv("T_R7_DIE")) && atoi(e);
    if ((e = getenv("TOTK_VK_REC_FREEZE_DELTA")) && *e) { int n = atoi(e); t_mode_launch = n == 1 || n == 2 ? n : 0; }   /* as vk_record.c p8_init */
    if ((e = getenv("TOTK_VK_REC_FREEZE_DELTA_AUDIT")) && *e) { long n = atol(e); t_audit_launch = n <= 0 ? 0 : n > 65536 ? 65536 : (uint32_t)n; }
    V.props.limits.minUniformBufferOffsetAlignment = 256; V.props.limits.maxUniformBufferRange = 65536;
    V.props.limits.minStorageBufferOffsetAlignment = 64; V.props.limits.maxStorageBufferRange = 1u << 27;
    t_out = fopen(argv[1], "w"); if (!t_out) { perror(argv[1]); return 2; }
    shaders_init(); world_init();
    R.open = 1; R.w = 1280; R.h = 720;
    if (!c9_spec()) { fprintf(stderr, "C9 off (T_R7_KINDS=0): R7 has nothing to work behind\n"); return 2; }
    uint64_t span_gen = 1; int cur[2] = {0, 0};
    for (uint32_t n = 1; n <= draws; n++) {
        g_present_n = n / 8;   /* C9-0's counting frames come round */
        uint32_t r = rn(1000);
        if (r < 20) { t_sub++; t_chunk.open = 0; }                                               /* the next seal serial: a new chunk too */
        else if (r < 50) { static const uint32_t w[3] = {1280, 640, 320}; uint32_t k = rn(3); R.w = w[k]; R.h = w[k] * 9 / 16; g_stat_passes++; t_chunk.open = 0; }
        else if (r < 70) { int t = 1 + (int)rn(T_TIDS - 1); t_reg_gen[t]++; t_treg_rev++; }       /* a registration */
        else if (r < 100) {   /* an identity change of a texture the fragment stage binds (the registry stays) */
            int t = (int)(S.tex[1][1 + cur[1] + rn(30)] & 0xfffff); if (t > 0 && t < T_TIDS) { t_ident_gen[t]++; t_ident_rev++; }
        } else if (r < 110) { int sid = 1 + (int)rn(T_SIDS - 1); t_samp_gen[sid]++; t_samp_rev++; }
        else if (r < 170) {   /* a uniform revision; sometimes a bound address becomes dirty (an inline update) */
            t_urev++;
            if (rn(3) == 0) { if (t_ndirty < 16) t_dirty[t_ndirty++] = S.ubo[rn(2)][rn(3)].addr; }
            else if (t_ndirty && rn(2)) { uint32_t k = rn((uint32_t)t_ndirty); t_ndirty--; t_dirty[k] = t_dirty[t_ndirty]; }
        } else if (r < 190) { int st = (int)rn(2); g_driver_revision[rn(2)][st]++; g_record_bind_revision[st]++; }
        else if (r < 200) { g_push_rev[0]++; }
        else if (r < 210) span_gen++;
        vk_inflight_on = r >= 210 && r < 218;   /* the C9 gate closed for this draw (an in-flight sampled frame) */
        for (int st = 0; st < 2; st++) {   /* the draw's bindings: most draws move a uniform, some a texture or a sampler */
            if (rn(10) < 3) cur[st] = (int)rn((uint32_t)t_nsh[st]);
            if (rn(10) < 7) { S.ubo[st][rn(2)].addr = ubo_address(); g_record_bind_revision[st]++; }
            if (st && rn(10) < 3) { S.ubo[st][1].addr = ubo_address(); g_record_bind_revision[st]++; }
            if (rn(100) < 15) { S.tex[st][1 + cur[st] + rn(30)] = tex_handle(); g_record_bind_revision[st]++; }
            if (rn(100) < 5) { S.samp[st][rn(32)] = (uint64_t)(1 + rn(T_SIDS - 1)) << 20; g_record_bind_revision[st]++; }
            if (rn(100) < 5) g_record_bind_revision[st]++;   /* a hook that changed nothing */
            if (rn(100) < 3) { S.ssbo[st][rn(2)].addr = T_POOL_LO + (uint64_t)rn(0x40000) * 64; g_record_bind_revision[st]++; }
            if (st && rn(100) < 2) { S.alpha_ref = (float)rn(64) / 64; g_record_bind_revision[1]++; }
        }
        if (!t_chunk.open) { t_chunk.open = 1; t_chunk.id = ++t_next_id; t_chunk.ninfo = 0; t_chunk.count = 0; t_chunk.limit = 1 + rn(64); t_chunks++; }
        t_chunk.info_mark = t_chunk.ninfo;
        memset(&t_packet, 0, sizeof t_packet);
        t_packet.spans = (const vk_record_spans *)(uintptr_t)(0x5000 + span_gen * 16); t_packet.snaps = (const struct vk_record_snaps *)(uintptr_t)0x5a5a;
        g_record_draw = &t_packet;
        for (int st = 0; st < 2; st++) {
            int hit = record_stage_impl(t_sh[st][cur[st]], st, (uint32_t)st, 2);
            stage_line(t_sh[st][cur[st]], n, st, (uint32_t)st, hit);
        }
        t_draws++;
        vk_inflight_on = 0;
        if (!rn(50)) { t_chunk.ninfo = t_chunk.info_mark; t_chunk.id = ++t_next_id; t_aborts++; continue; }   /* vk_record_draw_abort */
        if (++t_chunk.count == t_chunk.limit) t_chunk.open = 0;   /* dispatched */
    }
    fclose(t_out);
#ifdef T_R7_HEAD
    printf("r7-walk-head: kinds %u, draws %llu stages %llu (freeze hits %llu misses %llu), chunks %llu, moves %llu, aborts %llu; digest %016llx\n", t_kinds,
           (unsigned long long)t_draws, (unsigned long long)t_stages, (unsigned long long)g_record_freeze_hits, (unsigned long long)g_record_freeze_misses,
           (unsigned long long)t_chunks, (unsigned long long)t_moves, (unsigned long long)t_aborts, (unsigned long long)t_digest);
    fflush(stdout);
    vk_draw_c9_report(300);
    return 0;
#else
    uint64_t c[R7N_N] = {0}; for (int s = 0; s < 2; s++) for (int k = 0; k < R7N_N; k++) c[k] += R7.n[s][k];
    printf("r7-walk: mode %d kinds %u, draws %llu stages %llu (freeze hits %llu misses %llu), chunks %llu, moves %llu, aborts %llu, races %llu; "
           "considered %llu, other %llu, bare %llu, tried %llu (chunk %llu, key %llu, identity %llu, wide %llu, nothing %llu, gone %llu), taken %llu; "
           "copied %llu (texture %llu, combined %llu, sampler %llu), compared %llu (texture %llu, combined %llu, sampler %llu; memo hit %llu miss %llu none %llu); "
           "redone uniform %llu changed %llu other %llu; compared stages %llu, audited %llu, mismatched %llu, raced %llu, moved %llu; "
           "verify fails %llu, stale asks %llu; digest %016llx\n",
           R7.mode, t_kinds, (unsigned long long)t_draws, (unsigned long long)t_stages, (unsigned long long)g_record_freeze_hits,
           (unsigned long long)g_record_freeze_misses, (unsigned long long)t_chunks, (unsigned long long)t_moves, (unsigned long long)t_aborts,
           (unsigned long long)t_races, (unsigned long long)c[R7N_CONSIDERED], (unsigned long long)c[R7N_OTHER], (unsigned long long)c[R7N_BARE],
           (unsigned long long)c[R7N_TRIED], (unsigned long long)c[R7N_CHUNK], (unsigned long long)c[R7N_KEY], (unsigned long long)c[R7N_IDENT],
           (unsigned long long)c[R7N_WIDE], (unsigned long long)c[R7N_NOTHING], (unsigned long long)c[R7N_GONE], (unsigned long long)c[R7N_TAKEN],
           (unsigned long long)(c[R7N_COPIED_TEX] + c[R7N_COPIED_COMB] + c[R7N_COPIED_SAMP]), (unsigned long long)c[R7N_COPIED_TEX],
           (unsigned long long)c[R7N_COPIED_COMB], (unsigned long long)c[R7N_COPIED_SAMP],
           (unsigned long long)(c[R7N_WOULD_TEX] + c[R7N_WOULD_COMB] + c[R7N_WOULD_SAMP]), (unsigned long long)c[R7N_WOULD_TEX],
           (unsigned long long)c[R7N_WOULD_COMB], (unsigned long long)c[R7N_WOULD_SAMP], (unsigned long long)c[R7N_MEMO_HIT],
           (unsigned long long)c[R7N_MEMO_MISS], (unsigned long long)c[R7N_MEMO_NONE], (unsigned long long)c[R7N_REDO_U],
           (unsigned long long)c[R7N_REDO_CHANGED], (unsigned long long)c[R7N_REDO_OTHER], (unsigned long long)c[R7N_CMP_STAGES],
           (unsigned long long)c[R7N_AUDITED], (unsigned long long)c[R7N_MISMATCH], (unsigned long long)c[R7N_RACED], (unsigned long long)c[R7N_MOVED],
           (unsigned long long)t_verify_fails, (unsigned long long)t_stale_asked, (unsigned long long)t_digest);
    printf("r7-walk-lookups: textures %llu samplers %llu\n", (unsigned long long)t_lookups, (unsigned long long)t_samp_lookups);
    fflush(stdout);
    if (R7.mode) vk_r7_report(300);
    vk_draw_c9_report(300);
    return 0;
#endif
}
