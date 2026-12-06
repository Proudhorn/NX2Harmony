/* Samurai Warriors 5's movie::Decoder backends and native-texture output (docs/DESIGN-SW5.md S11, 5.11; section 10 P2).
   ksa_movie.c is the protocol layer (nxnative's rules: slots, events, end of stream, Flush); this file is included by it
   inside its TOTK_GAME_SW5 branch, after its Dec / Slot / Backend and the stub, before the backend choice. On its own the
   file is empty (KSA_MOVIE_BACKENDS is ksa_movie.c's): build_ohos.py does not compile it, and oot_same.py's unit of it
   preprocesses to nothing for every game.
   SW5 1.03's 72 movies are WebM with VP9 video and Vorbis sound (their codec IDs, docs/review/p0-nxnative-ktgl.md:67).
   subsdk1's movie::Extractor demuxes them natively and hands the decoders raw VP9 frames and raw Vorbis packets, the
   Vorbis identification and setup headers in Configure's csd-0 / csd-1 as with Android's MediaCodec [inferred: what
   subsdk1 puts in the packets and csd was not read; sw5_log_packet logs the first three packets of each kind and
   ksa_movie.c md_log_keys Configure's keys, for the first run to confirm].
   - BE_VPX: VP9 with libvpx v1.15.0 (VP9 decoder only, native-harmonyos/build_vpx_ohos.sh; build_ohos.py links it for
     every game), on the decoder's pump thread (ksa_movie.c gives SW5's a 1 MiB stack), row multithreading on, 4 threads
     with 8 processors or more, else 2 (nxnative dm/host/hle_movie.c:240, 276-302; TOTK runtime/movie_host.c:312-313).
     The pump decodes a packet when it sends it; the last picture it shows becomes the packet's output: I420 -> tight
     NV12 (mode 1, output format 4) or RGBA (mode 2, output format 3), nxnative's md_nv12 / md_rgba (hle_movie.c:241-274,
     hle_movie_yuv.h; written in C here, nxnative's NEON UV interleave makes the same bytes). A packet that shows no
     picture has no output; a picture that is not I420 gives a black one (the player's timeline goes on). The picture
     size: Configure's MediaData, else the first key frame's header (sw5_vp9_size, hle_movie.c:208-225).
   - BE_VORBIS: Vorbis with stb_vorbis 1.22 (third_party/stb_vorbis: nxnative's copy, with its type-2 residue fix), on
     the calling guest thread as every audio decoder here (ksa_movie.c md_kick). Each raw packet goes in as an Ogg page
     of its own, after the identification header, a comment header made up here and the setup header (md_vorbis,
     hle_movie.c:303-373). nxnative's two corrections from Super Smash Bros. Ultimate (docs/reference/movies.md:262-277):
     (1) window changes: stb_vorbis ends a packet's samples at its window's right_start, which depends on the next
     window, not at the window's centre (blocksizes 256 / 2048: 1,472 and 128 samples instead of 1,024 and 576 around a
     change), so the decoded samples are kept and each packet leaves with (previous blocksize + its blocksize) / 4 of
     them, the specification's split; the rest goes with the next packet, and what is still kept after the last packet
     lies past the centre of its window and is dropped; (2) a Flush closes the decoder and the next packet opens it again
     from the headers: stb_vorbis_flush_pushdata put it into its page search, after which the one-page-per-packet feed
     never gave a sample again (Smash's opening movie silent for good after a Flush). stb_vorbis also calls it itself on a
     packet it cannot decode; the same reopening follows at the next packet (an addition to nxnative's, which would stay
     silent). Without headers the decoder is not replaced by the stub (whose 1,024 samples a packet would run the
     player's sound clock wrong): each packet tries the headers again (a Configure that brings them is used from the next
     packet on, as nxnative's md_vorbis retries), and until then gives an empty output with its time (nxnative gives
     none). SW5_MOVIE_BACKEND=stub: silence of exactly the length a decode gives (the split below, from the headers'
     blocksizes and modes), nothing decoded; empty outputs when the headers cannot be read.
   - Mode 2, the native-texture mode (main imports movie::Buffer::SetNvnDev / SetNvnSync, docs/review/p0-mac-aoc.md:215):
     the client Buffer's data pointer is its NVNtexture object (capacity 8). GetOutputBuffer writes the slot's RGBA
     picture into level 0 of that texture as WriteTexels does (hle_nvn.c nvn_host_write_texture), with red and blue
     swapped for a BGRA8 / BGRX8 texture, and the Buffer's sync object (movie::Buffer::GetNvnSync) counts as done
     (nvn_host_signal_sync): the SDK's consumer draws on the GPU and signals the sync, the host has finished on the CPU
     (nxnative md_out_tex, hle_movie.c:830-881). No picture (an end-of-stream output): the texture keeps its last frame.
     The SDK returns a texture output to its decoder inside GetOutputBuffer (CopyOutputBufferToClientTextureAndRelease),
     so a client never has to release one: a rendered slot goes back at the client's next GetOutputBuffer, unless the
     client has once released a rendered slot itself; from then on its releases give them back (sw5_rendered = nxnative
     md_rendered, hle_movie.c:835-847: Super Mario Party Jamboree never releases, and its decoder stopped with all 16
     slots held when rendered slots waited for good; TSUKIHIME releases, and a slot given back before its release was
     decoded into again and shown one cycle early). Only the 4-byte RGBA / RGBX / BGRA / BGRX formats (sRGB included)
     are written; another format is left alone with a red line, its sync still signalled (hle_nvn.c's write_texels
     stops the process on a row shorter than the region, which another texel size would give).
     Known costs (docs/review/track-p2.md 6): 16 slots of 1080p RGBA are 128 MiB, the BGRA copy 8 MiB more; the RGBA
     conversion is scalar C on the pump thread, the BGR swap and the texture write on the client's thread inside
     GetOutputBuffer, where the SDK only starts a GPU copy (nxnative hle_movie.c:473-474 still saw 2 crashes in 12 runs
     after it on one Mac). The destroy line gives the writes' count and time and the slots' memory, for P5.
   - Events (docs/DESIGN-SW5.md R26): ksa_movie.c signals at the end of every Decoder call and at every present; a
     player that only waits on its events, with neither, never got "input available" after Start nor an output the
     pump decoded (P2 E2). As nxnative (hle_movie.c:167-202: "the pump thread is not a guest thread, and SignalEvent is
     guest code"), a deferred thread signals them: a guest thread the game's own nn::os::CreateThread makes at the first
     decoder (its stack from the game's allocator, which the stack mapping needs; nxnative hle_guestthread.c), running
     this file's host function through the host-stack wrapper, with its virtual core given up while it waits. It is
     woken when the pump queues an output or frees an input (sw5_ev_kick) and when an "input available" comes due
     (sw5_ev_at). SW5_MOVIE_EVENTS=present leaves it out (Kirby's way). A host watchdog (no guest code) logs a started
     decoder whose events waited a whole period undelivered.
   A backend that fails to open (no VP9 decoder) falls back to ksa_movie.c's stub (md_open): black pictures with each
   packet's time, so the player's clock goes on; a Reset or Stop tries the type's backend again. SW5_MOVIE_BACKEND=stub
   makes every video decoder a stub and Vorbis silent (testing, and an A/B switch if a backend misbehaves on the phone).
   Host test: tests/host/run_sw5_movie.py (VP9 and Vorbis encoded in the container; no game content). */
#if defined(TOTK_GAME_SW5) && defined(KSA_MOVIE_BACKENDS)
#include <unistd.h>
#include <vpx/vpx_decoder.h>
#include <vpx/vp8dx.h>
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PULLDATA_API
#define STB_VORBIS_NO_INTEGER_CONVERSION
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#pragma GCC diagnostic ignored "-Wunused-value"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#pragma GCC diagnostic ignored "-Wtype-limits"
#pragma GCC diagnostic ignored "-Wshift-negative-value"
#endif
#include "../third_party/stb_vorbis/stb_vorbis.c"
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
/* stb_vorbis' short macro names, not needed past its own code */
#undef L
#undef C
#undef R
#undef CHECK
#undef TRUE
#undef FALSE
#undef NO_CODE
#undef EOP
#undef INVALID_BITS
#undef DECODE
#undef DECODE_RAW
#undef LINE_OP

#define MD_FMT_ABGR 3                  /* 4-byte RGBA (memory order R G B A), only with the native-texture mode */
#define MD_MODE_TEX 2                  /* the native-texture mode: the decoder writes pictures into the client's NVN texture */

static void md_kick(Dec *d);           /* ksa_movie.c, below the place this file is included */
static const char *type_name(int t);   /* ksa_movie.c */

/* A decoder's codec state, from its backend's open to its close (ksa_movie.c Dec.sw5) */
struct sw5_be {
    vpx_codec_ctx_t vpx; int vpx_on;                                   /* VP9 */
    stb_vorbis *vb; uint32_t ogg_seq; int64_t ogg_gran; int vb_prev;   /* Vorbis: decoder, Ogg page numbers, last blocksize */
    int16_t *hold; size_t hold_n, hold_cap;                            /* Vorbis: decoded values not handed out yet */
    uint8_t *page; size_t page_cap;                                    /* Vorbis: the packet as an Ogg page */
    /* the last sent packet's output until take writes it into the slot (the pump takes before it sends again): VP9 the
       picture libvpx keeps until its next decode (img; blank: not I420, a black picture), Vorbis the first give values
       of hold */
    const vpx_image_t *img; size_t give; int64_t out_pts; int blank, have, eos;
    int silent;                                                        /* Vorbis under SW5_MOVIE_BACKEND=stub: lengths only */
    unsigned long packets, pictures, shown_none, errors, resyncs, empty; int red;
};

static void sw5_close(Dec *d) {   /* every backend's close, and what a failed open left */
    struct sw5_be *b = d->sw5;
    if (!b) return;
    if (b->vpx_on) vpx_codec_destroy(&b->vpx);
    if (b->vb) stb_vorbis_close(b->vb);
    if (b->packets) LOG("%s decoder %p: %lu packets, %lu outputs, %lu with none, %lu errors, %lu reopenings after one, %lu empty outputs without headers%s",
                        type_name(d->type), (void *)d->self, b->packets, b->pictures, b->shown_none, b->errors, b->resyncs, b->empty,
                        b->silent ? " (silent: SW5_MOVIE_BACKEND=stub)" : "");
    free(b->hold); free(b->page); free(b);
    d->sw5 = NULL;
}
static struct sw5_be *sw5_new(Dec *d) {
    sw5_close(d);
    if (!(d->sw5 = calloc(1, sizeof *d->sw5))) runtime_fail("movie decoder: backend state allocation");
    return d->sw5;
}
/* The slot's memory, allocated at its first output and kept (ksa_movie.c Slot: the client reads a slot it holds without the
   lock, and the pump writes only into free slots); a bigger output after a Reset gets a bigger one */
static int sw5_slot_room(Slot *s, size_t need) {
    if (s->cap >= need) return 1;
    free(s->frm); s->frm = malloc(need); s->cap = s->frm ? need : 0;
    return s->frm != NULL;
}
/* After an output: the end of stream rides on it when its packet carried it (TAKE_OUTPUT_END); else an end-of-stream packet
   that gave no output ends the stream now (TAKE_END). What Vorbis still keeps after the last packet lies past the centre of
   its window: dropped (docs/reference/movies.md:266) */
static int sw5_end(struct sw5_be *b, int had) {
    if (!b->eos) return had ? TAKE_OUTPUT : TAKE_NONE;
    b->eos = 0; b->hold_n = 0;
    return had ? TAKE_OUTPUT_END : TAKE_END;
}

/* ---------- VP9 (libvpx) ---------- */
/* A VP9 key frame's uncompressed header -> width and height (VP9 bitstream 6.2: frame marker, profile, show_existing_frame,
   frame type, show_frame, error_resilient_mode, sync code, colour config, frame size); nxnative hle_movie.c:208-225 */
static int sw5_vp9_size(const uint8_t *p, int n, int *w, int *h) {
    int bit = 0;
#define RB(k) ({ unsigned v_ = 0; for (int i_ = 0; i_ < (k); i_++, bit++) { if (bit >> 3 >= n) return 0; v_ = v_ << 1 | (p[bit >> 3] >> (7 - (bit & 7)) & 1); } v_; })
    if (RB(2) != 2) return 0;
    unsigned lo = RB(1), hi = RB(1), prof = hi << 1 | lo;
    if (prof == 3) RB(1);
    if (RB(1)) return 0;                       /* show_existing_frame */
    if (RB(1) != 0) return 0;                  /* not a key frame */
    RB(2);                                     /* show_frame, error_resilient_mode */
    if (RB(24) != 0x498342) return 0;
    if (prof >= 2) RB(1);
    if (RB(3) != 7) { RB(1); if (prof == 1 || prof == 3) RB(3); }
    else if (prof == 1 || prof == 3) RB(1);
    *w = (int)RB(16) + 1; *h = (int)RB(16) + 1;
#undef RB
    return 1;
}
/* I420 -> NV12 (Y stride = width, plane height = height, then the interleaved UV plane); a smaller picture is padded with
   black, a larger one cropped (nxnative md_nv12, hle_movie.c:241-254) */
static void sw5_nv12(const vpx_image_t *im, uint8_t *dst, int w, int h) {
    int cw = (int)im->d_w < w ? (int)im->d_w : w, ch = (int)im->d_h < h ? (int)im->d_h : h;
    if (cw < w || ch < h) { memset(dst, 16, (size_t)w * h); memset(dst + (size_t)w * h, 128, (size_t)w * h / 2); }
    for (int y = 0; y < ch; y++) memcpy(dst + (size_t)y * w, im->planes[0] + (size_t)y * im->stride[0], (size_t)cw);
    int cw2 = (cw + 1) / 2, ch2 = (ch + 1) / 2;
    for (int y = 0; y < ch2 && y < h / 2; y++) {
        const uint8_t *u = im->planes[1] + (size_t)y * im->stride[1], *v = im->planes[2] + (size_t)y * im->stride[2];
        uint8_t *o = dst + (size_t)w * h + (size_t)y * w;
        for (int x = 0; x < cw2 && 2 * x + 1 < w; x++) { o[2 * x] = u[x]; o[2 * x + 1] = v[x]; }
    }
}
/* I420 -> RGBA by the colour space and range the picture declares (undeclared: BT.709 from 720 lines up, else BT.601),
   16-bit fixed point; a smaller picture is padded with black, a larger one cropped (nxnative md_rgba, hle_movie.c:255-274) */
static void sw5_rgba(const vpx_image_t *im, uint8_t *dst, int w, int h) {
    int full = im->range == VPX_CR_FULL_RANGE, b709 = im->cs == VPX_CS_BT_709 || (im->cs == VPX_CS_UNKNOWN && h >= 720);
    double ky = full ? 1.0 : 255.0 / 219.0, kc = full ? 1.0 : 255.0 / 224.0;
    double rv = b709 ? 1.5748 : 1.402, gu = b709 ? 0.1873 : 0.3441, gv = b709 ? 0.4681 : 0.7141, bu = b709 ? 1.8556 : 1.772;
    int Y = (int)(ky * 65536), RV = (int)(rv * kc * 65536), GU = (int)(gu * kc * 65536), GV = (int)(gv * kc * 65536), BU = (int)(bu * kc * 65536), y0 = full ? 0 : 16;
    int cw = (int)im->d_w < w ? (int)im->d_w : w, ch = (int)im->d_h < h ? (int)im->d_h : h;
    if (cw < w || ch < h) for (size_t i = 0; i < (size_t)w * h; i++) memcpy(dst + 4 * i, "\0\0\0\xff", 4);
#define CL(v) ((v) < 0 ? 0 : (v) > 255 ? 255 : (v))
    for (int y = 0; y < ch; y++) {
        const uint8_t *py = im->planes[0] + (size_t)y * im->stride[0], *pu = im->planes[1] + (size_t)(y >> 1) * im->stride[1], *pv = im->planes[2] + (size_t)(y >> 1) * im->stride[2];
        uint8_t *o = dst + (size_t)y * w * 4;
        for (int x = 0; x < cw; x++) {
            int l = (py[x] - y0) * Y, u = pu[x >> 1] - 128, v = pv[x >> 1] - 128;
            int r = (l + RV * v + 32768) >> 16, g = (l - GU * u - GV * v + 32768) >> 16, b = (l + BU * u + 32768) >> 16;
            o[4 * x] = (uint8_t)CL(r); o[4 * x + 1] = (uint8_t)CL(g); o[4 * x + 2] = (uint8_t)CL(b); o[4 * x + 3] = 255;
        }
    }
#undef CL
}
static int sw5_vpx_threads(void) { long n = sysconf(_SC_NPROCESSORS_ONLN); return n >= 8 ? 4 : 2; }   /* hle_movie.c:240 */
static int vpx_open(Dec *d) {
    struct sw5_be *b = sw5_new(d);
    vpx_codec_dec_cfg_t cfg = {.threads = (unsigned)sw5_vpx_threads(), .w = (unsigned)(d->w > 0 ? d->w : 0), .h = (unsigned)(d->h > 0 ? d->h : 0)};
    vpx_codec_err_t e = vpx_codec_dec_init(&b->vpx, vpx_codec_vp9_dx(), &cfg, 0);
    if (e) { LOG("[RED] libvpx could not make a VP9 decoder: %s", vpx_codec_err_to_string(e)); sw5_close(d); return -1; }
    vpx_codec_control(&b->vpx, VP9D_SET_ROW_MT, 1);
    b->vpx_on = 1;
    static _Atomic int said; if (!said++) LOG("libvpx %s: VP9 decoder, %u threads, row multithreading", vpx_codec_version_str(), cfg.threads);
    return 0;
}
static int vpx_send(Dec *d, const uint8_t *p, int n, int64_t pts, int eos) {
    struct sw5_be *b = d->sw5;
    if (b->have) return SEND_LATER;   /* the last output not taken yet (the pump takes before it sends: not reached) */
    if (eos) b->eos = 1;
    if (n <= 0) return SEND_NONE;
    b->packets++;
    if (vpx_codec_decode(&b->vpx, p, (unsigned)n, NULL, 0)) {
        b->errors++;
        if (b->red++ < 4) LOG("[RED] VP9 decode error on a %d-byte packet at %lld us: %s %s", n, (long long)pts, vpx_codec_error(&b->vpx),
                              vpx_codec_error_detail(&b->vpx) ? vpx_codec_error_detail(&b->vpx) : "");
        return SEND_NONE;
    }
    vpx_codec_iter_t it = NULL; vpx_image_t *im, *last = NULL;
    while ((im = vpx_codec_get_frame(&b->vpx, &it))) last = im;
    if (!last) { b->shown_none++; return SEND_NONE; }   /* a packet that shows nothing (hidden frames come in superframes) */
    b->img = last; b->out_pts = pts; b->have = 1; b->pictures++;
    b->blank = last->fmt != VPX_IMG_FMT_I420;
    if (b->blank) { if (b->red++ < 4) LOG("[RED] VP9 picture format %#x is not I420 (4:2:0 8-bit): a black picture", last->fmt); return SEND_OUTPUT; }
    __atomic_store_n(&d->sw5_cs, (int)last->cs, __ATOMIC_RELAXED);
    __atomic_store_n(&d->sw5_full, last->range == VPX_CR_FULL_RANGE, __ATOMIC_RELAXED);
    return SEND_OUTPUT;
}
/* The picture into the slot: tight NV12 (mode 1) or RGBA (mode 2) of the output size */
static int vpx_take(Dec *d, Slot *s, int64_t *pts, int wait_us) {
    (void)wait_us;
    struct sw5_be *b = d->sw5;
    if (!b->have) return sw5_end(b, 0);
    b->have = 0; *pts = b->out_pts;
    int w = d->w > 0 ? d->w : 1920, h = d->h > 0 ? d->h : 1080, rgba = d->fmt == MD_FMT_ABGR;
    size_t need = rgba ? (size_t)w * h * 4 : (size_t)w * h * 3 / 2;
    s->blank = 1; s->bytes = need;
    if (!b->blank && sw5_slot_room(s, need)) {
        const vpx_image_t *im = b->img;
        if (((int)im->d_w != w || (int)im->d_h != h) && b->red++ < 4)
            LOG("[RED] VP9 picture %ux%u does not match the output %dx%d: cropped / padded with black", im->d_w, im->d_h, w, h);
        if (rgba) sw5_rgba(im, s->frm, w, h); else sw5_nv12(im, s->frm, w, h);
        s->blank = 0;
    }
    b->img = NULL;
    return sw5_end(b, 1);
}
/* Flush keeps libvpx (the next packet after a seek is a key frame, hle_movie.c:694); the output not taken is dropped */
static void vpx_flush(Dec *d) { struct sw5_be *b = d->sw5; if (b) { b->have = 0; b->eos = 0; b->img = NULL; } }
static const Backend BE_VPX = {"libvpx VP9", vpx_open, vpx_send, vpx_take, vpx_flush, sw5_close, 0};

/* ---------- Vorbis (stb_vorbis) ---------- */
/* The demuxer hands over raw Vorbis packets (WebM blocks); stb_vorbis reads Ogg pages, so each packet goes in as one page
   of its own. The page CRC is filled in: stb_vorbis checks it while it resynchronises after an error (hle_movie.c:307-321).
   out needs n + 27 + 255 bytes; n < 65025. */
static uint32_t g_sw5_crc[256];
static void sw5_crc_init(void) {
    for (uint32_t i = 0; i < 256; i++) { uint32_t r = i << 24; for (int k = 0; k < 8; k++) r = r & 0x80000000u ? r << 1 ^ 0x04c11db7u : r << 1; g_sw5_crc[i] = r; }
}
static uint32_t sw5_ogg_crc(const uint8_t *p, size_t n) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, sw5_crc_init);
    uint32_t c = 0; for (size_t i = 0; i < n; i++) c = c << 8 ^ g_sw5_crc[(c >> 24 ^ p[i]) & 0xff]; return c;
}
static size_t sw5_ogg_page(struct sw5_be *b, uint8_t *out, const uint8_t *pkt, int n, int bos) {
    int seg = n / 255 + 1; uint8_t *h = out;
    memcpy(h, "OggS", 4); h[4] = 0; h[5] = bos ? 2 : 0;
    int64_t g = b->ogg_gran; memcpy(h + 6, &g, 8); uint32_t sn = 0x444d5642u; memcpy(h + 14, &sn, 4);   /* granule; serial "BVMD" */
    uint32_t q = b->ogg_seq++; memcpy(h + 18, &q, 4); memset(h + 22, 0, 4); h[26] = (uint8_t)seg;
    for (int i = 0; i < seg - 1; i++) h[27 + i] = 255;
    h[27 + seg - 1] = (uint8_t)(n % 255);
    memcpy(h + 27 + seg, pkt, (size_t)n);
    size_t len = 27 + (size_t)seg + (size_t)n; uint32_t c = sw5_ogg_crc(out, len); memcpy(h + 22, &c, 4);
    return len;
}
/* stb_vorbis from the headers: identification (csd-0), a comment header made up here (stb_vorbis checks only its type),
   setup (csd-1); hle_movie.c:322-333. 1 when open. */
static int sw5_vorbis_headers(Dec *d) {
    struct sw5_be *b = d->sw5;
    if (!d->csd[0] || !d->csd[1] || d->csd_n[0] >= 65025 || d->csd_n[1] >= 65025) {
        if (b->red++ < 4) LOG("[RED] Vorbis: no identification / setup header from Configure (csd-0 %d, csd-1 %d bytes)", d->csd_n[0], d->csd_n[1]);
        return 0;
    }
    static const uint8_t comment[] = {3, 'v', 'o', 'r', 'b', 'i', 's', 0, 0, 0, 0, 0, 0, 0, 0, 1};
    size_t cap = (size_t)d->csd_n[0] + (size_t)d->csd_n[1] + sizeof comment + 3 * (27 + 255);
    uint8_t *buf = malloc(cap); if (!buf) runtime_fail("movie decoder: Vorbis header pages");
    b->ogg_seq = 0; b->ogg_gran = 0;
    size_t n = sw5_ogg_page(b, buf, d->csd[0], d->csd_n[0], 1);
    n += sw5_ogg_page(b, buf + n, comment, (int)sizeof comment, 0);
    n += sw5_ogg_page(b, buf + n, d->csd[1], d->csd_n[1], 0);
    int used = 0, err = 0;
    b->vb = stb_vorbis_open_pushdata(buf, (int)n, &used, &err, NULL);
    free(buf);
    if (!b->vb) { if (b->red++ < 4) LOG("[RED] Vorbis: stb_vorbis cannot read the headers (error %d)", err); return 0; }
    stb_vorbis_info in = stb_vorbis_get_info(b->vb);
    if (in.channels < 1 || in.channels > 8) {   /* MD_PCM_CAP holds 4096 samples of 8 channels (hle_movie.c:68) */
        if (b->red++ < 4) LOG("[RED] Vorbis: %d channels, more than the outputs hold", in.channels);
        stb_vorbis_close(b->vb); b->vb = NULL; return 0;
    }
    if ((d->ch > 0 && d->ch != in.channels) || (d->rate > 0 && d->rate != (int)in.sample_rate))
        LOG("[RED] Vorbis stream %d channels %u Hz, Configure said %d channels %d Hz: the stream's are answered", in.channels, in.sample_rate, d->ch, d->rate);
    d->ch = in.channels; d->rate = (int)in.sample_rate;
    b->vb_prev = 0; b->hold_n = 0;
    return 1;
}
/* SW5_MOVIE_BACKEND=stub: every video decoder the stub, Vorbis silent (read once, at the first decoder) */
static int g_sw5_stub = -1;
/* Never fails: without headers (yet) each packet tries them again and gives an empty output with its time (vb_send),
   instead of the stub's 1,024 samples a packet */
static int vb_open(Dec *d) {
    struct sw5_be *b = sw5_new(d);
    b->silent = g_sw5_stub == 1;
    if (sw5_vorbis_headers(d)) {
        static _Atomic int said;
        if (!said++) LOG("stb_vorbis: Vorbis %d channels %d Hz, blocksizes %d / %d%s", d->ch, d->rate, b->vb->blocksize_0, b->vb->blocksize_1,
                         b->silent ? "; silent (SW5_MOVIE_BACKEND=stub): outputs of the decoded length, nothing decoded" : "");
    }
    return 0;
}
/* A packet's blocksize, from the mode number after its type bit (at most 6 bits, within the first byte); 0 for a mode the
   stream does not have (hle_movie.c:345-350) */
static int sw5_vorbis_blocksize(const stb_vorbis *f, const uint8_t *p, int n) {
    if (n < 1) return 0;
    int mode = p[0] >> 1 & ((1 << ilog(f->mode_count - 1)) - 1);
    return mode < f->mode_count ? f->blocksize[f->mode_config[mode].blockflag] : 0;
}
/* One packet: decoded into the kept values, of which (previous blocksize + its blocksize) / 4 per channel leave as its
   output (the first packet of a stream only primes the overlap and gives none); hle_movie.c:351-373 */
/* A decoder in stb_vorbis' page search (page_crc_tests >= 0): stb_vorbis goes there itself on a packet it cannot decode
   (it calls stb_vorbis_flush_pushdata, vendored stb_vorbis.c:4497-4503; that packet gives no samples), and from there the
   one-page-per-packet feed never gives a sample again (the Flush finding above). So, as at a Flush, it is closed before
   the next packet and opens again from the headers, the overlap afresh (an addition to nxnative's md_vorbis, which would
   stay silent). One check before each decode is enough: the packet that lost the place has no output either way, and
   the next one opens a fresh decoder, which only primes */
static int sw5_vorbis_lost(Dec *d, int n, int64_t pts) {
    struct sw5_be *b = d->sw5;
    if (!b->vb || b->vb->page_crc_tests < 0) return 0;
    b->errors++; b->resyncs++;
    if (b->red++ < 4) LOG("[RED] Vorbis: stb_vorbis lost its place at the %d-byte packet at %lld us (error %d): it opens again from the headers",
                          n, (long long)pts, stb_vorbis_get_error(b->vb));
    stb_vorbis_close(b->vb); b->vb = NULL; b->hold_n = 0; b->vb_prev = 0;
    return 1;
}
static int vb_send(Dec *d, const uint8_t *p, int n, int64_t pts, int eos) {
    struct sw5_be *b = d->sw5;
    if (b->have) return SEND_LATER;
    if (eos) b->eos = 1;
    if (n <= 0) return SEND_NONE;
    b->packets++;
    sw5_vorbis_lost(d, n, pts);
    /* after a Flush or a lost place, and while Configure has given no headers stb_vorbis reads: open from the headers. None
       yet: an empty output with the packet's time (the player's clock is not told samples that are not there) */
    if (!b->vb && !sw5_vorbis_headers(d)) { b->give = 0; b->out_pts = pts; b->have = 1; b->empty++; return SEND_OUTPUT; }
    if (n >= 65025) { b->errors++; if (b->red++ < 4) LOG("[RED] Vorbis packet of %d bytes, larger than an Ogg page", n); return SEND_NONE; }
    int cur = sw5_vorbis_blocksize(b->vb, p, n), prev = b->vb_prev;
    if (cur) b->vb_prev = cur;
    if (b->silent) {   /* SW5_MOVIE_BACKEND=stub: zeros of the length the decode below gives (the first packet primes), no decode */
        size_t give = prev && cur ? (size_t)((prev + cur) / 4) * (size_t)d->ch : 0;
        if (!give) return SEND_NONE;
        if (b->hold_cap < give) { int16_t *t = realloc(b->hold, give * sizeof *t); if (!t) runtime_fail("movie decoder: Vorbis samples"); b->hold = t; b->hold_cap = give; }
        memset(b->hold, 0, give * sizeof *b->hold); b->hold_n = give;
        b->give = give; b->out_pts = pts; b->have = 1; b->pictures++;
        return SEND_OUTPUT;
    }
    if (b->page_cap < (size_t)n + 27 + 255) { free(b->page); b->page_cap = (size_t)n + 27 + 255; if (!(b->page = malloc(b->page_cap))) runtime_fail("movie decoder: Vorbis page"); }
    size_t len = sw5_ogg_page(b, b->page, p, n, 0);
    int ch = 0, ns = 0; float **pcm = NULL;
    stb_vorbis_decode_frame_pushdata(b->vb, b->page, (int)len, &ch, &pcm, &ns);
    if (ns <= 0 || ch <= 0 || !pcm) { b->shown_none++; return SEND_NONE; }   /* a lost place gives none too: sw5_vorbis_lost at the next */
    b->ogg_gran += ns;
    size_t vals = (size_t)ns * (size_t)ch;
    if (b->hold_cap < b->hold_n + vals) {
        int16_t *t = realloc(b->hold, (b->hold_n + vals) * sizeof *t);
        if (!t) runtime_fail("movie decoder: Vorbis samples");
        b->hold = t; b->hold_cap = b->hold_n + vals;
    }
    int16_t *o = b->hold + b->hold_n;
    for (int i = 0; i < ns; i++) for (int c = 0; c < ch; c++) {
        float v = pcm[c][i] * 32767.0f;
        o[i * ch + c] = (int16_t)(v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : v);
    }
    b->hold_n += vals;
    size_t give = (size_t)((prev + cur) / 4) * (size_t)ch;
    if (give > b->hold_n) give = b->hold_n;
    if (!give) return SEND_NONE;
    b->give = give; b->out_pts = pts; b->have = 1; b->pictures++;
    return SEND_OUTPUT;
}
/* The packet's values into the slot (PCM16 interleaved, a slot holds MD_PCM_CAP: 4096 samples of 8 channels) */
static int vb_take(Dec *d, Slot *s, int64_t *pts, int wait_us) {
    (void)wait_us;
    struct sw5_be *b = d->sw5;
    if (!b->have) return sw5_end(b, 0);
    b->have = 0; *pts = b->out_pts;
    size_t give = b->give, bytes = give * sizeof *b->hold;
    s->blank = 1; s->bytes = bytes;   /* give 0: an empty output (no headers yet) */
    if (bytes && bytes <= MD_PCM_CAP && sw5_slot_room(s, MD_PCM_CAP)) { memcpy(s->frm, b->hold, bytes); s->blank = 0; }
    b->hold_n -= give;
    if (b->hold_n) memmove(b->hold, b->hold + give, b->hold_n * sizeof *b->hold);
    return sw5_end(b, 1);
}
/* A Flush (a seek, a loop): the decoder is closed and the next packet opens it again from the headers, with the overlap
   started afresh; not stb_vorbis_flush_pushdata (docs/reference/movies.md:268-277) */
static void vb_flush(Dec *d) {
    struct sw5_be *b = d->sw5;
    if (!b) return;
    if (b->vb) { stb_vorbis_close(b->vb); b->vb = NULL; }
    b->hold_n = 0; b->vb_prev = 0; b->have = 0; b->eos = 0;
}
static const Backend BE_VORBIS = {"stb_vorbis Vorbis", vb_open, vb_send, vb_take, vb_flush, sw5_close, 0};

/* The backend of a decoder's type: at construction, and again at each Reset / Stop (ksa_movie.c md_reset) */
static const Backend *sw5_backend(const Dec *d) {
    if (g_sw5_stub < 0) {
        const char *e = getenv("SW5_MOVIE_BACKEND"); g_sw5_stub = e && !strcmp(e, "stub");
        LOG("backends: %s", g_sw5_stub ? "stub (SW5_MOVIE_BACKEND=stub): black pictures with each packet's time, Vorbis silence of the decoded length"
                                       : "VP9 through libvpx, Vorbis through stb_vorbis, anything else the stub");
    }
    if (d->type == MD_TYPE_VORBIS) return &BE_VORBIS;   /* under the switch too: silent (vb_send), so the sound clock stays right */
    if (g_sw5_stub) return &BE_STUB;
    if (d->type == MD_TYPE_VP9) return &BE_VPX;
    static _Atomic int red; if (red++ < 4) LOG("[RED] decoder type %d (%s): no backend here (SW5's movies are VP9 and Vorbis), the stub decodes it", d->type, type_name(d->type));
    return &BE_STUB;
}

/* The first three packets of each kind: size, time, flags and what the first bytes say (numbers only), to confirm the
   packet form on the first run (docs/DESIGN-SW5.md section 10 P2: the Vorbis packets and csd as nxnative's md_vorbis
   expects them; VP9 frames and superframes) */
static void sw5_log_packet(const Dec *d, const uint8_t *p, int n, int64_t pts, uint32_t flags) {
    static _Atomic int logged[2];
    int k = atomic_fetch_add(&logged[d->audio], 1);
    if (k >= 3) return;
    if (n <= 0) { LOG("%s packet %d: no data, time %lld us, flags %#x", d->audio ? "audio" : "video", k + 1, (long long)pts, flags); return; }
    if (d->audio) {
        LOG("audio packet %d (%s): %d bytes, time %lld us, flags %#x, first byte %#x (%s)", k + 1, type_name(d->type), n, (long long)pts, flags, p[0],
            d->type != MD_TYPE_VORBIS ? "-" : p[0] & 1 ? "a Vorbis header packet: not expected among the packets" : "a Vorbis audio packet");
        return;
    }
    int marker = p[0] >> 6, prof = (p[0] >> 4 & 1) << 1 | (p[0] >> 5 & 1), frames = 1;
    if ((p[n - 1] & 0xe0) == 0xc0) frames = (p[n - 1] & 7) + 1;   /* a superframe index ends the packet */
    int w = 0, h = 0, key = d->type == MD_TYPE_VP9 && sw5_vp9_size(p, n, &w, &h);
    LOG("video packet %d (%s): %d bytes, time %lld us, flags %#x, frame marker %d profile %d, %s, %d frame%s in it", k + 1, type_name(d->type), n,
        (long long)pts, flags, marker, prof, key ? "a key frame" : "not a key frame (or not read)", frames, frames > 1 ? "s (a superframe)" : "");
}

/* ---------- events: the deferred signalling thread and the watchdog (docs/DESIGN-SW5.md R26) ---------- */
/* g_sw5_ev.m is a leaf lock: taken under a decoder's mu (Start, AcquireInputBufferIndex, the pump), never the other way */
static struct {
    pthread_mutex_t m; pthread_cond_t c;   /* c waits on CLOCK_MONOTONIC (now_ns) */
    int kick; uint64_t due;                /* m: something to signal now; the earliest "input available" due (0 none) */
    _Atomic int on;                        /* the thread runs and signals (SW5_MOVIE_EVENTS; the host test switches it) */
    unsigned long rounds;                  /* m: wake-ups */
} g_sw5_ev = {.m = PTHREAD_MUTEX_INITIALIZER};
static _Atomic unsigned long g_sw5_stalls;   /* the watchdog's red lines */
static unsigned g_sw5_watch_ms = 250;        /* the watchdog's period: events left a whole period undelivered are logged */
static void sw5_ev_kick(void) {
    if (!atomic_load_explicit(&g_sw5_ev.on, memory_order_acquire)) return;
    pthread_mutex_lock(&g_sw5_ev.m); g_sw5_ev.kick = 1; pthread_cond_signal(&g_sw5_ev.c); pthread_mutex_unlock(&g_sw5_ev.m);
}
static void sw5_ev_at(uint64_t due) {
    if (!due || !atomic_load_explicit(&g_sw5_ev.on, memory_order_acquire)) return;
    pthread_mutex_lock(&g_sw5_ev.m);
    if (!g_sw5_ev.due || due < g_sw5_ev.due) { g_sw5_ev.due = due; pthread_cond_signal(&g_sw5_ev.c); }
    pthread_mutex_unlock(&g_sw5_ev.m);
}
/* The thread's body: a host function the game's own thread entry calls (through runtime_hle_wrap_named: on this guest
   thread's host stack); it never returns. It waits with its virtual core given up (runtime_core_away), takes it back
   before guest code (nn::os::SignalEvent) runs, and signals what ksa_movie_tick would: md_deliver of every decoder,
   under the same references and the same Stop rule (md_quiesce waits for a delivery in flight; nothing once stopped) */
static void sw5_ev_body(void *arg) {
    (void)arg;
    LOG("movie events: the deferred signalling thread runs");
    for (;;) {
        int away = runtime_core_away();
        pthread_mutex_lock(&g_sw5_ev.m);
        for (;;) {
            uint64_t now = now_ns();
            if (g_sw5_ev.kick || (g_sw5_ev.due && now >= g_sw5_ev.due)) break;
            if (!g_sw5_ev.due) pthread_cond_wait(&g_sw5_ev.c, &g_sw5_ev.m);
            else { struct timespec ts = {(time_t)(g_sw5_ev.due / 1000000000u), (long)(g_sw5_ev.due % 1000000000u)}; pthread_cond_timedwait(&g_sw5_ev.c, &g_sw5_ev.m, &ts); }
        }
        g_sw5_ev.kick = 0; g_sw5_ev.due = 0; g_sw5_ev.rounds++;
        pthread_mutex_unlock(&g_sw5_ev.m);
        runtime_core_back(&away);
        if (!atomic_load_explicit(&g_sw5_ev.on, memory_order_acquire)) continue;
        Dec *list[MD_MAX]; int n = md_all(list); uint64_t next = 0;
        for (int k = 0; k < n; k++) {
            Dec *d = list[k];
            md_deliver(d);
            lock_guest(&d->mu);   /* an "input available" not yet due: woken again for it */
            if (d->started && d->in_wake && (!next || d->in_wake < next)) next = d->in_wake;
            pthread_mutex_unlock(&d->mu);
            md_unref(d);
        }
        sw5_ev_at(next);
    }
}
/* The thread, made as nxnative's dm_guest_thread_spawn makes its own (hle_guestthread.c): the game's nn::os::CreateThread
   and StartThread, so its ThreadType, handle and thread-local region are the SDK's own and SignalEvent's locks work; the
   stack from the game's allocator (svcMapMemory moves only heap memory: services.c stack_move), 4 KiB aligned. On this
   guest thread (a constructor's caller). 1 when it runs. */
typedef uint32_t (*sw5_create_fn)(void *tt, void (*fn)(void *), void *arg, void *stack, size_t size, int prio);
static int sw5_ev_spawn(void) {
    enum { STACK = 64 << 10, TT = 0x200, PRIO = 16 };   /* nn::os::ThreadType is 0x1c0 bytes; priority 16 as nxnative's */
    void *(*gmalloc)(size_t) = (void *(*)(size_t))runtime_symbol("malloc");
    void *(*galigned)(size_t, size_t) = (void *(*)(size_t, size_t))runtime_symbol("aligned_alloc");
    void (*gfree)(void *) = (void (*)(void *))runtime_symbol("free");
    sw5_create_fn create = (sw5_create_fn)runtime_symbol("_ZN2nn2os12CreateThreadEPNS0_10ThreadTypeEPFvPvES3_S3_mi");
    void (*start)(void *) = (void (*)(void *))runtime_symbol("_ZN2nn2os11StartThreadEPNS0_10ThreadTypeE");
    if (!gmalloc || !gfree || !create || !start) {
        LOG("[RED] movie events: the game has no %s: no deferred signalling thread", !gmalloc ? "malloc" : !gfree ? "free" : !create ? "nn::os::CreateThread" : "nn::os::StartThread");
        return 0;
    }
    void *raw = galigned ? galigned(0x1000, STACK) : gmalloc(STACK + 0xfff);
    void *tt = gmalloc(TT);
    uint8_t *stack = raw ? (uint8_t *)(((uintptr_t)raw + 0xfff) & ~(uintptr_t)0xfff) : NULL;
    if (!stack || !tt) { LOG("[RED] movie events: the game's allocator gave no thread memory: no deferred signalling thread"); if (raw) gfree(raw); if (tt) gfree(tt); return 0; }
    memset(tt, 0, TT);
    void (*entry)(void *) = (void (*)(void *))runtime_hle_wrap_named((void *)sw5_ev_body, "SW5 movie events: the deferred signalling thread");
    uint32_t rc = create(tt, entry, NULL, stack, STACK, PRIO);
    if (rc) { LOG("[RED] movie events: nn::os::CreateThread answered %#x: no deferred signalling thread", rc); gfree(raw); gfree(tt); return 0; }
    start(tt);
    LOG("movie events: the deferred signalling thread made through nn::os::CreateThread (priority %d, %d KiB stack at %p)", PRIO, STACK >> 10, (void *)stack);
    return 1;
}
/* Every period: a started decoder whose events (or an "input available" due) were waiting at the last look and still
   are, with no signal round of it in between, is logged red (first four, then every 2^k-th). A host thread: it reads,
   never signals. */
static void *sw5_watch(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "ksa-movie-watch");
    for (;;) {
        usleep(g_sw5_watch_ms * 1000u);
        if (!atomic_load_explicit(&g_ndec, memory_order_relaxed)) continue;
        Dec *list[MD_MAX]; int n = md_all(list); uint64_t now = now_ns();
        for (int k = 0; k < n; k++) {
            Dec *d = list[k];
            lock_guest(&d->mu);
            int due = d->in_wake && now >= d->in_wake, pend = d->started && (d->events || due);
            int stuck = pend && d->wd_pend && d->delivered == d->wd_seen;
            unsigned ev = d->events, r = stuck ? ++d->wd_red : 0;
            d->wd_pend = pend; d->wd_seen = d->delivered;
            pthread_mutex_unlock(&d->mu);
            if (stuck) {
                atomic_fetch_add(&g_sw5_stalls, 1);
                if (r <= 4 || !(r & (r - 1)))
                    LOG("[RED] %s decoder %p: events waiting %u ms or more undelivered (bits %#x%s; the deferred thread %s): the player may be waiting on them with no present and no call (case %u)",
                        d->audio ? "audio" : "video", (void *)d->self, g_sw5_watch_ms, ev, due ? ", input available due" : "",
                        atomic_load(&g_sw5_ev.on) ? "runs" : "is off", r);
            }
            md_unref(d);
        }
    }
    return NULL;
}
/* At the first decoder's constructor (a guest thread): the watchdog, then the deferred thread unless
   SW5_MOVIE_EVENTS=present */
static void sw5_events_start(void) {
    static _Atomic int once;
    if (atomic_exchange(&once, 1)) return;
    pthread_condattr_t ca; pthread_condattr_init(&ca); pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&g_sw5_ev.c, &ca); pthread_condattr_destroy(&ca);
    pthread_t wt; pthread_attr_t wa; pthread_attr_init(&wa); pthread_attr_setdetachstate(&wa, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&wt, &wa, sw5_watch, NULL)) LOG("[RED] movie events: no watchdog thread");
    pthread_attr_destroy(&wa);
    const char *e = getenv("SW5_MOVIE_EVENTS");
    if (e && !strcmp(e, "present")) { LOG("SW5_MOVIE_EVENTS=present: events are signalled only at Decoder calls and presents (Kirby's way); the watchdog logs those left waiting"); return; }
    atomic_store(&g_sw5_ev.on, 1);   /* before the thread starts: a kick meanwhile waits in g_sw5_ev */
    if (!sw5_ev_spawn()) { atomic_store(&g_sw5_ev.on, 0); LOG("[RED] movie events: signalled only at Decoder calls and presents"); }
}

/* ---------- mode 2: the client's NVN texture ---------- */
int nvn_host_write_texture(const void *nvntex, const void *src, int w, int h, size_t row, int *tw, int *th);   /* hle_nvn.c (SW5) */
int nvn_host_signal_sync(void *nvnsync);                                                                         /* hle_nvn.c (SW5) */
/* At the client's GetOutputBuffer of slot i (mu held): every other rendered slot it holds goes back, unless it has once
   released a rendered slot itself; slot i is rendered. Returns the slots given back (nxnative md_rendered) */
static int sw5_rendered(Dec *d, int i) {
    int n = 0;
    if (!d->tex_rel) for (int k = 0; k < d->nout; k++) if (k != i && d->out[k].rnd && d->out[k].cli) {
        d->out[k].used = 0; d->out[k].has = 0; d->out[k].cli = 0; d->out[k].rnd = 0; n++;
    }
    if (d->out[i].cli) d->out[i].rnd = 1;
    return n;
}
/* movie::Buffer::GetNvnSync: subsdk1 1.03 exports it (main only imports the setters); looked up at the first texture output */
static void *(*g_sw5_get_sync)(const void *buf);
static void sw5_sync_look(void) {
    g_sw5_get_sync = (void *(*)(const void *))runtime_symbol("_ZNK5movie6Buffer10GetNvnSyncEv");
    if (!g_sw5_get_sync) LOG("[RED] movie::Buffer::GetNvnSync not in the game: no texture output's sync is signalled");
}
static int sw5_out_tex(Dec *d, int i, void *buf) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, sw5_sync_look);
    void *(*get_sync)(const void *) = g_sw5_get_sync;
    uint8_t *p = G.data(buf); size_t cap = G.cap(buf);
    if (!p || cap < 8) { LOG("[RED] native-texture mode: the client's buffer is %zu bytes, a texture object needs 8", cap); return MD_BAD_ARG; }
    uint32_t magic = 0;
    if (((uintptr_t)p & 7) || !safe_read(p, &magic, sizeof magic)) { LOG("[RED] native-texture mode: buffer data %p cannot be read as a texture object", (void *)p); return MD_BAD_ARG; }
    int tw = 0, th = 0, f = nvn_host_write_texture(p, NULL, 0, 0, 0, &tw, &th);
    if (f < 0) { LOG("[RED] native-texture mode: buffer data %p is not an NVN texture", (void *)p); return MD_BAD_ARG; }
    /* RGBA8, RGBA8_SRGB, RGBX8, RGBX8_SRGB in RGBA order; BGRX8, BGRA8 and their sRGB forms with red and blue swapped (the
       SDK's consumer draws, so the bytes follow the format). Any other format is not written: write_texels would take
       its rows as 4 bytes a texel short and stop the process (hle_nvn.c "stride smaller than region") */
    int kind = f == 0x25 || f == 0x38 || f == 0x6d || f == 0x37 ? 1 : f >= 0x99 && f <= 0x9c ? 2 : 0, bgr = kind == 2;
    if (!kind && !d->red_tex++)
        LOG("[RED] native-texture mode: texture format %#x is not RGBA8 / RGBX8 / BGRA8 / BGRX8 (sRGB included): not written, its sync signalled all the same", f);
    lock_guest(&d->texmu);
    lock_guest(&d->mu);
    Slot o = d->out[i];   /* a slot the client holds is not written by the pump */
    pthread_mutex_unlock(&d->mu);
    int dw = d->w > 0 ? d->w : 1920, dh = d->h > 0 ? d->h : 1080, w = dw < tw ? dw : tw, h = dh < th ? dh : th;
    int picture = kind && o.has && !o.blank && o.frm && o.cap >= (size_t)dw * (size_t)dh * 4 && w > 0 && h > 0;
    if (picture) {
        uint64_t t0 = now_ns();
        const uint8_t *src = o.frm;
        if (bgr) {   /* into a copy: the slot's picture stays RGBA for another GetOutputBuffer of the same slot */
            size_t n = (size_t)dw * (size_t)h * 4;
            if (d->bgra_cap < n) { free(d->bgra); d->bgra = malloc(n); d->bgra_cap = n; if (!d->bgra) runtime_fail("movie decoder: BGRA copy"); }
            for (size_t k = 0; k < n; k += 4) { d->bgra[k] = src[k + 2]; d->bgra[k + 1] = src[k + 1]; d->bgra[k + 2] = src[k]; d->bgra[k + 3] = src[k + 3]; }
            src = d->bgra;
        }
        int wr = nvn_host_write_texture(p, src, w, h, (size_t)dw * 4, NULL, NULL);
        if (wr < 0 && !d->red_tex++) LOG("[RED] native-texture mode: hle_nvn.c refused the %dx%d write into texture %p (format %#x): %d", w, h, (void *)p, f, wr);
        uint64_t dt = now_ns() - t0; d->tex_n++; d->tex_ns += dt; if (dt > d->tex_max) d->tex_max = dt;
    }
    pthread_mutex_unlock(&d->texmu);
    void *sy = get_sync ? get_sync(buf) : NULL;
    if (sy) {
        uint32_t sm = 0;
        if (((uintptr_t)sy & 7) || !safe_read(sy, &sm, sizeof sm) || nvn_host_signal_sync(sy)) { if (!d->red_tex++) LOG("[RED] native-texture mode: the buffer's sync object %p is not an NVNsync", sy); }
    }
    MD_TRACE(d, 12, "GetOutputBuffer index %d -> texture %p (%dx%d format %#x)%s", i, (void *)p, tw, th, f,
             picture ? "" : !kind ? " (a format not written)" : " (no picture: the texture keeps its last frame)");
    lock_guest(&d->mu);
    int back = sw5_rendered(d, i), queued = d->npend, drain = d->inflight || d->be_eos || d->eos_owed;
    pthread_mutex_unlock(&d->mu);
    if (back) MD_TRACE(d, 13, "GetOutputBuffer index %d: %d earlier rendered output%s given back (%d packets queued%s)", i, back, back > 1 ? "s" : "", queued, drain ? ", outputs owed" : "");
    if (back && (queued || drain)) md_kick(d);
    return 0;
}
/* Decoder teardown (ksa_movie.c md_destroy): the backend's state if a failed open left it, the texture mode's copy; the
   texture writes' time and the slots' memory for P5 (mode 2: 16 slots of 1080p RGBA are 128 MiB) */
static void sw5_free(Dec *d) {
    sw5_close(d);
    size_t slots = 0; for (int k = 0; k < MD_NOUT; k++) slots += d->out[k].cap;
    if (d->mode == MD_MODE_TEX || !d->audio)
        LOG("%s decoder %p: output slots %.1f MiB%s; %llu texture writes, %.2f ms average, longest %.2f ms (BGRA copy %.1f MiB)", type_name(d->type),
            (void *)d->self, slots / 1048576.0, d->mode == MD_MODE_TEX ? " (RGBA, native-texture mode)" : "", (unsigned long long)d->tex_n,
            d->tex_n ? d->tex_ns / 1e6 / (double)d->tex_n : 0.0, d->tex_max / 1e6, d->bgra_cap / 1048576.0);
    free(d->bgra); d->bgra = NULL;
    pthread_mutex_destroy(&d->texmu);
}
#endif /* TOTK_GAME_SW5 && KSA_MOVIE_BACKENDS */
