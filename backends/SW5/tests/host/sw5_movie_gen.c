/* Test clips for Samurai Warriors 5's movie test (tests/host/run_sw5_movie.py; docs/DESIGN-SW5.md section 10 P2), made
   here from synthetic pictures and sound with libvpx's VP9 encoder and libvorbisenc (the libraries behind vpxenc and
   oggenc; tests/host/sw5_movie_libs.sh builds them): no game content. Written as the packets a WebM demuxer hands a
   movie::Decoder: raw VP9 frames (an invisible alt-ref frame travels in a superframe with the next shown one, as the
   encoder emits it), and raw Vorbis packets with the identification / comment / setup headers apart (csd-0, the
   comment, csd-1). For each Vorbis clip libvorbis' own decoder writes the reference: each packet's PCM16, decoded with no
   granule trimming (granulepos -1), so its lengths are the specification's split (the first packet none, then (previous
   blocksize + this blocksize) / 4 per channel), converted to 16 bits as nxnative's md_vorbis converts (x 32767, clamped,
   truncated).
   Files (<out>/<name>.pkt): "SW5P", version 1, kind (1 VP9, 2 Vorbis), width, height, channels, rate (u32 each), the
   header count and each header (u32 length, bytes), the packet count and each packet (u32 length, i64 time in us, u32
   flags: 1 key frame, 2 holds more than one frame (a superframe)), bytes). <name>.ref (Vorbis): the packet count, then
   per packet u32 values and int16 values. <out>/clips.json: what each clip holds (counts, blocksizes, window changes).
   usage: sw5_movie_gen <out folder> */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <vpx/vpx_encoder.h>
#include <vpx/vp8cx.h>
#include <vorbis/vorbisenc.h>
#include <vorbis/codec.h>

static const char *g_out;
static FILE *g_json;
static int g_first = 1;

static void die(const char *m) { fprintf(stderr, "sw5_movie_gen: %s\n", m); exit(1); }
static void w32(FILE *f, uint32_t v) { if (fwrite(&v, 4, 1, f) != 1) die("write"); }
static void w64(FILE *f, int64_t v) { if (fwrite(&v, 8, 1, f) != 1) die("write"); }
static void wbytes(FILE *f, const void *p, size_t n) { if (n && fwrite(p, 1, n, f) != n) die("write"); }
static FILE *open_out(const char *name, const char *ext) {
    char path[1024]; snprintf(path, sizeof path, "%s/%s.%s", g_out, name, ext);
    FILE *f = fopen(path, "wb"); if (!f) die(path);
    return f;
}
static uint32_t g_rand = 12345;
static uint32_t rnd(void) { g_rand = g_rand * 1103515245u + 12345u; return g_rand >> 8; }

/* ---------- VP9 ---------- */
typedef struct { uint8_t *p; size_t n; int64_t pts; uint32_t flags; } pkt_t;
/* frame t: a moving gradient, a moving box and a little noise, the same in both passes */
static void vp9_picture(vpx_image_t *img, int t, int w, int h, int full) {
    int ylo = full ? 0 : 16, yhi = full ? 255 : 235, clo = full ? 0 : 16, chi = full ? 255 : 240;
    g_rand = 7919u * (uint32_t)t + 1u;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        int v = (x * 255 / (w > 1 ? w - 1 : 1) + y + t * 5) & 255;
        if (x > (t * 4) % w && x < (t * 4) % w + w / 5 && y > h / 3 && y < h / 3 + h / 4) v = 255 - v;
        v = ylo + v * (yhi - ylo) / 255 + (int)(rnd() % 5) - 2;
        img->planes[0][y * img->stride[0] + x] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
    }
    for (int y = 0; y < (h + 1) / 2; y++) for (int x = 0; x < (w + 1) / 2; x++) {
        int u = (x * 2 * 255 / (w > 1 ? w : 1) + t * 3) & 255, v = (y * 2 * 255 / (h > 1 ? h : 1) + 255 - t * 7) & 255;
        img->planes[1][y * img->stride[1] + x] = (uint8_t)(clo + u * (chi - clo) / 255);
        img->planes[2][y * img->stride[2] + x] = (uint8_t)(clo + v * (chi - clo) / 255);
    }
}
/* lag > 0: two passes with automatic alt-ref frames, as a movie encoder works; the invisible alt-ref frame travels in a
   superframe with the next shown frame (libvpx's VP9 interface packs them) */
static void vp9_clip(const char *name, int w, int h, int frames, int lag, vpx_color_space_t cs, vpx_color_range_t range, int kf) {
    int full = range == VPX_CR_FULL_RANGE, passes = lag > 0 ? 2 : 1;
    uint8_t *stats = NULL; size_t stats_n = 0;
    pkt_t *pk = calloc((size_t)frames * 2 + 16, sizeof *pk); int np = 0, keys = 0, supers = 0;
    vpx_image_t img; if (!vpx_img_alloc(&img, VPX_IMG_FMT_I420, (unsigned)w, (unsigned)h, 16)) die("image");
    for (int pass = 0; pass < passes; pass++) {
        vpx_codec_enc_cfg_t cfg;
        if (vpx_codec_enc_config_default(vpx_codec_vp9_cx(), &cfg, 0)) die("VP9 encoder defaults");
        cfg.g_w = (unsigned)w; cfg.g_h = (unsigned)h; cfg.g_timebase.num = 1; cfg.g_timebase.den = 30;
        cfg.rc_target_bitrate = (unsigned)(w * h / 200 + 100); cfg.g_lag_in_frames = (unsigned)lag; cfg.kf_max_dist = (unsigned)kf; cfg.kf_min_dist = 0;
        cfg.g_threads = 1; cfg.rc_end_usage = VPX_VBR; cfg.g_error_resilient = 0;
        cfg.g_pass = passes == 1 ? VPX_RC_ONE_PASS : pass == 0 ? VPX_RC_FIRST_PASS : VPX_RC_LAST_PASS;
        if (pass == 1) { cfg.rc_twopass_stats_in.buf = stats; cfg.rc_twopass_stats_in.sz = stats_n; }
        vpx_codec_ctx_t c;
        if (vpx_codec_enc_init(&c, vpx_codec_vp9_cx(), &cfg, 0)) die("VP9 encoder init");
        vpx_codec_control(&c, VP8E_SET_CPUUSED, 4);
        vpx_codec_control(&c, VP8E_SET_ENABLEAUTOALTREF, lag > 0 ? 1 : 0);
        vpx_codec_control(&c, VP9E_SET_COLOR_SPACE, (int)cs);
        vpx_codec_control(&c, VP9E_SET_COLOR_RANGE, (int)range);
        for (int t = 0; t <= frames; t++) {
            vpx_image_t *in = NULL;
            if (t < frames) { vp9_picture(&img, t, w, h, full); in = &img; }
            for (int again = 0; again < (in ? 1 : 64); again++) {   /* at the end: flush until nothing more comes */
                if (vpx_codec_encode(&c, in, t, 1, 0, VPX_DL_GOOD_QUALITY)) die("VP9 encode");
                const vpx_codec_cx_pkt_t *p; vpx_codec_iter_t it = NULL; int got = 0;
                while ((p = vpx_codec_get_cx_data(&c, &it))) {
                    got = 1;
                    if (p->kind == VPX_CODEC_STATS_PKT) {
                        stats = realloc(stats, stats_n + p->data.twopass_stats.sz);
                        memcpy(stats + stats_n, p->data.twopass_stats.buf, p->data.twopass_stats.sz); stats_n += p->data.twopass_stats.sz;
                        continue;
                    }
                    if (p->kind != VPX_CODEC_CX_FRAME_PKT || pass + 1 < passes) continue;
                    const uint8_t *b = p->data.frame.buf; size_t n = p->data.frame.sz;
                    if (p->data.frame.flags & VPX_FRAME_IS_INVISIBLE) die("VP9: an invisible frame on its own (expected in a superframe)");
                    pk[np].p = malloc(n); memcpy(pk[np].p, b, n); pk[np].n = n;
                    pk[np].pts = (int64_t)p->data.frame.pts * 1000000 / 30;
                    pk[np].flags = (p->data.frame.flags & VPX_FRAME_IS_KEY ? 1u : 0u) | ((b[n - 1] & 0xe0) == 0xc0 ? 2u : 0u);
                    keys += (pk[np].flags & 1) != 0; supers += (pk[np].flags & 2) != 0; np++;
                }
                if (!in && !got) break;
            }
        }
        vpx_codec_destroy(&c);
    }
    vpx_img_free(&img); free(stats);
    if (np != frames) die("VP9: packet count differs from the frame count");
    FILE *f = open_out(name, "pkt");
    fwrite("SW5P", 1, 4, f); w32(f, 1); w32(f, 1); w32(f, (uint32_t)w); w32(f, (uint32_t)h); w32(f, 0); w32(f, 0); w32(f, 0);
    w32(f, (uint32_t)np);
    for (int i = 0; i < np; i++) { w32(f, (uint32_t)pk[i].n); w64(f, pk[i].pts); w32(f, pk[i].flags); wbytes(f, pk[i].p, pk[i].n); free(pk[i].p); }
    fclose(f); free(pk);
    fprintf(g_json, "%s\n  \"%s\": {\"kind\": \"vp9\", \"width\": %d, \"height\": %d, \"packets\": %d, \"key_frames\": %d, \"superframes\": %d, \"color_space\": %d, \"full_range\": %d, \"passes\": %d}",
            g_first ? "" : ",", name, w, h, np, keys, supers, (int)cs, full, passes);
    g_first = 0;
}

/* ---------- Vorbis ---------- */
static void vorbis_clip(const char *name, int ch, int rate, double seconds, float quality) {
    vorbis_info vi; vorbis_info_init(&vi);
    if (vorbis_encode_init_vbr(&vi, ch, rate, quality)) die("vorbis_encode_init_vbr");
    vorbis_comment vc; vorbis_comment_init(&vc); vorbis_comment_add_tag(&vc, "ENCODER", "sw5_movie_gen");
    vorbis_dsp_state vd; vorbis_analysis_init(&vd, &vi);
    vorbis_block vb; vorbis_block_init(&vd, &vb);
    ogg_packet hd[3];
    vorbis_analysis_headerout(&vd, &vc, &hd[0], &hd[1], &hd[2]);
    uint8_t *hcopy[3]; long hn[3];
    for (int k = 0; k < 3; k++) { hn[k] = hd[k].bytes; hcopy[k] = malloc((size_t)hn[k]); memcpy(hcopy[k], hd[k].packet, (size_t)hn[k]); }
    int cap = 4096, np = 0; uint8_t **pk = calloc((size_t)cap, sizeof *pk); long *pn = calloc((size_t)cap, sizeof *pn); int64_t *pts = calloc((size_t)cap, sizeof *pts);
    long total = (long)(seconds * rate), done = 0; int64_t last_gran = 0;
    const int chunk = 1024;
    for (;;) {
        if (done < total) {
            int n = (int)(total - done < chunk ? total - done : chunk);
            float **buf = vorbis_analysis_buffer(&vd, n);
            for (int i = 0; i < n; i++) {
                long s = done + i; double t = (double)s / rate;
                double tone = 0.03 * sin(2 * M_PI * 440.0 * t), click = 0;
                long ph = s % (rate / 4);   /* a sharp click every quarter second: the encoder's short windows */
                if (ph < rate / 400) click = 0.8 * ((rnd() % 2001) / 1000.0 - 1.0) * exp(-(double)ph / (rate / 2000.0 + 1));
                for (int c = 0; c < ch; c++) buf[c][i] = (float)(tone * (1 + 0.2 * c) + click * (c % 2 ? -1 : 1));
            }
            vorbis_analysis_wrote(&vd, n); done += n;
        } else vorbis_analysis_wrote(&vd, 0);
        int any = 0;
        while (vorbis_analysis_blockout(&vd, &vb) == 1) {
            vorbis_analysis(&vb, NULL); vorbis_bitrate_addblock(&vb);
            ogg_packet op;
            while (vorbis_bitrate_flushpacket(&vd, &op)) {
                if (np == cap) die("too many Vorbis packets");
                pk[np] = malloc((size_t)op.bytes); memcpy(pk[np], op.packet, (size_t)op.bytes); pn[np] = op.bytes;
                pts[np] = last_gran * 1000000 / rate; last_gran = op.granulepos > 0 ? op.granulepos : last_gran;
                np++; any = 1;
                if (op.e_o_s) goto encoded;
            }
        }
        if (done >= total && !any) break;
    }
encoded:;
    /* the blocksizes of the packets, from the setup header's modes as a decoder reads them */
    vorbis_info di; vorbis_comment dc; vorbis_info_init(&di); vorbis_comment_init(&dc);
    for (int k = 0; k < 3; k++) {
        ogg_packet op = {hcopy[k], hn[k], k == 0, 0, 0, k};
        if (vorbis_synthesis_headerin(&di, &dc, &op)) die("vorbis_synthesis_headerin");
    }
    /* each packet's blocksize, as libvorbis reads it from the packet's mode (vorbis_packet_blocksize) */
    long bs0 = vorbis_info_blocksize(&di, 0), bs1 = vorbis_info_blocksize(&di, 1);
    int longs = 0, shorts = 0, changes = 0; long prevbs = 0;
    for (int i = 0; i < np; i++) {
        ogg_packet op = {pk[i], pn[i], 0, 0, -1, i + 3};
        long bs = vorbis_packet_blocksize(&di, &op);
        if (bs == bs0) shorts++; else if (bs == bs1) longs++;
        if (prevbs && bs != prevbs) changes++;
        prevbs = bs;
    }
    /* the reference: libvorbis' decoder, packet by packet, without granule trimming */
    vorbis_dsp_state sd; vorbis_block sb;
    if (vorbis_synthesis_init(&sd, &di)) die("vorbis_synthesis_init");
    vorbis_block_init(&sd, &sb);
    FILE *r = open_out(name, "ref");
    w32(r, (uint32_t)np);
    long ref_total = 0;
    for (int i = 0; i < np; i++) {
        ogg_packet op = {pk[i], pn[i], 0, 0, -1, i + 3};
        if (vorbis_synthesis(&sb, &op) == 0) vorbis_synthesis_blockin(&sd, &sb);
        float **pcm; int n = vorbis_synthesis_pcmout(&sd, &pcm);
        if (n < 0) n = 0;
        w32(r, (uint32_t)(n * ch));
        for (int s = 0; s < n; s++) for (int c = 0; c < ch; c++) {
            float v = pcm[c][s] * 32767.0f; int16_t o = (int16_t)(v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : v);
            if (fwrite(&o, 2, 1, r) != 1) die("write");
        }
        vorbis_synthesis_read(&sd, n); ref_total += n;
    }
    fclose(r);
    FILE *f = open_out(name, "pkt");
    fwrite("SW5P", 1, 4, f); w32(f, 1); w32(f, 2); w32(f, 0); w32(f, 0); w32(f, (uint32_t)ch); w32(f, (uint32_t)rate);
    w32(f, 3); for (int k = 0; k < 3; k++) { w32(f, (uint32_t)hn[k]); wbytes(f, hcopy[k], (size_t)hn[k]); }
    w32(f, (uint32_t)np);
    for (int i = 0; i < np; i++) { w32(f, (uint32_t)pn[i]); w64(f, pts[i]); w32(f, 0); wbytes(f, pk[i], (size_t)pn[i]); free(pk[i]); }
    fclose(f);
    fprintf(g_json, "%s\n  \"%s\": {\"kind\": \"vorbis\", \"channels\": %d, \"rate\": %d, \"packets\": %d, \"blocksizes\": [%ld, %ld], \"short\": %d, \"long\": %d, "
            "\"window_changes\": %d, \"reference_samples\": %ld, \"headers\": [%ld, %ld, %ld]}",
            g_first ? "" : ",", name, ch, rate, np, bs0, bs1, shorts, longs, changes, ref_total, hn[0], hn[1], hn[2]);
    g_first = 0;
    vorbis_block_clear(&sb); vorbis_dsp_clear(&sd); vorbis_info_clear(&di); vorbis_comment_clear(&dc);
    vorbis_block_clear(&vb); vorbis_dsp_clear(&vd); vorbis_comment_clear(&vc); vorbis_info_clear(&vi);
    for (int k = 0; k < 3; k++) free(hcopy[k]);
    free(pk); free(pn); free(pts);
}

int main(int argc, char **argv) {
    if (argc != 2) die("usage: sw5_movie_gen <out folder>");
    g_out = argv[1];
    char path[1024]; snprintf(path, sizeof path, "%s/clips.json", g_out);
    g_json = fopen(path, "w"); if (!g_json) die(path);
    fprintf(g_json, "{");
    /* a: alt-ref frames in superframes, BT.709 limited range; b: odd size, BT.601 full range, no lag; c: 1280x720 with the
       colour space undeclared (BT.709 from 720 lines up); vorbis_st: stereo 48 kHz with clicks (window changes);
       vorbis_51: six channels (type-2 residues over every channel: stb_vorbis' local fix) */
    vp9_clip("vp9_a", 320, 240, 72, 16, VPX_CS_BT_709, VPX_CR_STUDIO_RANGE, 30);
    vp9_clip("vp9_b", 178, 100, 40, 0, VPX_CS_BT_601, VPX_CR_FULL_RANGE, 10);
    vp9_clip("vp9_c", 1280, 720, 8, 0, VPX_CS_UNKNOWN, VPX_CR_STUDIO_RANGE, 4);
    vorbis_clip("vorbis_st", 2, 48000, 4.0, 0.3f);
    vorbis_clip("vorbis_51", 6, 48000, 1.5, 0.2f);
    fprintf(g_json, "\n}\n");
    fclose(g_json);
    printf("sw5_movie_gen: clips in %s\n", g_out);
    return 0;
}
