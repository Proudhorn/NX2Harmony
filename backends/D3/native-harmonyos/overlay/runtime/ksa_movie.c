/* movie::Decoder on the host for Kirby Star Allies (GAME_MOVIE_HOST builds: build_ohos.py GAMES["ksa327680"]). Ported
   from seedds/nxnative dm/host/hle_movie.c (MIT, pinned 028a263) with its protocol rules and notes, which cite the games
   they came from; the NvOsDrv* safety net from dm/host/hle_nvdrv.c, the H.264 parameter-set walk from hle_movie_avc.c.
   Kirby's two movies (the opening, 46 s, before the title on a fresh save; one of 84 s after the first file start) are
   MP4s of H.264 1080p30 and AAC (nxnative dm/games/01007E3006DDA000/README.md:31-34). subsdk0's movie::Extractor demuxes
   them natively; the decoders are built with the SDK 4 constructor (no priority argument): main+0x14dd24 an audio one
   (output format 1 = PCM16, mode 1 = CPU buffers) and main+0x1530f4 a video one (output format 4 = NV12, mode 1). The
   SDK's own DecoderImpl reaches NVIDIA's hardware decoder (NVOMX -> NvRmChannelOpen -> NvOsDrvOpen -> nvdrv, and mm:u),
   which this host does not serve, so every Decoder entry is taken over by name: main calls the methods through
   _ZTVN5movie7DecoderE (subsdk0+0x5ae108), whose slots are symbol relocations, and the loader passes every symbolic
   relocation through runtime_override, so the names catch the virtual calls too (nxnative hle_movie.c:543-545).
   runtime_override must ask ksa_movie_override before upstream movie_host.c's runtime_movie_override (VP9 only), which
   knows the same method names.
   The protocol is nxnative's (hle_movie.c:35-48), which is Android's MediaCodec as the SDK wraps it:
   - 4 client events {input available, output ready, format changed, error} (DecoderEvents), signalled with
     nn::os::SignalEvent; each entry is read at signal time;
   - input: AcquireInputBufferIndex (none: 0x1011) -> GetInputBuffer (4 host buffers of 4 MB) -> SendInputBufferForDecode;
     a packet is taken only while an output slot is free, so a client holding every slot stops its own feeding;
   - output: AcquireOutputBufferIndex (none: 0x100e) -> GetOutputBuffer copies one tight NV12 frame (Y stride = width, UV
     at width * height) or PCM16 into the client's buffer -> ReleaseOutputBufferIndex. 16 video, 32 AAC, 64 Vorbis slots;
   - flags: each output carries its packet's flags (hle_movie.c:532);
   - end of stream: an EOS input is the last until Flush / Stop; no picture carries the flag, an empty output does; audio
     puts it on the last output with data instead; a released slot continues a drain; Flush keeps each slot's last
     picture and announces no input; an input the client held across a Flush is withheld for 250 ms unless it sends it;
     GetOutputBufferSize gives one AAC frame;
   - md_format sets nv12-colorspace, which Kirby's player (main+0x1529f8) needs for its YUV matrix: 3 = BT.709 limited.
   Threading (this runtime): nn::os::SignalEvent is guest code, so events are only recorded (Dec.events, a bit mask) and
   signalled on guest threads: at the end of every Decoder entry (every decoder's, not only the called one's) and in
   ksa_movie_tick, which the NVN layer calls at every present. "Input available" after Start is due 2 ms later, never
   inside Start (nxnative hle_movie.c:161-164). A video decoder decodes on its own host thread (the pump), which never
   calls guest code; an audio decoder decodes on the calling guest thread (nxnative hle_movie.c:467-476). A guest thread
   that waits on the host (a lock the pump holds, a codec call, a teardown) gives its virtual core up (runtime_core_away).
   No host pacing by default: outputs are handed over as soon as they are decoded, as nxnative plays Kirby;
   KSA_MOVIE_PACE=1 holds each video output until its time, at most one per present (testing).
   Backends: "avcodec" (the default): OH_VideoDecoder (AVC, callback mode, NV12 buffers; KSA_MOVIE_VDEC=sw the software
   decoder, the default, or hw the hardware one) and OH_AudioCodec (AAC to PCM16, synchronous mode). KSA_MOVIE_BACKEND=stub:
   each video packet gives one black NV12 picture (Y 16, UV 128) and each audio packet one silent PCM16 frame, with the
   packet's time (nxnative's Kirby reached the title and the map with black movies); =sound: the AAC decoder and black
   pictures. KSA_MOVIE_MAX_FRAMES=N ends both streams after N pictures (testing). KSA_MOVIE_TRACE=1 logs every call.
   Samurai Warriors 5 (TOTK_GAME_SW5; docs/DESIGN-SW5.md S11, 5.11, section 10 P2): the same protocol layer, with
   Kirby's own parts in TOTK_GAME_KSA sub-gates (the OH_AVCodec backend, the H.264 parameter sets and the
   Annex B rewrite, the SDK 4 nv12-colorspace rule from that decoder's description, the "not one of Kirby's two" line),
   so Kirby preprocesses to the same text. SW5's branches choose the backend by decoder type (VP9: libvpx, Vorbis:
   stb_vorbis; sw5_movie_be.c, included below), accept the native-texture mode (2, RGBA into the client's NVN texture,
   with nxnative's rendered-slot rule), probe a VP9 key frame for the size, give the pump thread a 1 MiB stack for
   libvpx and log the first packets' form. They also signal events from a deferred thread, as nxnative does
   (hle_movie.c:167-202, 471-476): a guest thread made by the game's own nn::os::CreateThread at the first decoder, woken
   when the pump queues a result and when an "input available" comes due, so a player that only waits on its events
   gets them with no present and no Decoder call (docs/DESIGN-SW5.md R26; SW5_MOVIE_EVENTS=present turns it off), and a
   host watchdog logs a started decoder whose events wait undelivered (sw5_movie_be.c). A Reset or Stop chooses the
   type's backend again, so one that failed to open is tried again. The SW5 app's defaults also set TOTK_MOVIE_HOST=0
   (ohos/totk_napi.c), so upstream movie_host.c, which knows the same names after this file in runtime_override's chain,
   never answers. */
#if defined(GAME_MOVIE_HOST)   /* the movie host (docs/review/p0-gates.md:216; docs/DESIGN-SW5.md 4.3, S11): build_ohos.py GAMES lists the file for Kirby Star Allies and Samurai Warriors 5; empty for every other game */
#include "runtime.h"
#include "host_os.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <multimedia/player_framework/native_avcodec_videodecoder.h>
#include <multimedia/player_framework/native_avcodec_audiocodec.h>
#include <multimedia/player_framework/native_avcapability.h>
#include <multimedia/player_framework/native_avformat.h>
#include <multimedia/player_framework/native_avbuffer.h>

#if defined(GAME_MOVIE_HOST)
/* The OH_AVCodec headers above stay for both games (declarations only, at the same place so Kirby preprocesses to the
   same text): SW5 calls nothing of them and links no system media library (build_ohos.py). The code that uses them is
   in TOTK_GAME_KSA sub-gates below. */
#if !defined(TOTK_GAME_KSA) && !defined(TOTK_GAME_SW5)
#error "ksa_movie.c serves Kirby Star Allies (TOTK_GAME_KSA) and Samurai Warriors 5 (TOTK_GAME_SW5): a new GAME_MOVIE_HOST game chooses its backends first"
#endif
void *ksa_movie_override(const char *name);   /* runtime_override (services.c) asks it before runtime_movie_override */
void ksa_movie_tick(void);                     /* the NVN layer, at every present, on the presenting guest thread */
int ksa_movie_active(void);                    /* a video decoder is started (progress watch, frame-rate logic) */

#undef LOG
#define LOG(...) do { fprintf(stderr, "[ksa-movie] " __VA_ARGS__); fputc('\n', stderr); } while (0)

/* nxnative's HLE_FORCE, as in ns2_codec.c: a function and its entry in g_km_tab, made before main (constructor) */
typedef struct { const char *name; void *fn; } km_entry;
static km_entry g_km_tab[40]; static int g_km_ntab;
static void km_add(const char *name, void *fn) {
    if (g_km_ntab < (int)(sizeof g_km_tab / sizeof *g_km_tab)) g_km_tab[g_km_ntab++] = (km_entry){name, fn};
    else runtime_fail("ksa_movie.c: entry table full");
}
#define HLE_FORCE(sym, why, ret, fn, ...) \
    static ret fn(__VA_ARGS__); __attribute__((constructor)) static void fn##_entry(void) { km_add(sym, (void *)fn); } static ret fn(__VA_ARGS__)

#define MD_NIN 4                  /* input buffers */
#define MD_INCAP (4u << 20)       /* 4 MB per input buffer */
#define MD_NOUT 64                /* output slots, at most (a Vorbis decoder's count) */
#define MD_NOUT_AAC 32            /* an AAC decoder's output slots: more overflowed a game's 32-entry ring (hle_movie.c:563-565) */
#define MD_NOUT_VIDEO 16          /* a video decoder's output slots (hle_movie.c:566-569) */
#define MD_NO_INPUT 0x1011        /* SDK: no free input */
#define MD_NO_OUTPUT 0x100e       /* SDK: no output ready */
#define MD_BAD_ARG 0x100b
#define MD_NO_IMPL 0x1000         /* the SDK's answer when the decoder has no implementation object */
#define MD_STALE_NS 250000000ull  /* how long an input the client held across a flush stays withheld */
#define MD_START_NS 2000000ull    /* "input available" after Start */
#define MD_LOST_NS 1000000000ull  /* a codec that does not end the stream this long after the end-of-stream packet: ended */
#define MD_WAIT_US 4000           /* the pump thread's wait for a codec output */
#define MD_AUDIO_WAIT_US 2000     /* an audio caller's wait for a codec output, once per call */
#define MD_FMT_PCM16 1
#define MD_FMT_NV12 4
#define MD_MODE_CPU 1
#define MD_TYPE_AVC 1
#define MD_TYPE_VP8 2
#define MD_TYPE_VP9 3
#define MD_TYPE_AAC 4
#define MD_TYPE_VORBIS 5
#define MD_FLAG_EOS 4u            /* MediaCodec BUFFER_FLAG_END_OF_STREAM, in and out */
#define MD_PCM_CAP (8192 * 8 * 2) /* bytes per audio output: a Vorbis bound (hle_movie.c:68) */
#define MD_PF 64                  /* packets whose flags are kept until their output comes (Dec.pf) */
enum { EV_INPUT, EV_OUTPUT, EV_FORMAT, EV_ERROR };
#define EVB(e) (1u << (e))

static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec; }

/* A host lock a guest thread may wait for: the virtual core is given up while it waits, as nxnative's dm_host_lock
   (hle_movie.c:165-168: a signaller's handoff must not wait for a thread blocked on the decoder's lock) */
static void lock_guest(pthread_mutex_t *m) {
    if (!pthread_mutex_trylock(m)) return;
    int away = runtime_core_away();
    pthread_mutex_lock(m);
    runtime_core_back(&away);
}

/* ---------- the SDK's own functions (guest code: called on guest threads only) ---------- */
static struct {
    void (*signal)(void *ev);
    void (*set_data)(void *buf, void *data, size_t cap);
    void (*set_range)(void *buf, int off, int size);
    void *(*data)(const void *buf);
    size_t (*cap)(const void *buf);
    size_t (*size)(const void *buf);
    void (*set_i32)(void *md, const char *k, int v);
    void (*set_rect)(void *md, const char *k, int l, int t, int r, int b);
    bool (*find_i32)(const void *md, const char *k, int *v);
    bool (*find_i64)(const void *md, const char *k, int64_t *v);
    bool (*find_buf)(const void *md, const char *k, void **buf);
    bool (*find_str)(const void *md, const char *k, const char **v);
    int (*count)(const void *md);
    void (*del)(void *p);
    void *vt;
} G;
static void *msym(const char *n) {
    void *p = runtime_symbol(n);
    if (!p) { LOG("[RED] missing SDK symbol %s", n); runtime_fail("movie decoder: guest symbol missing"); }
    return p;
}
static void md_syms_once(void) {   /* at the first constructor: the modules are loaded and relocated by then */
    uint8_t *vt = msym("_ZTVN5movie7DecoderE"); G.vt = vt + 0x10;
    G.set_data = msym("_ZN5movie6Buffer18SetDataAndCapacityEPvm");
    G.set_range = msym("_ZN5movie6Buffer8SetRangeEii");
    G.data = msym("_ZNK5movie6Buffer4DataEv");
    G.cap = msym("_ZNK5movie6Buffer8CapacityEv");
    G.size = msym("_ZNK5movie6Buffer4SizeEv");
    G.set_i32 = msym("_ZN5movie9MediaData8SetInt32EPKci");
    G.set_rect = msym("_ZN5movie9MediaData7SetRectEPKciiii");
    G.find_i32 = msym("_ZNK5movie9MediaData9FindInt32EPKcPi");
    G.find_i64 = msym("_ZNK5movie9MediaData9FindInt64EPKcPl");
    G.find_buf = msym("_ZNK5movie9MediaData10FindBufferEPKcPPNS_6BufferE");
    G.find_str = msym("_ZNK5movie9MediaData10FindStringEPKcPS2_");
    G.count = runtime_symbol("_ZNK5movie9MediaData12CountEntriesEv");   /* only for the Configure log */
    G.del = runtime_symbol("_ZdlPv");   /* main's operator delete, as subsdk0's own D0 binds it (load order) */
    G.signal = msym("_ZN2nn2os11SignalEventEPNS0_9EventTypeE");
}
static void md_syms(void) { static pthread_once_t once = PTHREAD_ONCE_INIT; pthread_once(&once, md_syms_once); }
/* host_safe_read goes through one process-wide pipe, which two threads must not use at once */
static int safe_read(const void *a, void *out, size_t n) {
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mu); int ok = host_safe_read((uint64_t)(uintptr_t)a, out, n); pthread_mutex_unlock(&mu);
    return ok;
}
/* An EventType pointer that can be signalled: 8-byte aligned and readable (hle_movie.c:144-148) */
static int ev_ok(const void *p) { uint64_t w; uintptr_t a = (uintptr_t)p; return a >= 0x10000 && !(a & 7) && safe_read(p, &w, sizeof w); }

/* ---------- decoder state ---------- */
typedef struct {
    int used;       /* taken: being filled, queued for the client or held by it */
    int has;        /* an output is in it (a picture, PCM, or nothing for an end-of-stream output) */
    int blank;      /* the output has no data of its own: black NV12 (Y 16, UV 128) or silent PCM of `bytes` */
    int cli;        /* acquired by the client and not released */
    int64_t pts; uint32_t flags;
    uint8_t *frm; size_t cap, bytes;   /* decoded data (allocated at first use, never moved after) */
#if defined(TOTK_GAME_SW5)
    int rnd;        /* mode 2: written into the client's texture, given back by sw5_rendered or the client's release */
#endif
} Slot;

typedef struct Dec Dec;
/* A backend decodes packets into output slots. The pump calls it holding dmu, never mu.
   send: 1 = taken, one output expected; 2 = taken, no output expected; 0 = not now (the codec's input is full); -1 = dropped.
   take: 1 = an output in the slot (*pts); 3 = an output, and the stream ended after it; 2 = the stream ended; 0 = none now. */
enum { SEND_DROPPED = -1, SEND_LATER = 0, SEND_OUTPUT = 1, SEND_NONE = 2 };
enum { TAKE_NONE = 0, TAKE_OUTPUT = 1, TAKE_END = 2, TAKE_OUTPUT_END = 3 };
typedef struct {
    const char *name;
    int (*open)(Dec *d);   /* 0, or -1 when the codec cannot be made (the stub takes over) */
    int (*send)(Dec *d, const uint8_t *p, int n, int64_t pts, int eos);
    int (*take)(Dec *d, Slot *s, int64_t *pts, int wait_us);
    void (*flush)(Dec *d);
    void (*close)(Dec *d);
    int blocking;          /* its calls may wait: a guest caller gives its virtual core up around them */
} Backend;

struct Dec {
    void **self;                                   /* the guest's movie::Decoder: +0 the library's vtable, +8 this */
    pthread_mutex_t mu; pthread_cond_t idle;       /* mu: queues, slots, events, refs; idle: refs or delivering fell */
    pthread_mutex_t dmu;                           /* one pump at a time: packets reach the backend in order */
    pthread_mutex_t pkm; pthread_cond_t pkc; pthread_t pk; int pk_go, pk_quit, pk_on, pk_poll;   /* the video pump thread */
    int type, fmt, mode, nout, audio;
    void **evc; void *ev[4];                       /* the client's DecoderEvents, and what each entry held at registration */
    int w, h, fmt_sent, started, in_eos, seen_packet;   /* in_eos: an end-of-stream packet was sent; no input until Flush / Stop */
    uint8_t *in[MD_NIN]; int infree[MD_NIN], ninfree, inown[MD_NIN]; uint64_t instale[MD_NIN];
    Slot out[MD_NOUT]; int outq[MD_NOUT], noutq;
    int nrel;                                      /* the first nrel of outq are the client's to acquire (all but paced ones) */
    uint64_t pace_t0; int64_t pace_pts0;           /* KSA_MOVIE_PACE: host time and time of the first output handed over */
    struct { int64_t pts; uint32_t flags; int live; } pf[MD_PF]; unsigned pf_n;   /* packets that owe an output: time, flags (mu) */
    struct { int in, off, size; int64_t pts; uint32_t flags; } pend[MD_NIN]; int npend;   /* packets waiting for the backend */
    unsigned events; uint64_t in_wake;             /* EVB bits to signal on a guest thread; when "input available" is due */
    int refs, delivering;                          /* entries / ticks using it; signals in flight */
    const Backend *be; int be_open, inflight, be_eos, eos_owed, cut;
    int64_t eos_pts; uint32_t eos_flags; uint64_t last_progress, frames;
    int ch, rate; uint8_t *csd[2]; int csd_n[2];   /* audio: Configure's channel count, rate, csd-0 (AudioSpecificConfig) / csd-1 */
    int sbr;                                       /* audio: csd-0 is AAC SBR / PS (set in Configure under dmu, read without it) */
#if defined(TOTK_GAME_KSA)
    uint8_t sps[512], pps[512]; int nsps, npps, ps_dirty;   /* H.264 parameter sets (Configure's csd-0 / csd-1 / avcc, in-band) */
    int nal_len;                                   /* H.264: the avcc record's NAL length size (1, 2 or 4); 0 without avcc (dmu) */
    int cs_known, cs_709, cs_full;                 /* the decoder's colour matrix and range, when it declares them */
#endif
    int64_t sq[64]; unsigned sq_head, sq_tail; int s_eos;   /* stub: times of the packets taken, end of stream sent */
#if defined(TOTK_GAME_KSA)
    OH_AVCodec *oc; int oc_csd, oc_desc, oc_stride, oc_slice, oc_pw, oc_ph, oc_left, oc_top, oc_adts;   /* avcodec */
    int oc_wait_idr, oc_eos_in;                    /* avcodec H.264: no packet before the first IDR (Start, Flush); EOS pushed */
    struct oh_vq *vq;                              /* avcodec H.264: the buffers the decoder's callbacks hand over (oh_vq_*) */
    unsigned long oc_in, oc_idr, oc_pics, oc_changes, oc_later, oc_errs;   /* avcodec H.264: counts for the periodic line */
    uint8_t *au; size_t aucap;                     /* avcodec: the packet as Annex B, or an AAC frame behind an ADTS header */
    int adts_wrap, adts_prof, adts_fi, adts_cc;    /* avcodec AAC: raw frames given a 7-byte ADTS header (oh_audio_send) */
#endif
#if defined(TOTK_GAME_SW5)
    struct sw5_be *sw5;                            /* sw5_movie_be.c: the codec's state, from the backend's open to its close (dmu) */
    int sw5_cs, sw5_full;                          /* VP9: the last picture's colour space (vpx_color_space_t) and range, for md_format */
    int tex_rel, red_tex;                          /* mode 2: the client released a rendered slot itself (sw5_rendered; mu) */
    pthread_mutex_t texmu; uint8_t *bgra; size_t bgra_cap;   /* mode 2: one texture write at a time, the BGRA copy */
    uint64_t tex_n, tex_ns, tex_max;               /* mode 2: texture writes and their time, for the destroy line (texmu) */
    unsigned long delivered, wd_seen; int wd_pend; unsigned wd_red;   /* signal rounds; the watchdog's last look (mu) */
#endif
    uint64_t dec_n, dec_ns, dec_max; unsigned long ncall[24]; int red;
};

#define MD_MAX 16
static Dec *g_dec[MD_MAX]; static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int g_ndec, g_playing;              /* decoders; started video decoders */
static _Atomic int64_t g_cut_pts = -1;             /* KSA_MOVIE_MAX_FRAMES: where the video stream was cut */
int ksa_movie_active(void) { return atomic_load_explicit(&g_playing, memory_order_relaxed) > 0; }

static int md_trace_all(void) { static int on = -1; if (on < 0) on = getenv("KSA_MOVIE_TRACE") != NULL; return on; }
/* the first 12 calls of each kind one by one, then every 2^k-th (KSA_MOVIE_TRACE=1: every call, with thread and decoder) */
#define MD_TRACE(d, slot, fmt, ...) do { unsigned long n_ = ++(d)->ncall[slot]; \
    if (md_trace_all()) LOG("[%p] [%p] " fmt, (void *)pthread_self(), (void *)(d), ##__VA_ARGS__); \
    else if (n_ <= 12 || !(n_ & (n_ - 1))) LOG("%s " fmt, (d)->audio ? "audio" : "video", ##__VA_ARGS__); } while (0)
static int max_frames(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("KSA_MOVIE_MAX_FRAMES"); v = e && atoi(e) > 0 ? atoi(e) : 0;
                 if (v) LOG("KSA_MOVIE_MAX_FRAMES=%d: both streams end after %d pictures (testing)", v, v); }
    return v;
}
/* AudioSpecificConfig object type 5 (SBR) or 29 (PS); cached by Configure, as GetOutputBufferSize holds no lock */
static int asc_sbr(const uint8_t *asc, int n) { return n > 0 && ((asc[0] >> 3) == 5 || (asc[0] >> 3) == 29); }
static int aac_sbr(const Dec *d) { return __atomic_load_n(&d->sbr, __ATOMIC_RELAXED); }
/* one AAC frame of PCM16: 1024 samples per channel, 2048 with SBR (hle_movie.c:816-822) */
static size_t aac_frame_bytes(const Dec *d) { return (size_t)1024 * (aac_sbr(d) ? 2 : 1) * (d->ch > 0 ? d->ch : 2) * 2; }

/* ---------- events: recorded anywhere, signalled on guest threads ---------- */
/* The SDK reads the client's entry each time it signals, skipping a null one; one that is no longer an event falls back to
   what it held at registration (hle_movie.c:149-160) */
static void md_event(Dec *d, int i) {
    void *p = NULL;
    if (d->evc && !safe_read(&d->evc[i], &p, sizeof p)) p = NULL;
    void *live = p;
    if (!p || !ev_ok(p)) p = d->ev[i];
    if (p) G.signal(p);
    else if (live) { static _Atomic int red; if (red++ < 8) LOG("[RED] decoder %p event %d not delivered: the client's entry %p is not an event", (void *)d, i, live); }
}
/* Signal what is pending, in the order format, input, output, error. Nothing while stopped: the game takes its events apart
   right after Stop (hle_movie.c:196). Called on a guest thread holding a reference, with no lock. */
static void md_deliver(Dec *d) {
    uint64_t now = now_ns();
    lock_guest(&d->mu);
    if (d->in_wake && now >= d->in_wake) { d->in_wake = 0; if (d->started) d->events |= EVB(EV_INPUT); }
    unsigned bits = d->started ? d->events : 0;
    d->events &= ~bits;
    if (bits) d->delivering++;
#if defined(TOTK_GAME_SW5)
    if (bits) d->delivered++;   /* the watchdog's measure (sw5_movie_be.c sw5_watch) */
#endif
    pthread_mutex_unlock(&d->mu);
    if (!bits) return;
    static const int order[4] = {EV_FORMAT, EV_INPUT, EV_OUTPUT, EV_ERROR};
    for (int k = 0; k < 4; k++) if (bits & EVB(order[k])) md_event(d, order[k]);
    lock_guest(&d->mu);
    if (!--d->delivering) pthread_cond_broadcast(&d->idle);
    pthread_mutex_unlock(&d->mu);
}
/* The host decoder of a guest object, with a reference: it is not freed until md_put */
static Dec *md_get(void **self) {
    if (!self) return NULL;
    Dec *d = NULL;
    lock_guest(&g_lock);
    for (int i = 0; i < MD_MAX; i++) if (g_dec[i] && g_dec[i]->self == self) { d = g_dec[i]; break; }
    if (d) { lock_guest(&d->mu); d->refs++; pthread_mutex_unlock(&d->mu); }
    pthread_mutex_unlock(&g_lock);
    return d;
}
static void md_unref(Dec *d) {
    lock_guest(&d->mu);
    if (!--d->refs) pthread_cond_broadcast(&d->idle);
    pthread_mutex_unlock(&d->mu);
}
/* Every decoder in the table, each with a reference (g_lock, then each one's mu) */
static int md_all(Dec **list) {
    int n = 0;
    lock_guest(&g_lock);
    for (int i = 0; i < MD_MAX; i++) if (g_dec[i]) { Dec *d = g_dec[i]; lock_guest(&d->mu); d->refs++; pthread_mutex_unlock(&d->mu); list[n++] = d; }
    pthread_mutex_unlock(&g_lock);
    return n;
}
/* The end of every entry: what the call (or the pump meanwhile) made pending is signalled on this guest thread, and so is
   every other decoder's (the tick's delivery, without its audio pump): a video decoder's results then go out with the audio
   player's frequent calls instead of waiting for a call on that decoder or for the next present */
static void md_put(Dec *d) {
    md_deliver(d);
    if (atomic_load_explicit(&g_ndec, memory_order_relaxed) > 1) {
        Dec *list[MD_MAX]; int n = md_all(list);
        for (int k = 0; k < n; k++) { if (list[k] != d) md_deliver(list[k]); md_unref(list[k]); }
    }
    md_unref(d);
}

/* ---------- H.264 parameter sets and Annex B (hle_movie_avc.c:95-123) ---------- */
#if defined(TOTK_GAME_KSA)   /* Kirby's H.264 (OH_AVCodec takes Annex B with the parameter sets in band) */
static void keep_ps(Dec *d, const uint8_t *nal, size_t n) {   /* a parameter set NAL unit (without start code) */
    int t = nal[0] & 31; uint8_t *dst = t == 7 ? d->sps : d->pps; int *dn = t == 7 ? &d->nsps : &d->npps;
    if (n > sizeof d->sps) { if (!d->red++) LOG("[RED] AVC parameter set of %zu bytes, too long", n); return; }
    if ((size_t)*dn == n && !memcmp(dst, nal, n)) return;
    memcpy(dst, nal, n); *dn = (int)n; d->ps_dirty = 1;
}
/* walk the NAL units of p; fn gets each unit without its prefix. len_size 1, 2 or 4: lengths of that size, as the avcc
   record says (a 4-byte-length packet whose first unit is 256-511 bytes starts 00 00 01 and would pass for Annex B); 0 (no
   avcc): Annex B start codes when p starts with one, else 4-byte lengths. Zero bytes before a start code (a 4-byte start
   code's first byte, trailing_zero_8bits) are not part of the unit */
static size_t next_sc(const uint8_t *p, size_t n, size_t i) { for (; i + 3 <= n; i++) if (!p[i] && !p[i + 1] && p[i + 2] == 1) return i; return n; }
static int annexb(const uint8_t *p, size_t n) { size_t s = next_sc(p, n, 0); return s < n && s <= 1; }
/* whether lengths of ls bytes walk p exactly to its end */
static int lengths_cover(const uint8_t *p, size_t n, size_t ls) {
    size_t i = 0;
    while (i + ls <= n) {
        size_t len = 0; for (size_t j = 0; j < ls; j++) len = len << 8 | p[i + j];
        i += ls; if (!len || len > n - i) return 0; i += len;
    }
    return i == n;
}
static void each_nal(const uint8_t *p, size_t n, int len_size, void (*fn)(void *, const uint8_t *, size_t), void *ctx) {
    size_t s = len_size ? n : next_sc(p, n, 0);
    /* Kirby's movie library hands the decoder Annex B packets (start codes) although its avcC record says 4-byte lengths
       (ksa-a11-sw: a 2302-byte first packet starting 00 00 00 01, read as lengths, gave a 49-byte packet; neither H.264
       decoder made a picture of the cut-up stream). A packet the lengths do not walk exactly is read by its start codes. */
    if (len_size && annexb(p, n) && !lengths_cover(p, n, (size_t)len_size)) s = next_sc(p, n, 0);
    if (s < n && s <= 1) {
        while (s < n) {
            size_t b = s + 3, e = next_sc(p, n, b), end = e;
            while (end > b && !p[end - 1]) end--;
            if (end > b) fn(ctx, p + b, end - b);
            s = e;
        }
        return;
    }
    size_t ls = len_size ? (size_t)len_size : 4;
    for (size_t i = 0; i + ls <= n;) {
        size_t len = 0; for (size_t j = 0; j < ls; j++) len = len << 8 | p[i + j];
        i += ls;
        if (!len || len > n - i) break;
        fn(ctx, p + i, len); i += len;
    }
}
static void ps_only(void *ctx, const uint8_t *nal, size_t n) { int t = nal[0] & 31; if (t == 7 || t == 8) keep_ps(ctx, nal, n); }
/* AVCDecoderConfigurationRecord: version, profile, compatibility, level, NAL length size - 1, SPS count (low 5 bits) and
   16-bit-length SPS, PPS count and 16-bit-length PPS */
static void avc_avcc(Dec *d, const uint8_t *p, size_t n) {
    if (n < 7 || p[0] != 1) { if (!d->red++) LOG("[RED] unrecognized avcC record (%zu bytes, version %d)", n, n ? p[0] : -1); return; }
    d->nal_len = (p[4] & 3) + 1;   /* lengthSizeMinusOne (low 2 bits): the packets' NAL length size, 1, 2 or 4 bytes */
    size_t i = 5;
    for (int set = 0; set < 2 && i < n; set++) {
        int cnt = set ? p[i] : p[i] & 31; i++;
        for (int k = 0; k < cnt && i + 2 <= n; k++) { size_t len = (size_t)p[i] << 8 | p[i + 1]; i += 2; if (len > n - i) return; if (len) keep_ps(d, p + i, len); i += len; }
    }
}
#endif

/* ---------- backend "stub": black pictures and silence with the packets' times ---------- */
static int stub_open(Dec *d) { d->sq_head = d->sq_tail = 0; d->s_eos = 0; return 0; }
static int stub_send(Dec *d, const uint8_t *p, int n, int64_t pts, int eos) {
    (void)p;
    if (eos) d->s_eos = 1;
    if (n <= 0) return SEND_NONE;
    if (d->sq_tail - d->sq_head >= 64) return SEND_LATER;
    d->sq[d->sq_tail++ & 63] = pts;
    return SEND_OUTPUT;
}
static int stub_take(Dec *d, Slot *s, int64_t *pts, int wait_us) {
    (void)wait_us;
    if (d->sq_head != d->sq_tail) {
        *pts = d->sq[d->sq_head++ & 63];
        s->blank = 1; s->bytes = d->audio ? aac_frame_bytes(d) : 0;
        return TAKE_OUTPUT;
    }
    if (d->s_eos) { d->s_eos = 0; return TAKE_END; }
    return TAKE_NONE;
}
static void stub_flush(Dec *d) { stub_open(d); }
static void stub_close(Dec *d) { stub_open(d); }
static const Backend BE_STUB = {"stub", stub_open, stub_send, stub_take, stub_flush, stub_close, 0};

#if defined(TOTK_GAME_SW5)   /* Samurai Warriors 5's backends (VP9, Vorbis) and its native-texture output */
#define KSA_MOVIE_BACKENDS 1
#include "sw5_movie_be.c"
#endif

/* ---------- backend "avcodec": OH_VideoDecoder (H.264) and OH_AudioCodec (AAC), synchronous buffer mode ---------- */
#if defined(TOTK_GAME_KSA)
static void oh_red(Dec *d, const char *what, int e) { if (d->red++ < 4) LOG("[RED] %s %s: OH_AVErrCode %d", d->audio ? "OH_AudioCodec" : "OH_VideoDecoder", what, e); }
/* The decoder's picture layout: stride and slice height of its NV12 buffers, the picture size and crop, its colour matrix */
static void oh_video_desc(Dec *d) {
    OH_AVFormat *f = OH_VideoDecoder_GetOutputDescription(d->oc);
    if (!f) return;
    int32_t v = 0, mc = -1, range = 0;
    d->oc_stride = OH_AVFormat_GetIntValue(f, OH_MD_KEY_VIDEO_STRIDE, &v) && v > 0 ? v : 0;
    d->oc_slice = OH_AVFormat_GetIntValue(f, OH_MD_KEY_VIDEO_SLICE_HEIGHT, &v) && v > 0 ? v : 0;
    d->oc_pw = OH_AVFormat_GetIntValue(f, OH_MD_KEY_VIDEO_PIC_WIDTH, &v) && v > 0 ? v : OH_AVFormat_GetIntValue(f, OH_MD_KEY_WIDTH, &v) && v > 0 ? v : 0;
    d->oc_ph = OH_AVFormat_GetIntValue(f, OH_MD_KEY_VIDEO_PIC_HEIGHT, &v) && v > 0 ? v : OH_AVFormat_GetIntValue(f, OH_MD_KEY_HEIGHT, &v) && v > 0 ? v : 0;
    d->oc_left = OH_AVFormat_GetIntValue(f, OH_MD_KEY_VIDEO_CROP_LEFT, &v) && v > 0 ? v : 0;
    d->oc_top = OH_AVFormat_GetIntValue(f, OH_MD_KEY_VIDEO_CROP_TOP, &v) && v > 0 ? v : 0;
    int has_mc = OH_AVFormat_GetIntValue(f, OH_MD_KEY_MATRIX_COEFFICIENTS, &mc);
    OH_AVFormat_GetIntValue(f, OH_MD_KEY_RANGE_FLAG, &range);
    OH_AVFormat_Destroy(f);
    if (has_mc && mc != MATRIX_COEFFICIENT_UNSPECIFIED) { d->cs_known = 1; d->cs_709 = mc == MATRIX_COEFFICIENT_BT709; d->cs_full = range != 0; }
    d->oc_desc = 1;
    static int logged; if (!logged++) LOG("OH_VideoDecoder output: stride %d slice height %d picture %dx%d crop at %d,%d, matrix %d range %d",
                                          d->oc_stride, d->oc_slice, d->oc_pw, d->oc_ph, d->oc_left, d->oc_top, has_mc ? mc : -1, range);
}
/* KSA_MOVIE_VDEC: "sw" (the default) the software H.264 decoder (OH_AVCapability category SOFTWARE; on this SDK
   OH.Media.Codec.Decoder.Video.AVC), "hw" the hardware one, either falling back to the other when absent. The hardware
   OMX.hisi decoder's NV12 buffers read on the CPU showed horizontal bands of an older picture (ksa-a12-hw2 t82: the
   buffer mode's output seen through stale cache lines), where the software decoder's same moment was clean (ksa-a12-sw
   t82); 1080p30 H.264 in software keeps up (ksa-a12-sw: 1,386 pictures for 1,386 packets, no error). */
static int oh_video_sw(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("KSA_MOVIE_VDEC"); v = !(e && !strcmp(e, "hw")); }
    return v;
}
/* The H.264 decoder runs in callback mode. Synchronous mode (OH_MD_KEY_ENABLE_SYNC_MODE, API 20) gave no picture on this
   phone (2026-11-30): the software decoder refuses the key ("FCodec Configure: Set parameter failed: enable_sync_mode,
   unsupport key", ksa-a9-t2) and so never answers QueryOutputBuffer, and the hardware OMX.hisi decoder took 1,335 packets
   with no picture either (ksa-a9-t1). The callbacks (the decoder's own threads) only queue the buffers they hand over;
   the pump takes them, as it took them from the synchronous queries. The AAC decoder stays synchronous: it works. */
enum { OH_VQ_N = 64 };
typedef struct { uint32_t idx; OH_AVBuffer *buf; } oh_vq_ent;
struct oh_vq {
    pthread_mutex_t m; pthread_cond_t c;
    oh_vq_ent in[OH_VQ_N], out[OH_VQ_N]; unsigned in_h, in_t, out_h, out_t;
    int changed, err; unsigned long nerr;
};
static void oh_vq_error(OH_AVCodec *c, int32_t e, void *u) {
    (void)c; struct oh_vq *q = u; pthread_mutex_lock(&q->m); q->err = e; q->nerr++; pthread_cond_broadcast(&q->c); pthread_mutex_unlock(&q->m);
}
static void oh_vq_format(OH_AVCodec *c, OH_AVFormat *f, void *u) {
    (void)c; (void)f; struct oh_vq *q = u; pthread_mutex_lock(&q->m); q->changed++; pthread_cond_broadcast(&q->c); pthread_mutex_unlock(&q->m);
}
static void oh_vq_input(OH_AVCodec *c, uint32_t i, OH_AVBuffer *b, void *u) {
    (void)c; struct oh_vq *q = u; pthread_mutex_lock(&q->m);
    if (q->in_t - q->in_h < OH_VQ_N) q->in[q->in_t++ % OH_VQ_N] = (oh_vq_ent){i, b};
    pthread_cond_broadcast(&q->c); pthread_mutex_unlock(&q->m);
}
static void oh_vq_output(OH_AVCodec *c, uint32_t i, OH_AVBuffer *b, void *u) {
    (void)c; struct oh_vq *q = u; pthread_mutex_lock(&q->m);
    if (q->out_t - q->out_h < OH_VQ_N) q->out[q->out_t++ % OH_VQ_N] = (oh_vq_ent){i, b};
    pthread_cond_broadcast(&q->c); pthread_mutex_unlock(&q->m);
}
/* after a Flush the indices handed over before it are void; the decoder hands its inputs over again after Start */
static void oh_vq_clear(struct oh_vq *q) { pthread_mutex_lock(&q->m); q->in_h = q->in_t = q->out_h = q->out_t = 0; q->changed = 0; pthread_mutex_unlock(&q->m); }
static int oh_video_open(Dec *d) {
    if (d->type != MD_TYPE_AVC) { LOG("[RED] avcodec: decoder type %d is not H.264, the stub decodes it", d->type); return -1; }
    OH_AVCodecCategory want = oh_video_sw() ? SOFTWARE : HARDWARE;
    OH_AVCapability *cap = OH_AVCodec_GetCapabilityByCategory(OH_AVCODEC_MIMETYPE_VIDEO_AVC, false, want);
    if (!cap) cap = OH_AVCodec_GetCapabilityByCategory(OH_AVCODEC_MIMETYPE_VIDEO_AVC, false, want == SOFTWARE ? HARDWARE : SOFTWARE);
    const char *name = cap ? OH_AVCapability_GetName(cap) : NULL;
    OH_AVCodec *c = name ? OH_VideoDecoder_CreateByName(name) : NULL;
    int hw = c != NULL && OH_AVCapability_IsHardware(cap);
    if (!c) { c = OH_VideoDecoder_CreateByMime(OH_AVCODEC_MIMETYPE_VIDEO_AVC); name = NULL; }
    if (!c) { LOG("[RED] OH_VideoDecoder: no H.264 decoder"); return -1; }
    if (!d->vq) {
        d->vq = calloc(1, sizeof *d->vq);
        if (!d->vq) runtime_fail("movie decoder: callback queue allocation");
        pthread_mutex_init(&d->vq->m, NULL); pthread_cond_init(&d->vq->c, NULL);
    }
    oh_vq_clear(d->vq); d->vq->err = 0; d->vq->nerr = 0;
    OH_AVCodecCallback cb = {oh_vq_error, oh_vq_format, oh_vq_input, oh_vq_output};
    int e = OH_VideoDecoder_RegisterCallback(c, cb, d->vq);
    OH_AVFormat *f = OH_AVFormat_Create();
    OH_AVFormat_SetIntValue(f, OH_MD_KEY_WIDTH, d->w); OH_AVFormat_SetIntValue(f, OH_MD_KEY_HEIGHT, d->h);
    OH_AVFormat_SetIntValue(f, OH_MD_KEY_PIXEL_FORMAT, AV_PIXEL_FORMAT_NV12);
    if (!e) e = OH_VideoDecoder_Configure(c, f);
    OH_AVFormat_Destroy(f);
    if (!e) e = OH_VideoDecoder_Prepare(c);
    if (!e) e = OH_VideoDecoder_Start(c);
    if (e) { oh_red(d, "register callback / configure / prepare / start", e); OH_VideoDecoder_Destroy(c); return -1; }
    d->oc = c; d->oc_csd = 1; d->oc_desc = 0; d->oc_wait_idr = 1; d->oc_eos_in = 0;
    d->oc_in = d->oc_idr = d->oc_pics = d->oc_changes = d->oc_later = d->oc_errs = 0;
    LOG("OH_VideoDecoder %s (%s) %dx%d NV12, callback buffer mode", name ? name : "by MIME type", name ? (hw ? "hardware" : "software") : "default", d->w, d->h);
    return 0;
}
/* every 30 picture packets: what went in and what came out (the decoder's own errors do not reach oh_red's first four) */
static void oh_video_stats(Dec *d, const char *when) {
    LOG("OH_VideoDecoder %s: %lu packets in (%lu IDR), %lu pictures out, %lu stream changes, %lu input waits, %lu errors",
        when, d->oc_in, d->oc_idr, d->oc_pics, d->oc_changes, d->oc_later, d->oc_errs);
}
static int oh_video_push(Dec *d, const uint8_t *p, size_t n, int64_t pts, uint32_t flags) {
    struct oh_vq *q = d->vq;
    pthread_mutex_lock(&q->m);
    if (q->in_h == q->in_t) { pthread_mutex_unlock(&q->m); return SEND_LATER; }   /* no input buffer handed over yet */
    oh_vq_ent in = q->in[q->in_h++ % OH_VQ_N];
    pthread_mutex_unlock(&q->m);
    uint32_t idx = in.idx; OH_AVBuffer *b = in.buf; int e;
    uint8_t *a = b ? OH_AVBuffer_GetAddr(b) : NULL; int32_t cap = b ? OH_AVBuffer_GetCapacity(b) : 0;
    if (!a || (size_t)cap < n) { d->oc_errs++; LOG("[RED] OH_VideoDecoder: input buffer of %d bytes for a %zu-byte packet, packet dropped", cap, n); n = 0; }
    if (n) memcpy(a, p, n);
    OH_AVCodecBufferAttr at = {pts, (int32_t)n, 0, flags};
    int set = b ? OH_AVBuffer_SetBufferAttr(b, &at) : -1;
    if (d->oc_in + d->oc_idr < 3 || set) {   /* the first packets as the decoder gets them: sizes, flags, NAL unit types only */
        char t[120]; int k = 0; unsigned units = 0;
        for (size_t i = 0; i + 4 < n; i++)
            if (!a[i] && !a[i + 1] && !a[i + 2] && a[i + 3] == 1) {
                if (units++ < 24 && k < (int)sizeof t - 8) k += snprintf(t + k, sizeof t - (size_t)k, "%d ", a[i + 4] & 31);
                i += 3;
            }
        if (!k) snprintf(t, sizeof t, "none");
        LOG("OH_VideoDecoder input: %zu bytes (buffer %d), time %lld, flags %#x, %u NAL units: types %s; SetBufferAttr %d",
            n, cap, (long long)pts, flags, units, t, set);
    }
    e = OH_VideoDecoder_PushInputBuffer(d->oc, idx);
    if (e) { d->oc_errs++; oh_red(d, "PushInputBuffer", e); return SEND_DROPPED; }
    return 1;
}
typedef struct { Dec *d; size_t len; int picture, idr; } au_ctx;
static void au_grow(Dec *d, size_t need) {
    if (need <= d->aucap) return;
    d->aucap = need * 2; d->au = realloc(d->au, d->aucap);
    if (!d->au) runtime_fail("movie decoder: packet buffer allocation");
}
/* a NAL unit into the Annex B packet; parameter sets are kept and go in front of each IDR packet (oh_video_send) */
static void au_add(void *ctx, const uint8_t *nal, size_t n) {
    au_ctx *c = ctx; Dec *d = c->d; int t = nal[0] & 31;
    if (t == 7 || t == 8) { keep_ps(d, nal, n); return; }
    if (t == 9) return;   /* access unit delimiter */
    if (t >= 1 && t <= 5) c->picture = 1;
    if (t == 5) c->idr = 1;
    au_grow(d, c->len + 4 + n);
    uint8_t *o = d->au + c->len; o[0] = 0; o[1] = 0; o[2] = 0; o[3] = 1;
    memcpy(o + 4, nal, n); c->len += 4 + n;
}
/* OpenHarmony's H.264 decoders take the parameter sets in band: the first input after Start (and after a Flush) is an IDR
   packet with SPS and PPS in front of it, flagged SYNC_FRAME (the video decoding guide; FFmpeg's ohdec.c does the same).
   Handing them over instead as a CODEC_DATA buffer with no picture, as nxnative's VideoToolbox host does out of band,
   left the hardware decoder discarding every packet (ksa-movie1: 1390 packets in, only the end-of-stream output out).
   The game's packets carry flags 0, the first key frame included, so the IDR is found from the NAL unit types. Packets
   before the first IDR are not sent: the decoder could not decode them. */
static int oh_video_send(Dec *d, const uint8_t *p, int n, int64_t pts, int eos) {
    if (d->oc_eos_in) return SEND_NONE;   /* nothing after the end of stream until a Flush */
    au_ctx c = {d, 0, 0, 0};
    if (n >= 4 && d->oc_in + d->oc_idr < 3)   /* the packet as the game gave it: its size and its first length field (a number) */
        LOG("OH_VideoDecoder packet: %d bytes, NAL length size %d, first field %u, Annex B start code %s", n, d->nal_len,
            (unsigned)p[0] << 24 | (unsigned)p[1] << 16 | (unsigned)p[2] << 8 | p[3], annexb(p, (size_t)n) ? "yes" : "no");
    if (n > 0) each_nal(p, (size_t)n, d->nal_len, au_add, &c);
    d->ps_dirty = 0;
    if (c.picture && !c.idr && d->oc_wait_idr) { if (!eos) return SEND_NONE; c.len = 0; c.picture = 0; }
    if (c.idr) {
        if (!d->nsps || !d->npps) { if (!d->red++) LOG("[RED] OH_VideoDecoder: an IDR before any SPS / PPS (Configure brought none, nor the stream)"); }
        else {
            size_t k = 8 + (size_t)d->nsps + (size_t)d->npps;
            au_grow(d, k + c.len); memmove(d->au + k, d->au, c.len);
            uint8_t *o = d->au;
            o[0] = 0; o[1] = 0; o[2] = 0; o[3] = 1; memcpy(o + 4, d->sps, (size_t)d->nsps); o += 4 + d->nsps;
            o[0] = 0; o[1] = 0; o[2] = 0; o[3] = 1; memcpy(o + 4, d->pps, (size_t)d->npps);
            c.len += k;
        }
    }
    if (!c.len && !eos) return SEND_NONE;   /* parameter sets only */
    uint32_t fl = (eos ? AVCODEC_BUFFER_FLAGS_EOS : AVCODEC_BUFFER_FLAGS_NONE) | (c.idr ? AVCODEC_BUFFER_FLAGS_SYNC_FRAME : 0);
    int r = oh_video_push(d, d->au, c.len, pts, fl);
    if (r == SEND_LATER) { d->oc_later++; return r; }
    if (r != 1) return r;
    if (c.idr) { d->oc_wait_idr = 0; d->oc_idr++; }
    if (eos) { d->oc_eos_in = 1; oh_video_stats(d, "at the end of stream"); }
    if (c.picture && ++d->oc_in % 30 == 0 && d->oc_in <= 300) oh_video_stats(d, "so far");
    return c.picture ? SEND_OUTPUT : SEND_NONE;
}
/* the decoder's NV12 (stride, slice height, crop) into the slot's tight NV12 (stride = width, UV at width * height); a
   smaller picture is padded with black, a larger one cropped */
static void oh_video_copy(Dec *d, Slot *s, const uint8_t *src, size_t size) {
    int w = d->w, h = d->h; size_t need = (size_t)w * h * 3 / 2;
    if (s->cap < need) { free(s->frm); s->frm = malloc(need); s->cap = s->frm ? need : 0; }
    s->blank = 1; s->bytes = need;
    if (!s->frm || !src) return;
    size_t stride = (size_t)(d->oc_stride ? d->oc_stride : w), slice = (size_t)(d->oc_slice ? d->oc_slice : h);
    int pw = d->oc_pw ? d->oc_pw : w, ph = d->oc_ph ? d->oc_ph : h, cw = pw < w ? pw : w, chh = ph < h ? ph : h;
    size_t y0 = (size_t)d->oc_top * stride + (size_t)d->oc_left, uv0 = stride * slice + (size_t)(d->oc_top / 2) * stride + (size_t)(d->oc_left & ~1);
    size_t uvb = (size_t)((cw + 1) & ~1); if (uvb > (size_t)w) uvb = (size_t)w;
    int uvr = (chh + 1) / 2 < h / 2 ? (chh + 1) / 2 : h / 2;
    if (chh <= 0 || cw <= 0 || y0 + (size_t)(chh - 1) * stride + (size_t)cw > size || (uvr > 0 && uv0 + (size_t)(uvr - 1) * stride + uvb > size)) {
        static int red; if (!red++) LOG("[RED] OH_VideoDecoder: a %zu-byte picture is smaller than stride %zu x slice %zu (%dx%d): black frame", size, stride, slice, pw, ph);
        return;
    }
    uint8_t *dst = s->frm;
    if (cw < w || chh < h) { memset(dst, 16, (size_t)w * h); memset(dst + (size_t)w * h, 128, (size_t)w * h / 2); }
    for (int r = 0; r < chh; r++) memcpy(dst + (size_t)r * w, src + y0 + (size_t)r * stride, (size_t)cw);
    for (int r = 0; r < uvr; r++) memcpy(dst + (size_t)w * h + (size_t)r * w, src + uv0 + (size_t)r * stride, uvb);
    s->blank = 0;
}
static int oh_video_take(Dec *d, Slot *s, int64_t *pts, int wait_us) {
    struct oh_vq *q = d->vq;
    pthread_mutex_lock(&q->m);
    if (q->out_h == q->out_t && wait_us > 0 && !q->changed) {   /* at most one wait for the decoder's next output */
        struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += (long)wait_us * 1000; while (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
        pthread_cond_timedwait(&q->c, &q->m, &ts);
    }
    int changed = q->changed; q->changed = 0;
    unsigned long nerr = q->nerr; int err = q->err; q->nerr = 0;
    int have = q->out_h != q->out_t; oh_vq_ent out = have ? q->out[q->out_h++ % OH_VQ_N] : (oh_vq_ent){0, NULL};
    pthread_mutex_unlock(&q->m);
    if (changed) { d->oc_changes += (unsigned long)changed; oh_video_desc(d); }
    if (nerr) { d->oc_errs += nerr; oh_red(d, "OnError", err); }
    if (!have) return TAKE_NONE;
    uint32_t idx = out.idx; OH_AVBuffer *b = out.buf; int e;
    OH_AVCodecBufferAttr at = {0, 0, 0, 0};
    if (!b || OH_AVBuffer_GetBufferAttr(b, &at) != AV_ERR_OK) {
        e = OH_VideoDecoder_FreeOutputBuffer(d->oc, idx); if (e) { d->oc_errs++; oh_red(d, "FreeOutputBuffer", e); }
        return TAKE_NONE;
    }
    int end = (at.flags & AVCODEC_BUFFER_FLAGS_EOS) != 0;
    if (end && at.size <= 0) { OH_VideoDecoder_FreeOutputBuffer(d->oc, idx); oh_video_stats(d, "drained"); return TAKE_END; }
    if (!d->oc_desc) oh_video_desc(d);
    const uint8_t *a = OH_AVBuffer_GetAddr(b);
    /* the picture's extent is the buffer's: a decoder may report only the visible 1920x1080 NV12 bytes while its planes
       are laid out by stride x slice height (1920 x 1088 here), which the copy's bound check needs */
    int32_t cap = OH_AVBuffer_GetCapacity(b);
    size_t room = cap > at.offset && at.offset >= 0 ? (size_t)(cap - at.offset) : 0;
    if (at.size > 0 && (size_t)at.size > room) room = (size_t)at.size;
    if (!d->oc_pics++) LOG("OH_VideoDecoder first picture: time %lld, size %d, offset %d, buffer %d bytes, flags %#x",
                           (long long)at.pts, at.size, at.offset, cap, at.flags);
    oh_video_copy(d, s, a && at.offset >= 0 ? a + at.offset : NULL, room);
    e = OH_VideoDecoder_FreeOutputBuffer(d->oc, idx); if (e) { d->oc_errs++; oh_red(d, "FreeOutputBuffer", e); }
    *pts = at.pts;
    return end ? TAKE_OUTPUT_END : TAKE_OUTPUT;
}
static int oh_audio_open(Dec *d) {
    if (d->type != MD_TYPE_AAC) { LOG("[RED] avcodec: audio decoder type %d is not AAC, the stub decodes it", d->type); return -1; }
    /* the AudioSpecificConfig from Configure's csd-0, or AAC-LC made from the rate and channel count (hle_movie.c:385-394) */
    static const int rates[] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
    uint8_t asc[64]; int an = d->csd_n[0] > 0 && d->csd_n[0] <= (int)sizeof asc ? d->csd_n[0] : 0;
    if (an) memcpy(asc, d->csd[0], (size_t)an);
    if (an >= 2) {
        int fi = (asc[0] & 7) << 1 | asc[1] >> 7, cc = asc[1] >> 3 & 15;
        if (fi < 13 && d->rate <= 0) d->rate = rates[fi];
        if (cc && cc < 8 && d->ch <= 0) d->ch = cc == 7 ? 8 : cc;
    }
    if (d->rate <= 0) d->rate = 48000;
    if (d->ch <= 0) d->ch = 2;
    if (!an) { int fi = 3; for (int i = 0; i < 13; i++) if (rates[i] == d->rate) fi = i; asc[0] = (uint8_t)(2 << 3 | fi >> 1); asc[1] = (uint8_t)((fi & 1) << 7 | (d->ch & 15) << 3); an = 2; }
    OH_AVCodec *c = OH_AudioCodec_CreateByMime(OH_AVCODEC_MIMETYPE_AUDIO_AAC, false);
    if (!c) { LOG("[RED] OH_AudioCodec: no AAC decoder"); return -1; }
    OH_AVFormat *f = OH_AVFormat_Create();
    OH_AVFormat_SetIntValue(f, OH_MD_KEY_AUD_CHANNEL_COUNT, d->ch); OH_AVFormat_SetIntValue(f, OH_MD_KEY_AUD_SAMPLE_RATE, d->rate);
    /* ksa-movie1: OH_AudioCodec's AAC decoder (FFmpeg) answered every raw frame with "Invalid data found when processing
       input" although the AudioSpecificConfig went in as OH_MD_KEY_CODEC_CONFIG (Kirby's MediaData carries no csd, so the
       config is made from the rate and channels). Raw frames are now handed over behind an ADTS header built from that
       same config, and the decoder is configured for ADTS, which needs no codec config. */
    { int aot = asc[0] >> 3, fi = (asc[0] & 7) << 1 | asc[1] >> 7, cc = asc[1] >> 3 & 15;
      d->adts_wrap = !d->oc_adts; d->adts_prof = aot >= 1 && aot <= 4 ? aot - 1 : 1;
      d->adts_fi = fi < 13 ? fi : 3; d->adts_cc = cc ? cc : d->ch; }
    OH_AVFormat_SetIntValue(f, OH_MD_KEY_AAC_IS_ADTS, 1);
    OH_AVFormat_SetIntValue(f, OH_MD_KEY_AUDIO_SAMPLE_FORMAT, SAMPLE_S16LE);
    OH_AVFormat_SetIntValue(f, OH_MD_KEY_ENABLE_SYNC_MODE, 1);
    int e = OH_AudioCodec_Configure(c, f); OH_AVFormat_Destroy(f);
    if (!e) e = OH_AudioCodec_Prepare(c);
    if (!e) e = OH_AudioCodec_Start(c);
    if (e) { oh_red(d, "configure / prepare / start", e); OH_AudioCodec_Destroy(c); return -1; }
    d->oc = c;
    LOG("OH_AudioCodec AAC: %d channels %d Hz, AudioSpecificConfig %d bytes (object type %d), ADTS %s, PCM16 out", d->ch, d->rate, an, asc[0] >> 3,
        d->adts_wrap ? "headers added to the raw frames" : "in the stream");
    return 0;
}
static int oh_audio_send(Dec *d, const uint8_t *p, int n, int64_t pts, int eos) {
    uint32_t idx = 0;
    int e = OH_AudioCodec_QueryInputBuffer(d->oc, &idx, 0);
    if (e == AV_ERR_TRY_AGAIN_LATER) return SEND_LATER;
    if (e) { oh_red(d, "QueryInputBuffer", e); return SEND_DROPPED; }
    OH_AVBuffer *b = OH_AudioCodec_GetInputBuffer(d->oc, idx);
    uint8_t *a = b ? OH_AVBuffer_GetAddr(b) : NULL; int32_t cap = b ? OH_AVBuffer_GetCapacity(b) : 0;
    if (n < 0) n = 0;
    if (d->adts_wrap && n > 0 && n + 7 < 8192) {   /* a 7-byte ADTS header (no CRC) in front of the raw frame */
        int len = n + 7; au_grow(d, (size_t)len);
        if (d->au) {
            uint8_t *h = d->au;
            h[0] = 0xff; h[1] = 0xf1; h[2] = (uint8_t)(d->adts_prof << 6 | d->adts_fi << 2 | (d->adts_cc >> 2 & 1));
            h[3] = (uint8_t)((d->adts_cc & 3) << 6 | (len >> 11 & 3)); h[4] = (uint8_t)(len >> 3 & 0xff);
            h[5] = (uint8_t)((len & 7) << 5 | 0x1f); h[6] = 0xfc;
            memcpy(h + 7, p, (size_t)n); p = h; n = len;
        }
    }
    if (!a || cap < n) { if (!d->red++) LOG("[RED] OH_AudioCodec: input buffer of %d bytes for a %d-byte packet, packet dropped", cap, n); n = 0; }
    if (n) memcpy(a, p, (size_t)n);
    OH_AVCodecBufferAttr at = {pts, n, 0, eos ? AVCODEC_BUFFER_FLAGS_EOS : AVCODEC_BUFFER_FLAGS_NONE};
    if (b) OH_AVBuffer_SetBufferAttr(b, &at);
    e = OH_AudioCodec_PushInputBuffer(d->oc, idx);
    if (e) { oh_red(d, "PushInputBuffer", e); return SEND_DROPPED; }
    return n > 0 ? SEND_OUTPUT : SEND_NONE;
}
static int oh_audio_take(Dec *d, Slot *s, int64_t *pts, int wait_us) {
    uint32_t idx = 0;
    int e = OH_AudioCodec_QueryOutputBuffer(d->oc, &idx, wait_us);
    if (e == AV_ERR_STREAM_CHANGED) {
        OH_AVFormat *f = OH_AudioCodec_GetOutputDescription(d->oc); int32_t ch = 0, rate = 0;
        if (f) { OH_AVFormat_GetIntValue(f, OH_MD_KEY_AUD_CHANNEL_COUNT, &ch); OH_AVFormat_GetIntValue(f, OH_MD_KEY_AUD_SAMPLE_RATE, &rate); OH_AVFormat_Destroy(f); }
        if ((ch && ch != d->ch) || (rate && rate != d->rate)) LOG("[RED] OH_AudioCodec: output %d channels %d Hz, the client was told %d channels %d Hz", ch, rate, d->ch, d->rate);
        e = OH_AudioCodec_QueryOutputBuffer(d->oc, &idx, 0);
    }
    if (e == AV_ERR_TRY_AGAIN_LATER || e == AV_ERR_STREAM_CHANGED) return TAKE_NONE;
    if (e) { oh_red(d, "QueryOutputBuffer", e); return TAKE_NONE; }
    OH_AVBuffer *b = OH_AudioCodec_GetOutputBuffer(d->oc, idx);
    OH_AVCodecBufferAttr at = {0, 0, 0, 0};
    if (!b || OH_AVBuffer_GetBufferAttr(b, &at) != AV_ERR_OK) { OH_AudioCodec_FreeOutputBuffer(d->oc, idx); return TAKE_NONE; }
    int end = (at.flags & AVCODEC_BUFFER_FLAGS_EOS) != 0;
    if (end && at.size <= 0) { OH_AudioCodec_FreeOutputBuffer(d->oc, idx); return TAKE_END; }
    if (s->cap < MD_PCM_CAP) { free(s->frm); s->frm = malloc(MD_PCM_CAP); s->cap = s->frm ? MD_PCM_CAP : 0; }
    const uint8_t *a = OH_AVBuffer_GetAddr(b);
    size_t n = at.size > 0 ? (size_t)at.size : 0; if (n > s->cap) n = s->cap;
    if (a && at.offset >= 0 && n) { memcpy(s->frm, a + at.offset, n); s->blank = 0; } else s->blank = 1;
    s->bytes = n;
    OH_AudioCodec_FreeOutputBuffer(d->oc, idx);
    *pts = at.pts;
    return end ? TAKE_OUTPUT_END : TAKE_OUTPUT;
}
static int av_open(Dec *d) { return d->audio ? oh_audio_open(d) : oh_video_open(d); }
static int av_send(Dec *d, const uint8_t *p, int n, int64_t pts, int eos) { return d->audio ? oh_audio_send(d, p, n, pts, eos) : oh_video_send(d, p, n, pts, eos); }
static int av_take(Dec *d, Slot *s, int64_t *pts, int wait_us) { return d->audio ? oh_audio_take(d, s, pts, wait_us) : oh_video_take(d, s, pts, wait_us); }
/* a flush stops the codec at Flushed; Start resumes it, and H.264 needs its parameter sets again */
static void av_flush(Dec *d) {
    if (!d->oc) return;
    int e = d->audio ? OH_AudioCodec_Flush(d->oc) : OH_VideoDecoder_Flush(d->oc);
    if (!d->audio && d->vq) oh_vq_clear(d->vq);   /* the buffers handed over before the Flush are void */
    if (!e) e = d->audio ? OH_AudioCodec_Start(d->oc) : OH_VideoDecoder_Start(d->oc);
    if (e) oh_red(d, "flush / start", e);
    d->oc_csd = 1;
    if (!d->audio) { d->oc_wait_idr = 1; d->oc_eos_in = 0; }   /* after a Flush the decoder starts again at an IDR */
}
static void av_close(Dec *d) {
    if (!d->oc) return;
    if (d->audio) { OH_AudioCodec_Stop(d->oc); OH_AudioCodec_Destroy(d->oc); }
    else { OH_VideoDecoder_Stop(d->oc); OH_VideoDecoder_Destroy(d->oc); if (d->vq) oh_vq_clear(d->vq); }   /* no callback after Destroy */
    d->oc = NULL; d->oc_desc = 0;
}
static const Backend BE_AVCODEC = {"avcodec", av_open, av_send, av_take, av_flush, av_close, 1};

/* KSA_MOVIE_BACKEND: "avcodec" (the default) both decoders through OH_AVCodec; "stub" both black / silent; "sound" the
   sound through OH_AudioCodec and black pictures. Both movies play with pictures and sound on the phone (2026-11-30,
   ksa-a12-hw: the opening movie's 1,386 packets gave 1,386 pictures through OMX.hisi.video.decoder.avc, and 2,170 AAC
   outputs; the software decoder, the default (oh_video_sw), the same count) once the packets were read as the Annex B
   they are (each_nal) and the H.264 decoder ran in callback mode (oh_video_open). A decoder that fails to open falls
   back to the stub (md_open). The players are clocked by the sound. */
static const Backend *md_backend(int audio) {
    static int mode = -1;   /* 0 stub, 1 avcodec, 2 sound only */
    if (mode < 0) { const char *e = getenv("KSA_MOVIE_BACKEND");
                    mode = e && !strcmp(e, "stub") ? 0 : e && !strcmp(e, "sound") ? 2 : 1;
                    LOG("backend %s", mode == 1 ? "avcodec (pictures and sound through OH_AVCodec)" : mode == 0 ? "stub (black pictures and silence)"
                        : "sound through OH_AudioCodec, black pictures"); }
    return mode == 1 || (mode == 2 && audio) ? &BE_AVCODEC : &BE_STUB;
}
#endif /* TOTK_GAME_KSA: the avcodec backend */

/* ---------- the pump: packets to the backend, outputs into free slots ---------- */
static int free_slot(const Dec *d) { for (int k = 0; k < d->nout; k++) if (!d->out[k].used) return k; return -1; }
/* KSA_MOVIE_PACE=1 (testing; off by default, as nxnative plays Kirby with no host pacing: review movies.md finding 7):
   a video decoder's outputs are held until their time, at most one handed over per present (md_release_due) */
static int md_pace(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("KSA_MOVIE_PACE"); v = e && !strcmp(e, "1");
                 if (v) LOG("KSA_MOVIE_PACE=1: video outputs are held until their time, at most one per present"); }
    return v;
}
static int md_paced(const Dec *d) { return !d->audio && md_pace(); }
static void md_queue_out(Dec *d, int s, int has, int64_t pts, uint32_t flags) {   /* mu held */
    Slot *o = &d->out[s]; o->used = 1; o->has = has; o->cli = 0; o->pts = pts; o->flags = flags;
    d->outq[d->noutq++] = s;
    if (md_paced(d)) return;   /* handed over at a present */
    d->nrel = d->noutq; d->events |= EVB(EV_OUTPUT);
#if defined(TOTK_GAME_SW5)
    if (d->pk_on) sw5_ev_kick();   /* decoded on the pump thread, which cannot signal: the deferred thread does (sw5_movie_be.c) */
#endif
}
/* At a present (mu held): the first held output is handed over once its time has come, counted from the first one handed
   over (TOTK movie_host.c release_due, without its late-frame drop); an output without data (end of stream) as soon as it
   is first in line */
static void md_release_due(Dec *d, uint64_t now) {
    if (!d->started || d->nrel >= d->noutq) return;
    const Slot *o = &d->out[d->outq[d->nrel]];
    if (o->has && !(o->flags & MD_FLAG_EOS)) {
        if (!d->pace_t0) { d->pace_t0 = now; d->pace_pts0 = o->pts; }
        int64_t ahead = o->pts - d->pace_pts0; if (ahead < 0) ahead = 0;
        if (now < d->pace_t0 + (uint64_t)ahead * 1000u) return;
    }
    d->nrel++; d->events |= EVB(EV_OUTPUT);
}
/* A packet's flags go to the output it gives (nxnative hle_movie.c:532), found again by its time (mu held). A packet whose
   output never comes is overwritten after MD_PF more; an output whose time matches no packet gets flags 0. */
static void pf_put(Dec *d, int64_t pts, uint32_t flags) {
    unsigned k = d->pf_n++ % MD_PF; d->pf[k].pts = pts; d->pf[k].flags = flags; d->pf[k].live = 1;
}
static uint32_t pf_take(Dec *d, int64_t pts) {
    unsigned n = d->pf_n < MD_PF ? d->pf_n : MD_PF;
    for (unsigned i = d->pf_n - n; i != d->pf_n; i++) {   /* oldest first: packets of the same time leave in order */
        unsigned k = i % MD_PF;
        if (d->pf[k].live && d->pf[k].pts == pts) { d->pf[k].live = 0; return d->pf[k].flags; }
    }
    return 0;
}
/* KSA_MOVIE_MAX_FRAMES: the stream ends after this output; packets still coming are dropped (mu held) */
static void md_cut(Dec *d, int64_t pts) {
    if (d->cut) return;
    d->cut = 1; d->in_eos = 1; d->eos_owed = 1; d->eos_pts = pts; d->eos_flags = MD_FLAG_EOS; d->be_eos = 0; d->inflight = 0;
    if (!d->audio) atomic_store(&g_cut_pts, pts);
    LOG("%s stream cut after %llu outputs at %lld us (KSA_MOVIE_MAX_FRAMES)", d->audio ? "audio" : "video", (unsigned long long)d->frames, (long long)pts);
}
static void md_open(Dec *d) {   /* dmu held: the backend opens at the first packet (sizes and codec data are known then) */
    if (d->be_open) return;
    if (d->be->open(d)) { LOG("[RED] %s decoder %p: backend %s failed to open, the stub decodes it", d->audio ? "audio" : "video", (void *)d->self, d->be->name); d->be = &BE_STUB; d->be->open(d); }
    d->be_open = 1;
}
/* One backend output into a free slot; mu held, released around the backend. 1 = progress */
static int md_take(Dec *d, int wait_us) {
    if (d->cut || !d->be_open || (!d->inflight && !d->be_eos)) return 0;
    int s = free_slot(d); if (s < 0) return 0;
    Slot *o = &d->out[s]; o->used = 1;
    pthread_mutex_unlock(&d->mu);
    int64_t pts = 0; int r = d->be->take(d, o, &pts, wait_us);
    lock_guest(&d->mu);
    uint64_t now = now_ns();
    if (r == TAKE_OUTPUT || r == TAKE_OUTPUT_END) {
        /* the packet's flags. Video: no picture carries end of stream (the H.264 drain, hle_movie.c:507 / 532), an empty
           output follows the last one. Audio: the last output with data carries it (the end-of-stream packet's own output,
           or the codec's last), and no empty output follows. */
        uint32_t fl = pf_take(d, pts);
        int end = r == TAKE_OUTPUT_END || (d->audio && (fl & MD_FLAG_EOS));
        if (d->audio) fl |= end ? MD_FLAG_EOS : 0; else fl &= ~MD_FLAG_EOS;
        md_queue_out(d, s, 1, pts, fl);
        if (d->inflight > 0) d->inflight--;
        d->frames++; d->last_progress = now;
        int max = max_frames(); int64_t cut = atomic_load(&g_cut_pts);
        if (end) { d->be_eos = 0; d->inflight = 0; d->eos_owed = !d->audio; }
        else if (max && !d->audio && d->frames >= (uint64_t)max) md_cut(d, pts);
        else if (max && d->audio && ((cut >= 0 && pts >= cut) || (cut < 0 && !atomic_load(&g_playing) && d->frames >= (uint64_t)max))) md_cut(d, pts);
        return 1;
    }
    if (r == TAKE_END) {   /* an output without data carries the end-of-stream flag, with the end-of-stream packet's time */
        o->blank = 1; o->bytes = 0;
        md_queue_out(d, s, 0, d->eos_pts, d->eos_flags | MD_FLAG_EOS);
        d->be_eos = 0; d->inflight = 0; d->last_progress = now;
        return 1;
    }
    o->used = 0;
    return 0;
}
/* The head packet to the backend, while an output slot is free; mu held, released around the backend. 1 = progress */
static int md_send(Dec *d) {
    if (!d->npend || free_slot(d) < 0) return 0;
    __typeof__(d->pend[0]) pk = d->pend[0];
    int eos = (pk.flags & MD_FLAG_EOS) != 0;
    /* an end-of-stream packet with time -1 or as long as the whole input buffer carries no data (hle_movie.c:522) */
    if (eos && (pk.pts < 0 || (uint32_t)pk.size >= MD_INCAP)) pk.size = 0;
    int r = SEND_NONE;
    if (!d->cut) {
        pthread_mutex_unlock(&d->mu);
        md_open(d);
        uint64_t t0 = now_ns();
        r = d->be->send(d, d->in[pk.in] + pk.off, pk.size, pk.pts, eos);
        uint64_t dt = now_ns() - t0; d->dec_n++; d->dec_ns += dt; if (dt > d->dec_max) d->dec_max = dt;
        lock_guest(&d->mu);
    }
    if (r == SEND_LATER) return 0;
    memmove(d->pend, d->pend + 1, (size_t)--d->npend * sizeof *d->pend);
    d->infree[d->ninfree++] = pk.in;
    if (!d->in_eos) d->events |= EVB(EV_INPUT);   /* no input is announced after an end-of-stream packet */
#if defined(TOTK_GAME_SW5)
    if (!d->in_eos && d->pk_on) sw5_ev_kick();   /* an input freed on the pump thread: the deferred thread signals it */
#endif
    if (r == SEND_OUTPUT) { d->inflight++; pf_put(d, pk.pts, pk.flags); }
    if (eos && !d->cut) { d->be_eos = 1; d->eos_pts = pk.pts; d->eos_flags = pk.flags; }
    d->last_progress = now_ns();
    return 1;
}
/* Decode what is queued: outputs as they come, packets while a slot is free, at most one wait for a codec output. Called
   with no lock; never calls guest code. Returns 1 when the backend still owes outputs and a slot is free (look again). */
static int md_pump_locked(Dec *d, int wait_us) {
    lock_guest(&d->mu);
    int waited = 0;
    for (;;) {
        if (d->eos_owed) {
            int s = free_slot(d);
            if (s < 0) break;
            d->out[s].blank = 1; d->out[s].bytes = 0;
            md_queue_out(d, s, 0, d->eos_pts, d->eos_flags | MD_FLAG_EOS); d->eos_owed = 0;
            continue;
        }
        if (md_take(d, 0) || md_send(d)) continue;
        if (wait_us && !waited) { waited = 1; if (md_take(d, wait_us)) continue; }
        /* a codec that took the end-of-stream packet and never answers it: the end is given back all the same. (Pictures it
           holds back otherwise are not given up: an H.264 decoder keeps its reorder depth until more packets come.) */
        if (d->be_eos && !d->npend && d->last_progress && now_ns() - d->last_progress > MD_LOST_NS && free_slot(d) >= 0) {
            LOG("[RED] %s decoder %p: no end of stream from the codec %llu ms after the end-of-stream packet (%d pictures still in it): given back",
                d->audio ? "audio" : "video", (void *)d->self, (unsigned long long)(MD_LOST_NS / 1000000), d->inflight);
            d->be_eos = 0; d->inflight = 0; d->eos_owed = 1;
            continue;
        }
        break;
    }
    int more = !d->cut && d->be_open && (d->inflight || d->be_eos) && free_slot(d) >= 0;
    pthread_mutex_unlock(&d->mu);
    return more;
}
static int md_pump(Dec *d, int wait_us) { lock_guest(&d->dmu); int more = md_pump_locked(d, wait_us); pthread_mutex_unlock(&d->dmu); return more; }
/* The SDK queues a video packet and returns; its codec thread decodes it. Decoding inside the call let a game's teardown
   race its worker (Mario Strikers: Battle League, hle_movie.c:467-476), so a video decoder decodes on this host thread. */
static void *md_pump_thread(void *arg) {
    Dec *d = arg;
    pthread_setname_np(pthread_self(), "ksa-movie-pump");
    pthread_mutex_lock(&d->pkm);
    for (;;) {
        while (!d->pk_go && !d->pk_quit) {
            if (!d->pk_poll) { pthread_cond_wait(&d->pkc, &d->pkm); continue; }
            struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); ts.tv_nsec += 1000000; if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
            pthread_cond_timedwait(&d->pkc, &d->pkm, &ts); d->pk_go = 1;   /* the codec still owes outputs: look again */
        }
        if (d->pk_quit) break;
        d->pk_go = 0; pthread_mutex_unlock(&d->pkm);
        int more = md_pump(d, d->be->blocking ? MD_WAIT_US : 0);
        pthread_mutex_lock(&d->pkm); d->pk_poll = more;
    }
    pthread_mutex_unlock(&d->pkm);
    return NULL;
}
/* Work was queued: a video decoder's thread takes it; an audio decoder decodes on the calling guest thread, as the SDK's
   players feed one packet per signal and a packet decodes quickly (hle_movie.c:474-476) */
static void md_kick(Dec *d) {
    if (d->pk_on) { lock_guest(&d->pkm); d->pk_go = 1; pthread_cond_signal(&d->pkc); pthread_mutex_unlock(&d->pkm); return; }
    int blocking = d->be->blocking, away = blocking ? runtime_core_away() : 0;
    md_pump(d, blocking ? MD_AUDIO_WAIT_US : 0);
    runtime_core_back(&away);
}
/* Clear the queues and slots (hle_movie.c:667-681); close: the codec too (made again at the next packet); drop: the
   pending events as well (Flush, Stop) */
static void md_reset(Dec *d, int close, int drop) {
    int away = d->be->blocking ? runtime_core_away() : 0;
    lock_guest(&d->dmu);   /* waits for the packet being decoded */
    if (d->be_open) { if (close) { d->be->close(d); d->be_open = 0; } else d->be->flush(d); }
#if defined(TOTK_GAME_SW5)
    /* Reset / Stop: the type's backend again, so one that failed to open (md_open: the stub took over) is tried again at
       the next packet. SW5's backends and the stub never block, so a reader of d->be->blocking sees the same either way. */
    if (close) d->be = sw5_backend(d);
#endif
    lock_guest(&d->mu);
    /* every input goes back to the free list, but one the client holds may still be sent: it is withheld for a while
       (Big Brain Academy: Brain vs. Brain sends inputs it acquired before a flush after it, hle_movie.c:672-673) */
    uint64_t now = now_ns();
    for (int i = 0; i < MD_NIN; i++) { d->infree[i] = i; d->instale[i] = d->inown[i] ? now : 0; d->inown[i] = 0; }
    d->ninfree = MD_NIN; d->noutq = 0; d->nrel = 0; d->npend = 0; d->in_eos = 0; d->pf_n = 0; d->pace_t0 = 0;
    d->inflight = d->be_eos = d->eos_owed = d->cut = 0; d->last_progress = 0;
    /* a flush keeps each slot's last picture: a game reads an output it acquired before the flush right after it */
    for (int i = 0; i < MD_NOUT; i++) { d->out[i].used = 0; d->out[i].cli = 0; if (close) d->out[i].has = 0; }
#if defined(TOTK_GAME_SW5)
    for (int i = 0; i < MD_NOUT; i++) d->out[i].rnd = 0;   /* mode 2: nothing rendered waits any more (hle_movie.c:678) */
#endif
    if (drop) { d->events = 0; d->in_wake = 0; }
    if (!d->audio) atomic_store(&g_cut_pts, -1);
    pthread_mutex_unlock(&d->mu);
    pthread_mutex_unlock(&d->dmu);
    runtime_core_back(&away);
}
/* Stop: no signal after it returns (the game takes its events apart right after Stop, hle_movie.c:685-688) */
static void md_quiesce(Dec *d) {
    int away = runtime_core_away();
    pthread_mutex_lock(&d->mu);
    if (d->started && !d->audio) atomic_fetch_sub(&g_playing, 1);
    d->started = 0; d->events = 0; d->in_wake = 0;
    while (d->delivering) pthread_cond_wait(&d->idle, &d->mu);
    pthread_mutex_unlock(&d->mu);
    runtime_core_back(&away);
}

/* ---------- constructors and destructors ---------- */
/* The decoder is taken out of the table first, so no entry or tick finds it again; then its thread stops, then the entries
   and signals still running elsewhere finish (hle_movie.c:601-618) */
static void md_destroy(Dec *d) {
    int away = runtime_core_away();
    if (d->pk_on) { pthread_mutex_lock(&d->pkm); d->pk_quit = 1; pthread_cond_signal(&d->pkc); pthread_mutex_unlock(&d->pkm); pthread_join(d->pk, NULL); }
    pthread_mutex_lock(&d->mu);
    if (d->started && !d->audio) atomic_fetch_sub(&g_playing, 1);
    d->started = 0; d->events = 0;
    while (d->refs || d->delivering) pthread_cond_wait(&d->idle, &d->mu);
    pthread_mutex_unlock(&d->mu);
    if (d->be_open) d->be->close(d);
    runtime_core_back(&away);
    LOG("%s decoder %p destroyed: %lu packets in, %lu outputs out; backend %s, %llu packets, %.2f ms average, longest %.2f ms", d->audio ? "audio" : "video",
        (void *)d->self, d->ncall[7], d->ncall[8], d->be->name, (unsigned long long)d->dec_n, d->dec_n ? d->dec_ns / 1e6 / (double)d->dec_n : 0.0, d->dec_max / 1e6);
    for (int i = 0; i < MD_NIN; i++) free(d->in[i]);
    for (int k = 0; k < MD_NOUT; k++) free(d->out[k].frm);
#if defined(TOTK_GAME_KSA)
    free(d->csd[0]); free(d->csd[1]); free(d->au);
    if (d->vq) { pthread_mutex_destroy(&d->vq->m); pthread_cond_destroy(&d->vq->c); free(d->vq); }   /* the codec is destroyed above */
#elif defined(TOTK_GAME_SW5)
    free(d->csd[0]); free(d->csd[1]);
    sw5_free(d);   /* what a backend that failed to open left, the texture mode's copy and lock */
#endif
    pthread_mutex_destroy(&d->pkm); pthread_cond_destroy(&d->pkc);
    pthread_mutex_destroy(&d->mu); pthread_mutex_destroy(&d->dmu); pthread_cond_destroy(&d->idle);
    free(d);
}
static Dec *md_unlink(void **self) {
    Dec *d = NULL;
    lock_guest(&g_lock);
    for (int i = 0; i < MD_MAX; i++) if (g_dec[i] && g_dec[i]->self == self) { d = g_dec[i]; g_dec[i] = NULL; atomic_fetch_sub(&g_ndec, 1); break; }
    pthread_mutex_unlock(&g_lock);
    return d;
}
static void md_free(void **self) {
    Dec *d = md_unlink(self); if (!d) return;
    self[1] = NULL;   /* what the library's destructor leaves (no DecoderImpl) */
    md_destroy(d);
}
static const char *type_name(int t) { return t == MD_TYPE_AVC ? "H.264" : t == MD_TYPE_VP8 ? "VP8" : t == MD_TYPE_VP9 ? "VP9" : t == MD_TYPE_AAC ? "AAC" : t == MD_TYPE_VORBIS ? "Vorbis" : "unknown"; }
static void md_ctor(void **self, int type, int fmt, int mode, int prio, int args) {
    md_syms();
    self[0] = G.vt; self[1] = NULL;
    char pr[24] = ""; if (args == 4) snprintf(pr, sizeof pr, " priority %d", prio);
    LOG("decoder %p: type %d (%s) output format %d mode %d%s (%d-argument constructor)", (void *)self, type, type_name(type), fmt, mode, pr, args);
    /* CPU-buffer mode: video (H.264 / VP8 / VP9) to NV12, audio (AAC / Vorbis) to PCM16 (hle_movie.c:551-552); the
       native-texture mode (2) is not ported for Kirby, which does not use it. SW5 also takes video to RGBA (output format
       3) in the native-texture mode (sw5_movie_be.c; hle_movie.c:552) */
    int audio = (type == MD_TYPE_AAC || type == MD_TYPE_VORBIS) && fmt == MD_FMT_PCM16;
#if defined(TOTK_GAME_SW5)
    int video = type >= MD_TYPE_AVC && type <= MD_TYPE_VP9 && ((fmt == MD_FMT_NV12 && mode == MD_MODE_CPU) || (fmt == MD_FMT_ABGR && mode == MD_MODE_TEX));
#else
    int video = type >= MD_TYPE_AVC && type <= MD_TYPE_VP9 && fmt == MD_FMT_NV12 && mode == MD_MODE_CPU;
#endif
    if (!audio && !video) { LOG("[RED] decoder type %d output %d mode %d not supported by the host, every method returns failure", type, fmt, mode); return; }
#if defined(TOTK_GAME_KSA)
    if (!(type == MD_TYPE_AVC && fmt == MD_FMT_NV12 && mode == MD_MODE_CPU) && !(type == MD_TYPE_AAC && fmt == MD_FMT_PCM16 && mode == MD_MODE_CPU))
        LOG("[RED] decoder type %d output %d mode %d: not one of Kirby's two (1/4/1 video, 4/1/1 audio), served all the same", type, fmt, mode);
#endif
    Dec *old = md_unlink(self);
    if (old) { LOG("[RED] decoder object %p constructed again without destruction: the old host decoder is freed", (void *)self); md_destroy(old); }
    Dec *d = calloc(1, sizeof *d);
    if (!d) runtime_fail("movie decoder allocation");
    pthread_mutex_init(&d->mu, NULL); pthread_cond_init(&d->idle, NULL); pthread_mutex_init(&d->dmu, NULL);
    pthread_mutex_init(&d->pkm, NULL); pthread_cond_init(&d->pkc, NULL);
#if defined(TOTK_GAME_SW5)
    pthread_mutex_init(&d->texmu, NULL);
#endif
    d->self = self; d->type = type; d->fmt = fmt; d->mode = mode; d->audio = audio;
    /* 16 video, 32 AAC, 64 Vorbis outputs: measured counts, see hle_movie.c:556-569 */
    d->nout = !audio ? MD_NOUT_VIDEO : type == MD_TYPE_AAC ? MD_NOUT_AAC : MD_NOUT;
    for (int i = 0; i < MD_NIN; i++) { if (!(d->in[i] = malloc(MD_INCAP))) runtime_fail("movie decoder input buffers"); d->infree[i] = i; }
    d->ninfree = MD_NIN;
#if defined(TOTK_GAME_SW5)
    d->be = sw5_backend(d);   /* by decoder type: VP9 libvpx, Vorbis stb_vorbis, else the stub (sw5_movie_be.c) */
#else
    d->be = md_backend(d->audio);
#endif
    if (!audio) {
        atomic_store(&g_cut_pts, -1);
#if defined(TOTK_GAME_SW5)
        /* libvpx decodes on this thread: a 1 MiB stack, as nxnative's decoder thread (hle_movie.c:575), not the C
           library's default for a new thread */
        pthread_attr_t pa; pthread_attr_init(&pa); pthread_attr_setstacksize(&pa, 1u << 20);
        int pe = pthread_create(&d->pk, &pa, md_pump_thread, d); pthread_attr_destroy(&pa);
        if (pe) runtime_fail("movie decoder: pump thread");
#else
        if (pthread_create(&d->pk, NULL, md_pump_thread, d)) runtime_fail("movie decoder: pump thread");
#endif
        d->pk_on = 1;
    }
    lock_guest(&g_lock);
    int i = 0; while (i < MD_MAX && g_dec[i]) i++;
    if (i < MD_MAX) { g_dec[i] = d; atomic_fetch_add(&g_ndec, 1); }
    pthread_mutex_unlock(&g_lock);
    if (i == MD_MAX) runtime_fail("movie decoder table full");
#if defined(TOTK_GAME_SW5)
    sw5_events_start();   /* at the first decoder, on this guest thread: the deferred signalling thread and the watchdog */
#endif
    self[1] = d;
    LOG("%s decoder %p on the host: %d inputs of %u KiB, %d outputs, backend %s", audio ? "audio" : "video", (void *)self, MD_NIN, MD_INCAP >> 10, d->nout, d->be->name);
}
/* SDK 4's constructor has no priority argument (Kirby's main imports only this one; nxnative hle_movie.c:581-583); C2 is
   the base-object constructor, which a game can reach without C1 (hle_movie.c:593-600) */
HLE_FORCE("_ZN5movie7DecoderC1ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeE", "movie decoder (SDK 4): host implementation",
          void, h_movie_C1, void **self, int type, int fmt, int mode) { md_ctor(self, type, fmt, mode, 0, 3); }
HLE_FORCE("_ZN5movie7DecoderC2ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeE", "movie decoder (SDK 4, base-object constructor): host implementation",
          void, h_movie_C2, void **self, int type, int fmt, int mode) { md_ctor(self, type, fmt, mode, 0, 3); }
HLE_FORCE("_ZN5movie7DecoderC1ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeEi", "movie decoder (with priority): host implementation",
          void, h_movie_C1p, void **self, int type, int fmt, int mode, int prio) { md_ctor(self, type, fmt, mode, prio, 4); }
HLE_FORCE("_ZN5movie7DecoderC2ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeEi", "movie decoder (with priority, base-object constructor): host implementation",
          void, h_movie_C2p, void **self, int type, int fmt, int mode, int prio) { md_ctor(self, type, fmt, mode, prio, 4); }
HLE_FORCE("_ZN5movie7DecoderD2Ev", "movie decoder destructor: frees the host object", void, h_movie_D2, void **self) { md_free(self); }
HLE_FORCE("_ZN5movie7DecoderD1Ev", "movie decoder destructor (complete object): frees the host object", void, h_movie_D1, void **self) { md_free(self); }
/* deleting destructor: the host object, then the object itself through the game's operator delete (guest code, on the
   calling guest thread; hle_movie.c:622-628) */
HLE_FORCE("_ZN5movie7DecoderD0Ev", "movie decoder deleting destructor", void, h_movie_D0, void **self) {
    md_free(self);
    md_syms();
    if (G.del) G.del(self); else LOG("[RED] no operator delete in the game; the decoder object is not freed");
}

/* ---------- methods ---------- */
/* Which keys the demuxer put into Configure's MediaData, once per kind: names, numbers and sizes. Each key is looked up only
   with its own type, as Configure and nxnative read them (string mime; buffers csd-0/1/2 and avcc; int64 durationUs; int32
   the rest): whether SDK 4.4.1's MediaData checks an entry's type is not known, and a buffer lookup that hit an integer
   entry would hand G.size a garbage Buffer on the first boot's Configure. */
enum { KT_I32, KT_I64, KT_BUF, KT_STR };
static void md_log_keys(const Dec *d, const void *md) {
    static _Atomic int logged[2];
    if (!md || atomic_fetch_add(&logged[d->audio], 1)) return;
    static const struct { const char *name; int type; } keys[] = {
        {"mime", KT_STR}, {"width", KT_I32}, {"height", KT_I32}, {"csd-0", KT_BUF}, {"csd-1", KT_BUF}, {"csd-2", KT_BUF}, {"avcc", KT_BUF},
        {"channel-count", KT_I32}, {"sample-rate", KT_I32}, {"durationUs", KT_I64}, {"frame-rate", KT_I32}, {"bitrate", KT_I32},
        {"max-input-size", KT_I32}, {"is-adts", KT_I32}, {"aac-profile", KT_I32}, {"profile", KT_I32}, {"level", KT_I32},
        {"color-format", KT_I32}, {"rotation-degrees", KT_I32}};
    char line[768]; size_t k = 0; line[0] = 0;
    for (size_t i = 0; i < sizeof keys / sizeof *keys && k < sizeof line - 64; i++) {
        const char *key = keys[i].name; int v32 = 0; int64_t v64 = 0; void *b = NULL; const char *s = NULL; int n = 0;
        switch (keys[i].type) {
        case KT_I32: if (G.find_i32(md, key, &v32)) n = snprintf(line + k, sizeof line - k, " %s=%d", key, v32); break;
        case KT_I64: if (G.find_i64(md, key, &v64)) n = snprintf(line + k, sizeof line - k, " %s=%lld", key, (long long)v64); break;
        case KT_BUF: if (G.find_buf(md, key, &b) && b) n = snprintf(line + k, sizeof line - k, " %s=<%zu bytes>", key, G.size(b)); break;
        default: if (G.find_str(md, key, &s) && s) n = snprintf(line + k, sizeof line - k, " %s=%.40s", key, s); break;
        }
        if (n > 0) k += (size_t)n < sizeof line - k ? (size_t)n : sizeof line - k - 1;
    }
    LOG("Configure (%s decoder %p): %d entries,%s", d->audio ? "audio" : "video", (void *)d->self, G.count ? G.count(md) : -1, k ? line : " none of the known keys");
}
/* a guest Buffer's bytes into a host copy (n bytes, at most cap) */
static int md_buf_copy(void *b, uint8_t **out, size_t cap) {
    const uint8_t *p = b ? G.data(b) : NULL; size_t n = b ? G.size(b) : 0;
    if (!p || !n || n > cap) return 0;
    if (!(*out = malloc(n))) return 0;
    memcpy(*out, p, n); return (int)n;
}
HLE_FORCE("_ZN5movie7Decoder9ConfigureEPNS_9MediaDataE", "movie decoder configure", int, h_movie_Configure, void **self, void *md) {
    Dec *d = md_get(self); if (!d) return MD_NO_IMPL;
    md_log_keys(d, md);
    /* codec-specific data as Android's MediaCodec takes it: AAC csd-0 = AudioSpecificConfig, Vorbis csd-0 / csd-1 = the
       identification / setup headers; H.264 csd-0 / csd-1 = SPS / PPS (Annex B or not), or "avcc" = the avcC box from
       this SDK's MP4 demuxer (hle_movie.c:630-645). Copied on this thread, stored under dmu (no guest call under it). */
    uint8_t *csd[3] = {0}; int csd_n[3] = {0}; void *b = NULL;
    for (int k = 0; k < 2 && md; k++) { char key[8]; snprintf(key, sizeof key, "csd-%d", k); b = NULL; if (G.find_buf(md, key, &b)) csd_n[k] = md_buf_copy(b, &csd[k], 1u << 20); }
    b = NULL; if (md && !d->audio && G.find_buf(md, "avcc", &b)) csd_n[2] = md_buf_copy(b, &csd[2], 1u << 20);
    int w = 0, h = 0, ch = 0, rate = 0;
    if (md) { G.find_i32(md, "width", &w); G.find_i32(md, "height", &h); G.find_i32(md, "channel-count", &ch); G.find_i32(md, "sample-rate", &rate); }
    lock_guest(&d->dmu);
    if (d->audio) {
        for (int k = 0; k < 2; k++) if (csd_n[k]) { free(d->csd[k]); d->csd[k] = csd[k]; d->csd_n[k] = csd_n[k]; csd[k] = NULL; }
        __atomic_store_n(&d->sbr, asc_sbr(d->csd[0], d->csd_n[0]), __ATOMIC_RELAXED);
        if (ch > 0) d->ch = ch;
        if (rate > 0) d->rate = rate;
#if defined(TOTK_GAME_KSA)
    } else if (d->type == MD_TYPE_AVC) {
        for (int k = 0; k < 2; k++) if (csd_n[k]) each_nal(csd[k], (size_t)csd_n[k], 0, ps_only, d);
        if (csd_n[2]) avc_avcc(d, csd[2], (size_t)csd_n[2]);   /* also the packets' NAL length size (d->nal_len) */
    }
    int nal_len = d->nal_len;
#else
    }
#endif
    pthread_mutex_unlock(&d->dmu);
    for (int k = 0; k < 3; k++) free(csd[k]);
    lock_guest(&d->mu); if (w > 0 && h > 0 && !d->fmt_sent) { d->w = w; d->h = h; } pthread_mutex_unlock(&d->mu);
    if (d->audio) MD_TRACE(d, 0, "Configure (%s): %d channels %d Hz, headers %d + %d bytes", type_name(d->type), ch, rate, csd_n[0], csd_n[1]);
    else {
#if defined(TOTK_GAME_KSA)
        char pk[48];
        if (nal_len) snprintf(pk, sizeof pk, "%d-byte NAL lengths (avcc)", nal_len); else snprintf(pk, sizeof pk, "start codes or 4-byte lengths (no avcc)");
        MD_TRACE(d, 0, "Configure: MediaData width %d height %d, csd %d + %d bytes, avcc %d bytes (SPS %d, PPS %d bytes kept), packets read as %s", w, h, csd_n[0], csd_n[1], csd_n[2],
                 d->nsps, d->npps, pk);
#else
        MD_TRACE(d, 0, "Configure (%s): MediaData width %d height %d (0: from the first key frame), csd %d + %d bytes", type_name(d->type), w, h, csd_n[0], csd_n[1]);
#endif
    }
    md_put(d);
    return 0;
}
HLE_FORCE("_ZN5movie7Decoder20RegisterClientEventsEPNS_13DecoderEventsE", "movie decoder: register client events", int, h_movie_RegEv, void **self, void **ev) {
    Dec *d = md_get(self); if (!d) return MD_NO_IMPL;
    void *e[4] = {0}; int late = 0;
    for (int i = 0; i < 4; i++) { if (ev && !safe_read(&ev[i], &e[i], sizeof e[i])) e[i] = NULL; }
    lock_guest(&d->mu);
    for (int i = 0; i < 4; i++) { d->ev[i] = e[i] && ev_ok(e[i]) ? e[i] : NULL; late += !d->ev[i]; }
    d->evc = ev;
    pthread_mutex_unlock(&d->mu);
    MD_TRACE(d, 1, "RegisterClientEvents: %p %p %p %p%s", e[0], e[1], e[2], e[3], late ? " (not all events yet: each entry is read when it is signalled)" : "");
    md_put(d);
    return 0;
}
HLE_FORCE("_ZN5movie7Decoder5StartEv", "movie decoder start: all inputs empty, the client is told 2 ms later", int, h_movie_Start, void **self) {
    Dec *d = md_get(self); if (!d) return 0x2002;
    lock_guest(&d->mu);
    if (!d->started) { d->started = 1; if (!d->audio) atomic_fetch_add(&g_playing, 1); }
    /* not signalled inside Start: Metroid Dread links its wait holders after it (hle_movie.c:161-164) */
    d->in_wake = now_ns() + MD_START_NS;
#if defined(TOTK_GAME_SW5)
    sw5_ev_at(d->in_wake);   /* the deferred thread signals it when it is due, with no present or call needed */
#endif
    pthread_mutex_unlock(&d->mu);
    MD_TRACE(d, 2, "Start");
    md_put(d);
    return 0;
}
HLE_FORCE("_ZN5movie7Decoder4StopEv", "movie decoder stop", int, h_movie_Stop, void **self) {
    Dec *d = md_get(self); if (!d) return 0x2003;
    MD_TRACE(d, 3, "Stop");
    md_quiesce(d);
    md_reset(d, 1, 1);
    md_put(d);
    return 0;
}
HLE_FORCE("_ZN5movie7Decoder5ResetEv", "movie decoder reset", int, h_movie_Reset, void **self) {
    Dec *d = md_get(self); if (!d) return MD_NO_IMPL;
    MD_TRACE(d, 4, "Reset");
    md_reset(d, 1, 0);
    lock_guest(&d->mu); d->fmt_sent = 0; pthread_mutex_unlock(&d->mu);
    md_put(d);
    return 0;
}
/* flush: every input and output goes back; no "input available", as with MediaCodec, until the next Start (Metroid Dread
   ends a movie with Flush, Flush, Stop, destroy; hle_movie.c:694-703) */
HLE_FORCE("_ZN5movie7Decoder5FlushEv", "movie decoder flush: all inputs and outputs returned", int, h_movie_Flush, void **self) {
    Dec *d = md_get(self); if (!d) return MD_NO_IMPL;
    MD_TRACE(d, 5, "Flush");
    md_reset(d, 0, 1);
    md_put(d);
    return 0;
}
HLE_FORCE("_ZN5movie7Decoder23AcquireInputBufferIndexEPiS1_", "movie decoder: acquire a free input index", int, h_movie_AcqIn, void **self, int *idx, int *left) {
    Dec *d = md_get(self); if (!d) return MD_NO_IMPL;
    if (!idx || !left) { md_put(d); return MD_BAD_ARG; }
    lock_guest(&d->mu);
    int r = MD_NO_INPUT; *idx = -1; *left = 0;
    /* none after Stop, none after an end-of-stream packet until Flush / Stop, and an input the client held across a flush
       not for MD_STALE_NS unless the client sends it first (hle_movie.c:707-724) */
    uint64_t now = now_ns(), wake = 0; int k = -1;
    for (int j = 0; j < d->ninfree && k < 0; j++) { int x = d->infree[j]; if (!d->instale[x] || now - d->instale[x] >= MD_STALE_NS) k = j; }
    if (d->in_eos) k = -1;
    if (k >= 0 && d->started) {
        *idx = d->infree[k]; memmove(d->infree + k, d->infree + k + 1, (size_t)(--d->ninfree - k) * sizeof *d->infree); *left = d->ninfree; r = 0;
        d->inown[*idx] = 1; d->instale[*idx] = 0;
    } else if (d->ninfree && d->started && !d->in_eos) {   /* only withheld inputs are free: input is announced when the first comes back */
        wake = UINT64_MAX; for (int j = 0; j < d->ninfree; j++) { uint64_t t = d->instale[d->infree[j]] + MD_STALE_NS; if (t < wake) wake = t; }
        if (!d->in_wake || wake < d->in_wake) d->in_wake = wake;
#if defined(TOTK_GAME_SW5)
        sw5_ev_at(d->in_wake);
#endif
    }
    pthread_mutex_unlock(&d->mu);
    MD_TRACE(d, 6, "AcquireInputBufferIndex -> %#x index %d left %d", r, *idx, *left);
    md_put(d);
    return r;
}
HLE_FORCE("_ZN5movie7Decoder14GetInputBufferEiPNS_6BufferE", "movie decoder: hand out an input buffer", int, h_movie_GetIn, void **self, int i, void *buf) {
    Dec *d = md_get(self); if (!d) return MD_NO_IMPL;
    if (!buf || i < 0 || i >= MD_NIN) { md_put(d); return MD_BAD_ARG; }
    G.set_data(buf, d->in[i], MD_INCAP); G.set_range(buf, 0, (int)MD_INCAP);
    md_put(d);
    return 0;
}
/* The packet form, at each decoder's first packet (logged once per kind): H.264 in Annex B or with 4-byte lengths; AAC
   raw or ADTS (the AAC codec is configured by it). SW5: sw5_log_packet (sw5_movie_be.c) */
#if defined(TOTK_GAME_KSA)
static void md_log_packet(Dec *d, const uint8_t *p, int n) {
    static _Atomic int logged[2];
    if (n <= 0 || d->seen_packet) return;
    d->seen_packet = 1;
    int adts = d->audio && n >= 2 && p[0] == 0xff && (p[1] & 0xf6) == 0xf0;
    if (d->audio) d->oc_adts = adts;
    if (atomic_fetch_add(&logged[d->audio], 1)) return;
    if (d->audio) LOG("first audio packet: %d bytes, %s", n, adts ? "ADTS" : "raw (no ADTS header)");
    else if (d->type == MD_TYPE_AVC && d->nal_len)   /* Configure's avcc record decides (Configure comes before the packets) */
        LOG("first video packet: %d bytes, %d-byte NAL lengths as the avcc record says (it %s like a start code)", n, d->nal_len, annexb(p, (size_t)n) ? "also starts" : "does not start");
    else if (d->type == MD_TYPE_AVC) LOG("first video packet: %d bytes, %s", n, annexb(p, (size_t)n) ? "Annex B start codes" : "4-byte NAL lengths (avcC form)");
    else LOG("first video packet: %d bytes", n);
}
#endif
HLE_FORCE("_ZN5movie7Decoder24SendInputBufferForDecodeEiiilj", "movie decoder: send a packet for decoding", int, h_movie_SendIn,
          void **self, int i, int off, int size, int64_t pts, uint32_t flags) {
    Dec *d = md_get(self); if (!d) return MD_NO_IMPL;
    if (i < 0 || i >= MD_NIN || off < 0 || size < 0 || (uint32_t)off + (uint32_t)size > MD_INCAP) { md_put(d); return MD_BAD_ARG; }
#if defined(TOTK_GAME_SW5)
    sw5_log_packet(d, d->in[i] + off, size, pts, flags);
#else
    md_log_packet(d, d->in[i] + off, size);
#endif
    lock_guest(&d->mu);
    /* an index the client acquired before a Flush and sends after it: the flush put it back in the free list, so it is
       claimed from there now (hle_movie.c:741-748) */
    for (int k = 0; k < d->ninfree; k++) if (d->infree[k] == i) {
        memmove(d->infree + k, d->infree + k + 1, (size_t)(--d->ninfree - k) * sizeof *d->infree);
        static int once; if (!once++) LOG("input index %d sent after a flush returned it: claimed from the free list (first case)", i);
        break;
    }
    d->inown[i] = 0; d->instale[i] = 0;
    if (flags & MD_FLAG_EOS) d->in_eos = 1;   /* the last input until Flush / Stop */
    for (int k = 0; k < d->npend; k++) if (d->pend[k].in == i) {
        pthread_mutex_unlock(&d->mu); if (!d->red++) LOG("[RED] input index %d sent twice, the second packet is dropped (first case)", i);
        md_put(d); return MD_BAD_ARG;
    }
    if (d->npend == MD_NIN) { pthread_mutex_unlock(&d->mu); if (!d->red++) LOG("[RED] more packets pending than input buffers, one dropped (first case)"); md_put(d); return MD_BAD_ARG; }
    /* the size is fixed from the first packet on (slots are allocated by it); the format is announced then */
#if defined(TOTK_GAME_SW5)
    /* no size from Configure: the first VP9 key frame's header (hle_movie.c:754) */
    if (d->type == MD_TYPE_VP9 && !d->w && size > 0 && sw5_vp9_size(d->in[i] + off, size, &d->w, &d->h)) LOG("VP9 key frame: %dx%d", d->w, d->h);
#endif
    if (!d->fmt_sent) { d->fmt_sent = 1; d->events |= EVB(EV_FORMAT); if (!d->w && !d->audio) { d->w = 1920; d->h = 1080; } }
    d->pend[d->npend].in = i; d->pend[d->npend].off = off; d->pend[d->npend].size = size; d->pend[d->npend].pts = pts; d->pend[d->npend].flags = flags; d->npend++;
    int queued = d->npend;
    pthread_mutex_unlock(&d->mu);
    MD_TRACE(d, 7, "SendInputBufferForDecode index %d offset %d length %d time %lld us flags %#x (%d packets queued)", i, off, size, (long long)pts, flags, queued);
    md_kick(d);
    md_put(d);
    return 0;
}
HLE_FORCE("_ZN5movie7Decoder24AcquireOutputBufferIndexEPiPlPjS1_", "movie decoder: acquire a ready output index", int, h_movie_AcqOut,
          void **self, int *idx, int64_t *pts, uint32_t *flags, int *left) {
    Dec *d = md_get(self); if (!d) return MD_NO_IMPL;
    if (!idx || !pts || !flags || !left) { md_put(d); return MD_BAD_ARG; }
    lock_guest(&d->mu);
    int r = MD_NO_OUTPUT; *idx = -1; *left = 0;
    if (d->nrel && d->started) {   /* the outputs handed over (KSA_MOVIE_PACE holds the rest until their time) */
        int s = d->outq[0]; memmove(d->outq, d->outq + 1, (size_t)--d->noutq * sizeof *d->outq); d->nrel--;
        *idx = s; *pts = d->out[s].pts; *flags = d->out[s].flags; *left = d->nrel; d->out[s].cli = 1; r = 0;
    }
    pthread_mutex_unlock(&d->mu);
    if (!r) MD_TRACE(d, 8, "AcquireOutputBufferIndex -> index %d time %lld flags %#x left %d", *idx, (long long)*pts, *flags, *left);
    md_put(d);
    return r;
}
static void md_dims(const Dec *d, int *w, int *h, int *stride, int *slice) {
    *w = d->w > 0 ? d->w : 1920; *h = d->h > 0 ? d->h : 1080;
    *stride = *w; *slice = *h;
}
/* The output format keys (hle_movie.c:781-800). nv12-colorspace is the SDK 4 DecoderImpl's hw-buf-ColorSpace / 32 + 1, 1 to
   5 (subsdk0+0x2d8c60); Kirby's player indexes its YUV -> RGB matrices with it: 1 BT.601 limited, 2 BT.601 full, 3 BT.709
   limited, 4 BT.709 full, 5 BT.601 limited, anything else (an unset key too) an all-zero matrix, which drew the movies
   black. What the decoder declares, else BT.709 from 720 lines up (Kirby's movies: 3). */
static void md_format(const Dec *d, void *md) {
    if (d->audio) { G.set_i32(md, "channel-count", d->ch > 0 ? d->ch : 2); G.set_i32(md, "sample-rate", d->rate > 0 ? d->rate : 48000); return; }
    int w, h, stride, slice; md_dims(d, &w, &h, &stride, &slice);
    G.set_i32(md, "width", w); G.set_i32(md, "height", h);
    G.set_rect(md, "crop", 0, 0, w - 1, h - 1);
    G.set_i32(md, "stride", stride); G.set_i32(md, "slice-height", slice);
    G.set_i32(md, "nv12-y-stride", stride); G.set_i32(md, "nv12-y-offset", 0); G.set_i32(md, "nv12-uv-offset", stride * slice);
    /* the interleaved UV plane has the luma plane's stride; the picture size again, as DecoderImpl sets it */
    G.set_i32(md, "nv12-uv-stride", stride); G.set_i32(md, "nv12-width", w); G.set_i32(md, "nv12-height", h);
#if defined(TOTK_GAME_KSA)
    int b709 = d->cs_known ? d->cs_709 : h >= 720, full = d->cs_known ? d->cs_full : 0;
    G.set_i32(md, "nv12-colorspace", (b709 ? 3 : 1) + full);
#elif defined(TOTK_GAME_SW5)
    /* nxnative's rule for a VP9 picture (hle_movie.c:796-799): the colour space and range it declares, undeclared BT.709
       from 720 lines up. SDK 10.6's DecoderImpl sets this key too (subsdk1 1.03 has the name), but main has no such
       string: SW5's player does not read it (it reads "stride" and the crop) */
    int cs = __atomic_load_n(&d->sw5_cs, __ATOMIC_RELAXED), b709 = cs == VPX_CS_BT_709 || (cs == VPX_CS_UNKNOWN && h >= 720);
    G.set_i32(md, "nv12-colorspace", (b709 ? 3 : 1) + __atomic_load_n(&d->sw5_full, __ATOMIC_RELAXED));
#endif
}
HLE_FORCE("_ZN5movie7Decoder15GetOutputFormatEPNS_9MediaDataE", "movie decoder: output format", int, h_movie_OutFmt, void **self, void *md) {
    Dec *d = md_get(self); if (!d) return MD_NO_IMPL;
    if (!md) { md_put(d); return MD_BAD_ARG; }
    md_format(d, md); MD_TRACE(d, 9, "GetOutputFormat");
    md_put(d);
    return 0;
}
HLE_FORCE("_ZN5movie7Decoder21GetOutputBufferFormatEiPNS_9MediaDataE", "movie decoder: output frame format", int, h_movie_BufFmt, void **self, int i, void *md) {
    Dec *d = md_get(self); if (!d) return MD_NO_IMPL;
    if (!md) { md_put(d); return MD_BAD_ARG; }
    md_format(d, md); MD_TRACE(d, 10, "GetOutputBufferFormat index %d", i);
    md_put(d);
    return 0;
}
HLE_FORCE("_ZN5movie7Decoder19GetOutputBufferSizeEPiS1_", "movie decoder: output buffer size (one frame)", int, h_movie_OutSize, void **self, int *size, int *mode) {
    Dec *d = md_get(self); if (!d) return MD_NO_IMPL;
    if (!size || !mode) { md_put(d); return MD_BAD_ARG; }
    /* AAC: one frame, which is what each output holds; a player sized its AudioOut buffers from it and advanced its clock by
       size / 4 samples (Mario vs. Donkey Kong, hle_movie.c:816-822). The second output is the decoder mode (SDK 4). */
    if (d->audio) {
        *size = d->type == MD_TYPE_AAC && d->ch > 0 ? (int)aac_frame_bytes(d) : MD_PCM_CAP; *mode = d->mode;
        MD_TRACE(d, 11, "GetOutputBufferSize -> %d (PCM)", *size);
    } else {
        int w, h, stride, slice; md_dims(d, &w, &h, &stride, &slice);
        *size = stride * slice * 3 / 2; *mode = d->mode;
        MD_TRACE(d, 11, "GetOutputBufferSize -> %d (%dx%d)", *size, w, h);
    }
    md_put(d);
    return 0;
}
/* One output into the client's buffer: the picture, or black (video range Y 16, UV 128) when there is none; PCM16, or
   silence for the stub; nothing for an end-of-stream output. The range is reset first: Buffer::Data() is Base() + Offset()
   and the decoder writes from the start (hle_movie.c:886-889). */
static int md_get_output(Dec *d, int i, void *buf) {
    if (!buf || i < 0 || i >= d->nout) return MD_BAD_ARG;
#if defined(TOTK_GAME_SW5)
    /* the native-texture mode: Data() is the client's texture object, nothing is written through the Buffer (sw5_movie_be.c) */
    if (d->mode == MD_MODE_TEX) return sw5_out_tex(d, i, buf);
#endif
    G.set_range(buf, 0, 0);
    lock_guest(&d->mu);
    Slot o = d->out[i];   /* the frame memory stays where it is; the pump writes only into free slots */
    pthread_mutex_unlock(&d->mu);
    uint8_t *p = G.data(buf); size_t cap = G.cap(buf);
    if (d->audio) {
        size_t n = o.has ? o.bytes : 0;
        if (!p || cap < n) { LOG("[RED] client audio output buffer is %zu bytes, this output needs %zu", cap, n); return MD_BAD_ARG; }
        if (n) { if (!o.blank && o.frm) memcpy(p, o.frm, n); else memset(p, 0, n); }
        G.set_range(buf, 0, (int)n);
        MD_TRACE(d, 12, "GetOutputBuffer index %d -> PCM %zu bytes%s", i, n, n && o.blank ? " (silence)" : "");
        return 0;
    }
    int w, h, stride, slice; md_dims(d, &w, &h, &stride, &slice);
    size_t need = (size_t)stride * slice * 3 / 2;
    if (!p || cap < need) { LOG("[RED] client output buffer is %zu bytes, a frame needs %zu", cap, need); return MD_BAD_ARG; }
    int picture = o.has && !o.blank && o.frm && o.cap >= need;
    if (picture) memcpy(p, o.frm, need);
    else { memset(p, 16, (size_t)stride * slice); memset(p + (size_t)stride * slice, 128, need - (size_t)stride * slice); }
    G.set_range(buf, 0, (int)need);
    MD_TRACE(d, 12, "GetOutputBuffer index %d -> %zu bytes%s", i, need, picture ? "" : " (black frame)");
    return 0;
}
HLE_FORCE("_ZN5movie7Decoder15GetOutputBufferEiPNS_6BufferE", "movie decoder: get a frame", int, h_movie_GetOut, void **self, int i, void *buf) {
    Dec *d = md_get(self); if (!d) return MD_NO_IMPL;
    int r = md_get_output(d, i, buf);
    md_put(d);
    return r;
}
HLE_FORCE("_ZN5movie7Decoder15GetOutputBufferEiPNS_6BufferEPNS_9MediaDataE", "movie decoder: get a frame with its format", int, h_movie_GetOutFmt,
          void **self, int i, void *buf, void *md) {
    Dec *d = md_get(self); if (!d) return MD_NO_IMPL;
    if (md) md_format(d, md);
    int r = md_get_output(d, i, buf);
    md_put(d);
    return r;
}
/* Return output slot i if the client holds it; one it does not hold (released already, or returned by a Flush) is left
   alone, as MediaCodec refuses it (hle_movie.c:913-928). A free slot lets queued packets and a drain go on. */
HLE_FORCE("_ZN5movie7Decoder24ReleaseOutputBufferIndexEi", "movie decoder: release an output index", int, h_movie_RelOut, void **self, int i) {
    Dec *d = md_get(self); if (!d) return MD_NO_IMPL;
    if (i < 0 || i >= d->nout) { md_put(d); return MD_BAD_ARG; }
    lock_guest(&d->mu);
    int held = d->out[i].cli;
#if defined(TOTK_GAME_SW5)
    /* mode 2: a client that releases what it rendered gets its rendered slots back by its own releases from now on
       (sw5_rendered; nxnative md_rel, hle_movie.c:919) */
    if (held && d->out[i].rnd) d->tex_rel = 1;
    if (held) d->out[i].rnd = 0;
#endif
    if (held) { d->out[i].used = 0; d->out[i].has = 0; d->out[i].cli = 0; }
    int queued = d->npend, drain = d->inflight || d->be_eos || d->eos_owed;
    pthread_mutex_unlock(&d->mu);
    MD_TRACE(d, 13, "release output index %d%s (%d packets queued%s)", i, held ? "" : ": not held by the client, nothing to release", queued, drain ? ", outputs owed" : "");
    if (held && (queued || drain)) md_kick(d);
    md_put(d);
    return 0;
}
HLE_FORCE("_ZN5movie7Decoder12GetLastErrorEv", "movie decoder: last error (none)", int, h_movie_LastErr, void **self) { (void)self; return 0; }

/* ---------- nvdrv: the safety net (nxnative dm/host/hle_nvdrv.c) ---------- */
/* Only the SDK movie library's own hardware decoder (NVOMX -> NvRmChannelOpen) opens /dev/nvhost-* directly; it does not run
   once the Decoder is taken over. If it ever does, opening fails (fd -1) and every ioctl, mapping and event query returns
   an error, so it takes its own failure path instead of reaching nvdrv, which sm refuses with runtime_fail. */
#define NV_ERR 3   /* NvError: not initialized */
HLE_FORCE("NvOsDrvOpen", "nvdrv open device: the host has no nvdrv, returns -1", int, h_nvos_Open, const char *path) {
    static _Atomic int red; if (!red++) LOG("[RED] nvdrv: cannot open %.64s (the host has no nvdrv; only hardware movie decoding uses it)", path ? path : "(null)");
    return -1;
}
HLE_FORCE("NvOsDrvClose", "nvdrv close device: nothing to do", void, h_nvos_Close, int fd) { (void)fd; }
HLE_FORCE("NvOsDrvIoctl", "nvdrv ioctl: returns an error", int, h_nvos_Ioctl, int fd, uint32_t req, void *arg, size_t n) { (void)fd; (void)req; (void)arg; (void)n; return NV_ERR; }
HLE_FORCE("NvOsDrvIoctl2", "nvdrv ioctl2: returns an error", int, h_nvos_Ioctl2, int fd, uint32_t req, void *arg, size_t n) { (void)fd; (void)req; (void)arg; (void)n; return NV_ERR; }
HLE_FORCE("NvOsDrvIoctl3", "nvdrv ioctl3: returns an error", int, h_nvos_Ioctl3, int fd, uint32_t req, void *arg, size_t n) { (void)fd; (void)req; (void)arg; (void)n; return NV_ERR; }
HLE_FORCE("NvOsDrvMapSharedMem", "nvdrv shared memory map: returns an error", int, h_nvos_MapShared, int fd) { (void)fd; return NV_ERR; }
HLE_FORCE("_Z17NvOsDrvQueryEventijPN2nn2os15SystemEventTypeE", "nvdrv query event: returns an error", int, h_nvos_QueryEvent, int fd, uint32_t id, void *ev) {
    (void)fd; (void)id; (void)ev; return NV_ERR;
}

/* ---------- exports ---------- */
/* At every present, on the presenting guest thread: hand over a paced output that is due (KSA_MOVIE_PACE), signal what the
   pumps made pending and what came due ("input available" after Start, a withheld input back), and take an audio codec's
   late outputs without waiting. */
void ksa_movie_tick(void) {
    if (!atomic_load_explicit(&g_ndec, memory_order_relaxed)) return;
    Dec *list[MD_MAX]; int n = md_all(list);
    uint64_t now = now_ns();
    for (int k = 0; k < n; k++) {
        Dec *d = list[k];
        if (md_paced(d)) { lock_guest(&d->mu); md_release_due(d, now); pthread_mutex_unlock(&d->mu); }
        if (!d->pk_on && d->be->blocking && (d->inflight || d->be_eos) && !pthread_mutex_trylock(&d->dmu)) {
            int away = runtime_core_away(); md_pump_locked(d, 0); pthread_mutex_unlock(&d->dmu); runtime_core_back(&away);
        }
        md_deliver(d);
        md_unref(d);
    }
}
void *ksa_movie_override(const char *name) {
    if (strncmp(name, "_ZN5movie7Decoder", 17) && strncmp(name, "NvOsDrv", 7) && strncmp(name, "_Z17NvOsDrv", 11)) return NULL;
    for (int i = 0; i < g_km_ntab; i++) if (!strcmp(name, g_km_tab[i].name)) return g_km_tab[i].fn;
    return NULL;
}
#endif
#endif /* GAME_MOVIE_HOST */
