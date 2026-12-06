/* Host test: Samurai Warriors 5's movie::Decoder host (native-harmonyos/overlay/runtime/ksa_movie.c with sw5_movie_be.c;
   docs/DESIGN-SW5.md 5.11, section 10 P2). ksa_movie.c is included here with the SW5 build's macros, as the build
   compiles it (sw5_movie_be.c comes in through it, stb_vorbis through that); libvpx is the host build of v1.15.0
   (sw5_movie_libs.sh). The guest SDK is a set of fakes that runtime_symbol hands out (movie::Buffer, movie::MediaData,
   nn::os::SignalEvent, the Decoder vtable, operator delete, Buffer::GetNvnSync); hle_nvn.c's two mode-2 functions are
   fakes too (a texture object with its own storage, a sync object), checked on their own by sw5_movie_nvn_test.c. The
   test drives the Decoder through the names ksa_movie_override answers, as a movie player does, with clips that
   sw5_movie_gen.c encoded (no game content):
     vp9      mode 1 (NV12): every packet gives one picture (outputs = packets, superframes and all), times as sent and
              rising, each picture byte for byte nxnative's md_nv12 of libvpx's own decode, the end-of-stream rules
              (no picture carries the flag; one empty output with it and the end-of-stream packet's time, from a
              separate empty packet or a flag on the last one; no input after it until a Flush), the size from the first
              key frame when Configure has none, nv12-colorspace by nxnative's rule (BT.709 3, BT.601 full 2, undeclared
              at 720 lines 3).
     tex      mode 2 (RGBA into the client's NVN texture): each picture in the texture byte for byte nxnative's md_rgba
              (red and blue swapped for a BGRA8 texture), the sync signalled at every GetOutputBuffer, the end-of-stream
              output writes nothing; a client that never releases (Super Mario Party Jamboree) gets all 72 pictures
              (more than 64 in a row) without the 16 slots running out; a client that releases (Metroid Dread) too, and
              once it has released a rendered slot, a slot it still holds is not taken from it; buffers that are no
              texture object are refused; a texture of another texel size is not written (no write is even tried) and
              its sync is signalled; after a Flush in the middle and the stream again from its key frame, a client that
              acquires two outputs before it draws either keeps both (no rendered mark survives the Flush).
     vorbis   every packet's output as long as libvorbis' (the specification's split across 31 window changes in the
              stereo clip, 11 in the 5.1 one) and the same samples within a rounding (stb_vorbis and libvorbis compute in
              float), times as sent, the end-of-stream flag on the last output with data and no empty output after it;
              after Flush, Flush, Start and the same packets again, the same samples again (byte for byte).
     stub     a Vorbis decoder without headers is not the stub: one empty output per packet with its time, and a
              Configure that brings the headers is used from the next packet on (lengths as libvorbis'); with
              SW5_MOVIE_BACKEND=stub Vorbis gives silence of exactly libvorbis' lengths, a VP9 decoder black pictures by
              time, an H.264 decoder (no SW5 backend) too; a VP9 backend that fails to open is replaced by the stub
              (black pictures by time) and a Reset tries libvpx again.
     events   delivery (docs/DESIGN-SW5.md 5.11 "事件送达", R26). The deferred signalling thread is made once, through
              the game's nn::os::CreateThread (a fake that starts a pthread), with a 4 KiB aligned 64 KiB stack, priority
              16, the body behind runtime_hle_wrap_named. E2 (no presents, no calls while the client waits): with the
              thread, Start's "input available", the input freed by a packet that gives no output (a decode error), a
              picture's output and the end-of-stream output each arrive (the pump is held on dmu across the send call,
              so only the thread can deliver); without it (SW5_MOVIE_EVENTS=present) none arrives in 300 ms, the
              watchdog counts the stall, and a call or a present delivers it. Guest code (SignalEvent) never runs on a
              thread that gave its virtual core up. Stop: no signal after it returns, with the thread on. E1 (the
              client acts only on its events; presents at 60 and 30 Hz, the thread on and off): measured. E3: an audio
              output is signalled by the call that decoded it.
     chain    every movie::Decoder name upstream movie_host.c knows (its NAMES table, cut out of the Android port's file)
              is answered by ksa_movie_override, so upstream's host is never the first answer (TOTK_MOVIE_HOST=0, the SW5
              app's default, turns it off besides: run_sw5_movie.py checks that on its own).
   A failed check prints "FAIL [group] ..."; the last line is "PASS: n checks, 0 failed" or "FAIL: ...". A crash prints
   "FAIL [group] signal n". usage: sw5_movie_test <clips folder> [group ...] (default: all). */
#include "ksa_movie.c"
#include "nxn_movie_yuv.inc"   /* run_sw5_movie.py: nxnative's md_nv12 / md_rgba (hle_movie.c:241-274 at 028a263), as nxn_md_* */
#include "movie_host.h"        /* the Android port's: MOVIE_ENTRIES */
#include "movie_host_names.inc"   /* run_sw5_movie.py: upstream movie_host.c's NAMES table, cut out as it is */
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>

static _Atomic int failures, checks;   /* the deferred thread and the present thread check too */
static const char *group = "?";
#define CHECK(c) do { checks++; if (!(c)) { failures++; fprintf(stderr, "FAIL [%s] %s:%d: %s\n", group, __FILE__, __LINE__, #c); } } while (0)
#define CHECKF(c, ...) do { checks++; if (!(c)) { failures++; fprintf(stderr, "FAIL [%s] %s:%d: %s: ", group, __FILE__, __LINE__, #c); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)
static uint64_t tnow(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec; }
static void crash(int sig) { char m[96]; int n = snprintf(m, sizeof m, "FAIL [%s] signal %d\n", group, sig); if (write(2, m, (size_t)n) < 0) {} _exit(3); }

/* ---------- runtime fakes ---------- */
_Noreturn void runtime_fail(const char *m) { fprintf(stderr, "FAIL [%s] runtime_fail: %s\n", group, m); exit(2); }
/* The virtual core: guest code (SignalEvent) must not run on a thread that gave it up (fake_signal checks) */
static __thread int t_away;
int runtime_core_away(void) { if (t_away) return 0; t_away = 1; return 1; }
void runtime_core_back(int *away) { if (*away) t_away = 0; }
static void *g_wrapped;   /* the last host function given the host-stack wrapper (as is: no stack switch here) */
void *runtime_hle_wrap_named(void *fn, const char *name) { (void)name; g_wrapped = fn; return fn; }
static uint8_t *g_bad_page;   /* PROT_NONE: host_safe_read refuses it, as the real one refuses an unmapped address */
int host_safe_read(uint64_t a, void *out, size_t n) {
    if (a < 0x10000) return 0;
    if (g_bad_page && a < (uint64_t)(uintptr_t)g_bad_page + 4096 && a + n > (uint64_t)(uintptr_t)g_bad_page) return 0;
    memcpy(out, (const void *)(uintptr_t)a, n); return 1;
}

/* ---------- the guest SDK's movie::Buffer, movie::MediaData, nn::os::EventType ---------- */
typedef struct { uint8_t *base; size_t cap; int off, size; void *sync; } FBuf;
static void fb_set_data(void *b, void *data, size_t cap) { FBuf *f = b; f->base = data; f->cap = cap; f->off = 0; f->size = 0; }
static void fb_set_range(void *b, int off, int size) { FBuf *f = b; f->off = off; f->size = size; }
static void *fb_data(const void *b) { const FBuf *f = b; return f->base ? f->base + f->off : NULL; }
static size_t fb_cap(const void *b) { return ((const FBuf *)b)->cap; }
static size_t fb_size(const void *b) { return (size_t)((const FBuf *)b)->size; }
static void *fb_sync(const void *b) { return ((const FBuf *)b)->sync; }
enum { MT_I32, MT_I64, MT_BUF, MT_STR, MT_RECT };
typedef struct { struct { char key[32]; int type; int32_t i; int64_t l; void *buf; const char *s; int r[4]; } e[40]; int n; } FMD;
static int md_find(const FMD *m, const char *k, int type) { for (int i = 0; i < m->n; i++) if (!strcmp(m->e[i].key, k) && m->e[i].type == type) return i; return -1; }
static int md_slot(FMD *m, const char *k, int type) {
    int i = md_find(m, k, type); if (i >= 0) return i;
    if (m->n == 40) runtime_fail("fake MediaData full");
    i = m->n++; snprintf(m->e[i].key, sizeof m->e[i].key, "%s", k); m->e[i].type = type; return i;
}
static void md_set_i32(void *md, const char *k, int v) { FMD *m = md; m->e[md_slot(m, k, MT_I32)].i = v; }
static void md_set_rect(void *md, const char *k, int l, int t, int r, int b) { FMD *m = md; int i = md_slot(m, k, MT_RECT); m->e[i].r[0] = l; m->e[i].r[1] = t; m->e[i].r[2] = r; m->e[i].r[3] = b; }
static bool md_find_i32(const void *md, const char *k, int *v) { int i = md_find(md, k, MT_I32); if (i < 0) return false; *v = ((const FMD *)md)->e[i].i; return true; }
static bool md_find_i64(const void *md, const char *k, int64_t *v) { int i = md_find(md, k, MT_I64); if (i < 0) return false; *v = ((const FMD *)md)->e[i].l; return true; }
static bool md_find_buf(const void *md, const char *k, void **v) { int i = md_find(md, k, MT_BUF); if (i < 0) return false; *v = ((const FMD *)md)->e[i].buf; return true; }
static bool md_find_str(const void *md, const char *k, const char **v) { int i = md_find(md, k, MT_STR); if (i < 0) return false; *v = ((const FMD *)md)->e[i].s; return true; }
static int md_count(const void *md) { return ((const FMD *)md)->n; }
static void md_put_buf(FMD *m, const char *k, FBuf *b, const uint8_t *p, uint32_t n) { b->base = (uint8_t *)p; b->cap = n; b->off = 0; b->size = (int)n; m->e[md_slot(m, k, MT_BUF)].buf = b; }
static void md_put_str(FMD *m, const char *k, const char *s) { m->e[md_slot(m, k, MT_STR)].s = s; }
static int md_get_i32(const FMD *m, const char *k) { int v = -1; return md_find_i32(m, k, &v) ? v : -1; }

/* events: every signal counts, with its time; one condition for all, as a client's MultiWait */
typedef struct { uint64_t pad; _Atomic unsigned count; _Atomic uint64_t last; } FEv;
static pthread_mutex_t g_evm = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_evc = PTHREAD_COND_INITIALIZER;
static void fake_signal(void *ev) {
    CHECKF(!t_away, "nn::os::SignalEvent (guest code) on a thread that gave its virtual core up");
    FEv *e = ev; pthread_mutex_lock(&g_evm); e->last = tnow(); e->count++; pthread_cond_broadcast(&g_evc); pthread_mutex_unlock(&g_evm);
}
/* nn::os::CreateThread / StartThread: the ThreadType keeps the entry; StartThread runs it on a pthread */
typedef struct { void (*fn)(void *); void *arg; void *stack; size_t size; int prio; } FThread;
static _Atomic int g_threads_made; static FThread g_thr_last;
static uint32_t fake_create_thread(void *tt, void (*fn)(void *), void *arg, void *stack, size_t size, int prio) {
    FThread *t = tt; t->fn = fn; t->arg = arg; t->stack = stack; t->size = size; t->prio = prio; g_thr_last = *t; g_threads_made++;
    return 0;
}
static void *fake_thread_main(void *p) { FThread *t = p; t->fn(t->arg); return NULL; }
static void fake_start_thread(void *tt) {
    pthread_t th; pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th, &a, fake_thread_main, tt)) runtime_fail("fake StartThread");
    pthread_attr_destroy(&a);
}
static void *fake_malloc(size_t n) { return malloc(n); }
static void *fake_aligned_alloc(size_t al, size_t n) { return aligned_alloc(al, n); }
static void fake_free(void *p) { free(p); }
static uint64_t g_vt[32]; static int g_deletes;
static void fake_delete(void *p) { (void)p; g_deletes++; }
void *runtime_symbol(const char *n) {
    static const struct { const char *name; void *fn; } t[] = {
        {"_ZTVN5movie7DecoderE", g_vt}, {"_ZN5movie6Buffer18SetDataAndCapacityEPvm", (void *)fb_set_data}, {"_ZN5movie6Buffer8SetRangeEii", (void *)fb_set_range},
        {"_ZNK5movie6Buffer4DataEv", (void *)fb_data}, {"_ZNK5movie6Buffer8CapacityEv", (void *)fb_cap}, {"_ZNK5movie6Buffer4SizeEv", (void *)fb_size},
        {"_ZNK5movie6Buffer10GetNvnSyncEv", (void *)fb_sync}, {"_ZN5movie9MediaData8SetInt32EPKci", (void *)md_set_i32},
        {"_ZN5movie9MediaData7SetRectEPKciiii", (void *)md_set_rect}, {"_ZNK5movie9MediaData9FindInt32EPKcPi", (void *)md_find_i32},
        {"_ZNK5movie9MediaData9FindInt64EPKcPl", (void *)md_find_i64}, {"_ZNK5movie9MediaData10FindBufferEPKcPPNS_6BufferE", (void *)md_find_buf},
        {"_ZNK5movie9MediaData10FindStringEPKcPS2_", (void *)md_find_str}, {"_ZNK5movie9MediaData12CountEntriesEv", (void *)md_count},
        {"_ZdlPv", (void *)fake_delete}, {"_ZN2nn2os11SignalEventEPNS0_9EventTypeE", (void *)fake_signal},
        {"_ZN2nn2os12CreateThreadEPNS0_10ThreadTypeEPFvPvES3_S3_mi", (void *)fake_create_thread},
        {"_ZN2nn2os11StartThreadEPNS0_10ThreadTypeE", (void *)fake_start_thread},
        {"malloc", (void *)fake_malloc}, {"aligned_alloc", (void *)fake_aligned_alloc}, {"free", (void *)fake_free}};
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) if (!strcmp(n, t[i].name)) return t[i].fn;
    return NULL;
}

/* ---------- hle_nvn.c's mode-2 pair: a texture object with its own RGBA storage, a sync object ---------- */
#define MAGIC_TEX 0x00584554u    /* 'T' 'E' 'X' 0 */
#define MAGIC_SYNC 0x434e5953u   /* 'S' 'Y' 'N' 'C' */
typedef struct { uint32_t magic; int format, width, height; uint8_t *store; int writes, attempts; } FTex;
typedef struct { uint32_t magic, fenced; uint64_t fence; int signals; } FSync;
int nvn_host_write_texture(const void *nvntex, const void *src, int w, int h, size_t row, int *tw, int *th) {
    FTex *t = (FTex *)nvntex;
    if (!t || ((uintptr_t)t & 7) || t->magic != MAGIC_TEX) return -1;
    if (tw) *tw = t->width;
    if (th) *th = t->height;
    if (src && w > 0 && h > 0) {
        t->attempts++;
        /* hle_nvn.c's refusal (-2, nothing written): a texel size other than 4 (nvn_tex.c: 0x29-0x2d 8 bytes), past the
           texture, a row shorter than the region */
        int bpb = (t->format >= 0x25 && t->format <= 0x28) || t->format == 0x37 || t->format == 0x38 || (t->format >= 0x6d && t->format <= 0x70)
                  || (t->format >= 0x99 && t->format <= 0x9c) ? 4 : 8;
        if (bpb != 4 || w > t->width || h > t->height || row < (size_t)w * 4) return -2;
        for (int y = 0; y < h; y++) memcpy(t->store + (size_t)y * t->width * 4, (const uint8_t *)src + (size_t)y * row, (size_t)w * 4);
        t->writes++;
    }
    return t->format;
}
int nvn_host_signal_sync(void *nvnsync) {
    FSync *o = nvnsync;
    if (!o || ((uintptr_t)o & 7) || o->magic != MAGIC_SYNC) return -1;
    o->fence = 0; o->fenced = 1; o->signals++; return 0;
}

/* ---------- the Decoder through its names ---------- */
static struct {
    void (*ctor)(void **, int, int, int, int); void (*d1)(void **);
    int (*configure)(void **, void *), (*regev)(void **, void **), (*start)(void **), (*stop)(void **), (*flush)(void **), (*reset)(void **);
    int (*acq_in)(void **, int *, int *), (*get_in)(void **, int, void *), (*send)(void **, int, int, int, int64_t, uint32_t);
    int (*acq_out)(void **, int *, int64_t *, uint32_t *, int *), (*get_out)(void **, int, void *), (*rel_out)(void **, int);
    int (*out_fmt)(void **, void *), (*buf_fmt)(void **, int, void *), (*out_size)(void **, int *, int *);
} D;
static void *name_fn(const char *n) { void *f = ksa_movie_override(n); if (!f) { fprintf(stderr, "FAIL [names] %s not answered\n", n); exit(2); } return f; }
static void load_names(void) {
    D.ctor = name_fn("_ZN5movie7DecoderC1ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeEi");
    D.d1 = name_fn("_ZN5movie7DecoderD1Ev");
    D.configure = name_fn("_ZN5movie7Decoder9ConfigureEPNS_9MediaDataE");
    D.regev = name_fn("_ZN5movie7Decoder20RegisterClientEventsEPNS_13DecoderEventsE");
    D.start = name_fn("_ZN5movie7Decoder5StartEv"); D.stop = name_fn("_ZN5movie7Decoder4StopEv"); D.flush = name_fn("_ZN5movie7Decoder5FlushEv");
    D.reset = name_fn("_ZN5movie7Decoder5ResetEv");
    D.acq_in = name_fn("_ZN5movie7Decoder23AcquireInputBufferIndexEPiS1_");
    D.get_in = name_fn("_ZN5movie7Decoder14GetInputBufferEiPNS_6BufferE");
    D.send = name_fn("_ZN5movie7Decoder24SendInputBufferForDecodeEiiilj");
    D.acq_out = name_fn("_ZN5movie7Decoder24AcquireOutputBufferIndexEPiPlPjS1_");
    D.get_out = name_fn("_ZN5movie7Decoder15GetOutputBufferEiPNS_6BufferE");
    D.rel_out = name_fn("_ZN5movie7Decoder24ReleaseOutputBufferIndexEi");
    D.out_fmt = name_fn("_ZN5movie7Decoder15GetOutputFormatEPNS_9MediaDataE");
    D.buf_fmt = name_fn("_ZN5movie7Decoder21GetOutputBufferFormatEiPNS_9MediaDataE");
    D.out_size = name_fn("_ZN5movie7Decoder19GetOutputBufferSizeEPiS1_");
}
typedef struct { void *obj[4]; FEv ev[4]; void *evtab[4]; FBuf in; } Player;
static void player_make(Player *p, int type, int fmt, int mode) {
    memset(p, 0, sizeof *p);
    for (int i = 0; i < 4; i++) p->evtab[i] = &p->ev[i];
    D.ctor(p->obj, type, fmt, mode, 16);
    CHECKF(p->obj[0] == (void *)((uint8_t *)g_vt + 0x10) && p->obj[1] != NULL, "type %d output %d mode %d: no host decoder", type, fmt, mode);
}
static void player_start(Player *p, FMD *md) { CHECK(D.configure(p->obj, md) == 0); CHECK(D.regev(p->obj, p->evtab) == 0); CHECK(D.start(p->obj) == 0); }
static void player_free(Player *p) { D.d1(p->obj); CHECK(p->obj[1] == NULL); }
/* 1 sent, 0 no input free now */
static int feed(Player *p, const void *data, uint32_t n, int64_t pts, uint32_t flags) {
    int idx = -1, left = 0;
    if (D.acq_in(p->obj, &idx, &left)) return 0;
    CHECK(D.get_in(p->obj, idx, &p->in) == 0);
    CHECK(fb_cap(&p->in) >= n);
    if (n) memcpy(fb_data(&p->in), data, n);
    CHECK(D.send(p->obj, idx, 0, (int)n, pts, flags) == 0);
    return 1;
}
static Dec *host_of(Player *p) { return md_get(p->obj); }   /* with a reference: md_unref after */

/* ---------- clips ---------- */
typedef struct { uint8_t *data; uint32_t n; int64_t pts; uint32_t flags; } Pkt;
typedef struct { int kind, w, h, ch, rate, nhdr, npkt; uint8_t *hdr[3]; uint32_t hdrn[3]; Pkt *pk; uint32_t *refn; int16_t **ref; } Clip;
static const char *g_clips;
static uint32_t rd32(FILE *f) { uint32_t v = 0; if (fread(&v, 4, 1, f) != 1) runtime_fail("clip: short read"); return v; }
static Clip load_clip(const char *name) {
    Clip c; memset(&c, 0, sizeof c);
    char path[1024]; snprintf(path, sizeof path, "%s/%s.pkt", g_clips, name);
    FILE *f = fopen(path, "rb"); if (!f) runtime_fail(path);
    char magic[4]; if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "SW5P", 4) || rd32(f) != 1) runtime_fail("clip: not a version 1 SW5P file");
    c.kind = (int)rd32(f); c.w = (int)rd32(f); c.h = (int)rd32(f); c.ch = (int)rd32(f); c.rate = (int)rd32(f);
    c.nhdr = (int)rd32(f); if (c.nhdr > 3) runtime_fail("clip: headers");
    for (int k = 0; k < c.nhdr; k++) { c.hdrn[k] = rd32(f); c.hdr[k] = malloc(c.hdrn[k] + 1); if (fread(c.hdr[k], 1, c.hdrn[k], f) != c.hdrn[k]) runtime_fail("clip: header"); }
    c.npkt = (int)rd32(f); c.pk = calloc((size_t)c.npkt, sizeof *c.pk);
    for (int i = 0; i < c.npkt; i++) {
        c.pk[i].n = rd32(f); if (fread(&c.pk[i].pts, 8, 1, f) != 1) runtime_fail("clip: time"); c.pk[i].flags = rd32(f);
        c.pk[i].data = malloc(c.pk[i].n + 1); if (fread(c.pk[i].data, 1, c.pk[i].n, f) != c.pk[i].n) runtime_fail("clip: packet");
    }
    fclose(f);
    if (c.kind == 2) {
        snprintf(path, sizeof path, "%s/%s.ref", g_clips, name);
        if (!(f = fopen(path, "rb"))) runtime_fail(path);
        if ((int)rd32(f) != c.npkt) runtime_fail("ref: packet count");
        c.refn = calloc((size_t)c.npkt, sizeof *c.refn); c.ref = calloc((size_t)c.npkt, sizeof *c.ref);
        for (int i = 0; i < c.npkt; i++) {
            c.refn[i] = rd32(f); c.ref[i] = malloc((size_t)c.refn[i] * 2 + 2);
            if (fread(c.ref[i], 2, c.refn[i], f) != c.refn[i]) runtime_fail("ref: values");
        }
        fclose(f);
    }
    return c;
}
static void free_clip(Clip *c) {
    for (int k = 0; k < c->nhdr; k++) free(c->hdr[k]);
    for (int i = 0; i < c->npkt; i++) { free(c->pk[i].data); if (c->ref) free(c->ref[i]); }
    free(c->pk); free(c->refn); free(c->ref);
}
/* libvpx's own decode of every packet (the shown picture of each), converted by nxnative's functions */
static uint8_t **reference_pictures(const Clip *c, int rgba, int w, int h) {
    vpx_codec_ctx_t v; vpx_codec_dec_cfg_t cfg = {.threads = 1};
    if (vpx_codec_dec_init(&v, vpx_codec_vp9_dx(), &cfg, 0)) runtime_fail("reference VP9 decoder");
    uint8_t **out = calloc((size_t)c->npkt, sizeof *out);
    for (int i = 0; i < c->npkt; i++) {
        if (vpx_codec_decode(&v, c->pk[i].data, c->pk[i].n, NULL, 0)) runtime_fail("reference VP9 decode");
        vpx_codec_iter_t it = NULL; vpx_image_t *im, *last = NULL; while ((im = vpx_codec_get_frame(&v, &it))) last = im;
        if (!last) runtime_fail("reference VP9: a packet without a picture");
        size_t need = rgba ? (size_t)w * h * 4 : (size_t)w * h * 3 / 2;
        out[i] = malloc(need);
        if (rgba) nxn_md_rgba(last, out[i], w, h); else nxn_md_nv12(last, out[i], w, h);
    }
    vpx_codec_destroy(&v);
    return out;
}

/* ---------- vp9: mode 1 ---------- */
static void test_vp9_clip(const char *name, int give_size, int separate_eos, int want_cs) {
    Clip c = load_clip(name);
    uint8_t **ref = reference_pictures(&c, 0, c.w, c.h);
    Player p; player_make(&p, MD_TYPE_VP9, MD_FMT_NV12, MD_MODE_CPU);
    FMD md; memset(&md, 0, sizeof md); md_put_str(&md, "mime", "video/x-vnd.on2.vp9");
    if (give_size) { md_set_i32(&md, "width", c.w); md_set_i32(&md, "height", c.h); }
    player_start(&p, &md);
    int sent = 0, eos_sent = 0, pics = 0, eos_out = 0, bad_order = 0, eos_pic = 0, mismatched = 0, after_eos_input = -1;
    int64_t eos_pts = separate_eos ? c.pk[c.npkt - 1].pts + 33333 : c.pk[c.npkt - 1].pts, last = INT64_MIN;
    size_t cap = 0; uint8_t *buf = NULL; FBuf ob; memset(&ob, 0, sizeof ob);
    uint64_t progress = tnow();
    while (!eos_out) {
        while (!eos_sent) {
            if (sent < c.npkt) {
                uint32_t fl = !separate_eos && sent == c.npkt - 1 ? MD_FLAG_EOS : 0;
                if (!feed(&p, c.pk[sent].data, c.pk[sent].n, c.pk[sent].pts, fl)) break;
                if (++sent == c.npkt && !separate_eos) eos_sent = 1;
            } else { if (!feed(&p, NULL, 0, eos_pts, MD_FLAG_EOS)) break; eos_sent = 1; }
            progress = tnow();
        }
        if (eos_sent && after_eos_input < 0) { int idx, left; after_eos_input = D.acq_in(p.obj, &idx, &left); }
        int idx = -1, left = 0; int64_t pts = 0; uint32_t fl = 0;
        if (D.acq_out(p.obj, &idx, &pts, &fl, &left)) {
            if (tnow() - progress > 3000000000ull) { CHECKF(0, "%s: stuck: %d of %d pictures, %d packets sent", name, pics, c.npkt, sent); break; }
            usleep(200); continue;
        }
        progress = tnow();
        int size = 0, mode = 0; CHECK(D.out_size(p.obj, &size, &mode) == 0); CHECK(mode == MD_MODE_CPU);
        if ((size_t)size > cap) { free(buf); cap = (size_t)size; buf = malloc(cap); }
        fb_set_data(&ob, buf, cap);
        FMD of; memset(&of, 0, sizeof of); CHECK(D.buf_fmt(p.obj, idx, &of) == 0);
        CHECK(D.get_out(p.obj, idx, &ob) == 0);
        if (fl & MD_FLAG_EOS) {
            eos_out = 1; CHECKF(pts == eos_pts, "%s: the end-of-stream output's time %lld, the packet's %lld", name, (long long)pts, (long long)eos_pts);
        } else {
            if (pics < c.npkt) {
                if (pts != c.pk[pics].pts || pts <= last) bad_order++;
                if (ob.size != c.w * c.h * 3 / 2 || memcmp(buf, ref[pics], (size_t)c.w * c.h * 3 / 2)) mismatched++;
            }
            last = pts; pics++;
        }
        if ((fl & MD_FLAG_EOS) && ob.size && buf[0] != 16) eos_pic++;   /* the empty output reads as black, never a picture */
        if (pics == 1 && !(fl & MD_FLAG_EOS)) {
            CHECKF(md_get_i32(&of, "width") == c.w && md_get_i32(&of, "height") == c.h, "%s: output format %dx%d, the clip %dx%d", name, md_get_i32(&of, "width"), md_get_i32(&of, "height"), c.w, c.h);
            CHECK(md_get_i32(&of, "stride") == c.w && md_get_i32(&of, "nv12-uv-offset") == c.w * c.h);
            CHECKF(md_get_i32(&of, "nv12-colorspace") == want_cs, "%s: nv12-colorspace %d, want %d", name, md_get_i32(&of, "nv12-colorspace"), want_cs);
        }
        CHECK(D.rel_out(p.obj, idx) == 0);
    }
    int supers = 0; for (int i = 0; i < c.npkt; i++) supers += (c.pk[i].flags & 2) != 0;
    CHECKF(pics == c.npkt, "%s: %d pictures for %d packets (%d superframes among them)", name, pics, c.npkt, supers);
    CHECKF(bad_order == 0, "%s: %d pictures out of order or with another time", name, bad_order);
    CHECKF(mismatched == 0, "%s: %d pictures differ from nxnative's md_nv12 of libvpx's decode", name, mismatched);
    CHECK(eos_pic == 0);
    CHECKF(after_eos_input == MD_NO_INPUT, "%s: input after the end-of-stream packet: %#x", name, after_eos_input);
    /* a Flush gives input again */
    CHECK(D.flush(p.obj) == 0); CHECK(D.start(p.obj) == 0);
    { int idx, left; CHECK(D.acq_in(p.obj, &idx, &left) == 0); }
    player_free(&p);
    for (int i = 0; i < c.npkt; i++) free(ref[i]);
    free(ref); free(buf); free_clip(&c);
    fprintf(stderr, "  vp9 %s: %d pictures for %d packets (%d superframes), times in order, NV12 as nxnative's, end of stream %s\n", name, pics, c.npkt, supers,
            separate_eos ? "by an empty packet" : "on the last packet");
}
static void test_vp9(void) {
    group = "vp9";
    test_vp9_clip("vp9_a", 1, 1, 3);   /* superframes, BT.709 limited: 3 */
    test_vp9_clip("vp9_b", 0, 0, 2);   /* the size from the key frame; BT.601 full range: 2 */
    test_vp9_clip("vp9_c", 1, 1, 3);   /* 1280x720, undeclared: BT.709 from 720 lines up */
}

/* ---------- tex: mode 2 ---------- */
static FTex *tex_new(int format, int w, int h) {
    FTex *t = aligned_alloc(16, (sizeof(FTex) + 15) / 16 * 16); memset(t, 0, sizeof *t);
    t->magic = MAGIC_TEX; t->format = format; t->width = w; t->height = h; t->store = calloc((size_t)w * h, 4);
    return t;
}
static FSync *sync_new(void) { FSync *s = aligned_alloc(16, (sizeof(FSync) + 15) / 16 * 16); memset(s, 0, sizeof *s); s->magic = MAGIC_SYNC; return s; }
/* client 0: never releases (Super Mario Party Jamboree); 1: releases after each GetOutputBuffer (Metroid Dread) */
static void test_tex_clip(const char *name, int format, int client, int max_frames) {
    Clip c = load_clip(name);
    int n = max_frames && max_frames < c.npkt ? max_frames : c.npkt;
    uint8_t **ref = reference_pictures(&c, 1, c.w, c.h);
    Player p; player_make(&p, MD_TYPE_VP9, MD_FMT_ABGR, MD_MODE_TEX);
    FMD md; memset(&md, 0, sizeof md); md_set_i32(&md, "width", c.w); md_set_i32(&md, "height", c.h);
    player_start(&p, &md);
    FTex *tex = tex_new(format, c.w, c.h); FSync *sy = sync_new();
    FBuf tb; memset(&tb, 0, sizeof tb); fb_set_data(&tb, tex, 8); tb.sync = sy;
    int bgr = format >= 0x99 && format <= 0x9c;
    int sent = 0, eos_sent = 0, pics = 0, eos_out = 0, gets = 0, mismatched = 0, writes_at_eos = -1;
    uint64_t progress = tnow();
    while (!eos_out) {
        while (!eos_sent) {
            if (sent < n) { if (!feed(&p, c.pk[sent].data, c.pk[sent].n, c.pk[sent].pts, 0)) break; sent++; }
            else { if (!feed(&p, NULL, 0, -1, MD_FLAG_EOS)) break; eos_sent = 1; }
            progress = tnow();
        }
        int idx = -1, left = 0; int64_t pts = 0; uint32_t fl = 0;
        if (D.acq_out(p.obj, &idx, &pts, &fl, &left)) {
            if (tnow() - progress > 3000000000ull) { CHECKF(0, "%s: stuck at %d of %d pictures (%s client, %d packets sent): the slots ran out", name, pics, n, client ? "releasing" : "never-releasing", sent); break; }
            usleep(200); continue;
        }
        progress = tnow();
        if (fl & MD_FLAG_EOS) writes_at_eos = tex->writes;
        CHECK(D.get_out(p.obj, idx, &tb) == 0); gets++;
        if (fl & MD_FLAG_EOS) { eos_out = 1; CHECKF(tex->writes == writes_at_eos, "%s: the end-of-stream output wrote the texture", name); }
        else {
            if (pics < n) {
                const uint8_t *want = ref[pics], *got = tex->store; size_t bytes = (size_t)c.w * c.h * 4, bad = 0;
                for (size_t k = 0; k < bytes; k += 4)
                    bad += bgr ? (got[k] != want[k + 2] || got[k + 1] != want[k + 1] || got[k + 2] != want[k] || got[k + 3] != want[k + 3]) : memcmp(got + k, want + k, 4) != 0;
                if (bad) mismatched++;
            }
            pics++;
        }
        if (client == 1) CHECK(D.rel_out(p.obj, idx) == 0);
    }
    CHECKF(pics == n, "%s: %d pictures of %d", name, pics, n);
    CHECKF(mismatched == 0, "%s: %d pictures in the texture differ from nxnative's md_rgba%s", name, mismatched, bgr ? " (BGR order)" : "");
    CHECKF(sy->signals == gets && sy->fenced == 1 && sy->fence == 0, "%s: sync signalled %d times for %d outputs", name, sy->signals, gets);
    CHECK(tex->writes == pics);
    { Dec *d = host_of(&p); CHECK(d && d->tex_rel == client); if (d) md_unref(d); }
    player_free(&p);
    for (int i = 0; i < c.npkt; i++) free(ref[i]);
    free(ref); free(tex->store); free(tex); free(sy); free_clip(&c);
    fprintf(stderr, "  tex %s: %d pictures through a %s texture, %s client, sync signalled %d times\n", name, pics, bgr ? "BGRA8" : "RGBA8", client ? "releasing" : "never-releasing", gets);
}
/* Once the client released a rendered slot, a slot it still holds stays its own: acquire i, write i, acquire j, write j,
   then both releases find their slot held (nxnative md_rendered / md_rel, TSUKIHIME) */
static void test_tex_holds_two(void) {
    Clip c = load_clip("vp9_b");
    Player p; player_make(&p, MD_TYPE_VP9, MD_FMT_ABGR, MD_MODE_TEX);
    FMD md; memset(&md, 0, sizeof md); md_set_i32(&md, "width", c.w); md_set_i32(&md, "height", c.h);
    player_start(&p, &md);
    FTex *tex = tex_new(0x25, c.w, c.h); FBuf tb; memset(&tb, 0, sizeof tb); fb_set_data(&tb, tex, 8);
    for (int i = 0; i < 4; i++) CHECK(feed(&p, c.pk[i].data, c.pk[i].n, c.pk[i].pts, 0));
    int ix[3] = {-1, -1, -1}; int64_t pts; uint32_t fl; int left;
    for (int k = 0; k < 3; k++) {
        uint64_t t0 = tnow();
        while (D.acq_out(p.obj, &ix[k], &pts, &fl, &left) && tnow() - t0 < 3000000000ull) usleep(200);
        CHECK(ix[k] >= 0); if (ix[k] < 0) break;
        CHECK(D.get_out(p.obj, ix[k], &tb) == 0);
        if (k == 0) CHECK(D.rel_out(p.obj, ix[0]) == 0);   /* the client releases what it rendered: from now on it gives slots back */
    }
    Dec *d = host_of(&p);
    if (d && ix[1] >= 0 && ix[2] >= 0) {
        CHECKF(d->tex_rel == 1, "the client's release of a rendered slot was not noted");
        CHECKF(d->out[ix[1]].cli == 1 && d->out[ix[2]].cli == 1, "a rendered slot the client still holds was taken back (slots %d %d: %d %d)", ix[1], ix[2], d->out[ix[1]].cli, d->out[ix[2]].cli);
    }
    if (d) md_unref(d);
    player_free(&p); free(tex->store); free(tex); free_clip(&c);
}
static void test_tex_refused(void) {
    Clip c = load_clip("vp9_b");
    Player p; player_make(&p, MD_TYPE_VP9, MD_FMT_ABGR, MD_MODE_TEX);
    FMD md; memset(&md, 0, sizeof md); player_start(&p, &md);
    CHECK(feed(&p, c.pk[0].data, c.pk[0].n, c.pk[0].pts, 0));
    int idx = -1, left; int64_t pts; uint32_t fl; uint64_t t0 = tnow();
    while (D.acq_out(p.obj, &idx, &pts, &fl, &left) && tnow() - t0 < 3000000000ull) usleep(200);
    CHECK(idx >= 0);
    FBuf b; memset(&b, 0, sizeof b);
    static uint64_t notex[8] = {0x1234};
    fb_set_data(&b, g_bad_page, 8); CHECK(D.get_out(p.obj, idx, &b) == MD_BAD_ARG);           /* unreadable */
    fb_set_data(&b, notex, 8); CHECK(D.get_out(p.obj, idx, &b) == MD_BAD_ARG);                 /* not a texture object */
    fb_set_data(&b, (uint8_t *)notex + 4, 8); CHECK(D.get_out(p.obj, idx, &b) == MD_BAD_ARG);  /* misaligned */
    FTex *tex = tex_new(0x25, c.w, c.h);
    fb_set_data(&b, tex, 4); CHECK(D.get_out(p.obj, idx, &b) == MD_BAD_ARG);                   /* capacity under 8 */
    fb_set_data(&b, tex, 8); CHECK(D.get_out(p.obj, idx, &b) == 0); CHECK(tex->writes == 1);
    player_free(&p); free(tex->store); free(tex); free_clip(&c);
}
/* an output within 3 s (the pump decodes on its own thread) */
static int acquire_out(Player *p, int *idx, int64_t *pts, uint32_t *fl) {
    int left; uint64_t t0 = tnow();
    while (D.acq_out(p->obj, idx, pts, fl, &left)) { if (tnow() - t0 > 3000000000ull) return 0; usleep(200); }
    return 1;
}
/* A Flush in the middle of a movie, Start, the stream again from its key frame, and a client that never releases and
   acquires two outputs before it draws either (md_reset clears the rendered marks, nxnative hle_movie.c:678): drawing
   the first must not take the second back, which the client holds, and the second must show its own picture. Before
   the Flush the client drew two, so slot 1 (drawn last) carries the mark that must not survive it, and after the Flush
   the pump fills slots 0, 1, ... again: the second output acquired is slot 1. */
static void test_tex_flush(void) {
    Clip c = load_clip("vp9_a");
    uint8_t **ref = reference_pictures(&c, 1, c.w, c.h);
    Player p; player_make(&p, MD_TYPE_VP9, MD_FMT_ABGR, MD_MODE_TEX);
    FMD md; memset(&md, 0, sizeof md); md_set_i32(&md, "width", c.w); md_set_i32(&md, "height", c.h);
    player_start(&p, &md);
    FTex *tex = tex_new(0x25, c.w, c.h); FSync *sy = sync_new(); FBuf tb; memset(&tb, 0, sizeof tb); fb_set_data(&tb, tex, 8); tb.sync = sy;
    for (int i = 0; i < 4; i++) CHECK(feed(&p, c.pk[i].data, c.pk[i].n, c.pk[i].pts, 0));
    int a = -1, b = -1, s1 = -1, s2 = -1; int64_t pts; uint32_t fl;
    CHECK(acquire_out(&p, &a, &pts, &fl) && D.get_out(p.obj, a, &tb) == 0);
    CHECK(acquire_out(&p, &b, &pts, &fl) && D.get_out(p.obj, b, &tb) == 0);   /* drawing b gives a back; b is the rendered one */
    Dec *d = host_of(&p);
    int marked = d && b >= 0 ? d->out[b].rnd : -1;
    if (d) md_unref(d);
    CHECKF(marked == 1, "before the Flush: slot %d, drawn last, is not marked rendered", b);
    CHECK(D.flush(p.obj) == 0); CHECK(D.start(p.obj) == 0);
    for (int i = 0; i < 4; i++) CHECK(feed(&p, c.pk[i].data, c.pk[i].n, c.pk[i].pts, 0));   /* from the key frame again */
    CHECK(acquire_out(&p, &s1, &pts, &fl)); CHECK(acquire_out(&p, &s2, &pts, &fl));    /* two held before either is drawn */
    CHECKF(s2 == b && s1 != b, "after the Flush the outputs came in slots %d, %d (slot %d expected second): the case is not set up", s1, s2, b);
    if (s1 >= 0 && s2 >= 0) {
        CHECK(D.get_out(p.obj, s1, &tb) == 0);
        CHECKF(!memcmp(tex->store, ref[0], (size_t)c.w * c.h * 4), "after the Flush: the first picture drawn is not the key frame's");
        d = host_of(&p);
        int held = d && d->out[s2].cli && d->out[s2].has;
        if (d) md_unref(d);
        CHECKF(held, "after the Flush: drawing slot %d took slot %d back while the client holds it (its rendered mark from before the Flush)", s1, s2);
        CHECK(D.get_out(p.obj, s2, &tb) == 0);
        CHECKF(!memcmp(tex->store, ref[1], (size_t)c.w * c.h * 4), "after the Flush: slot %d drew another picture than the stream's second", s2);
    }
    player_free(&p);
    for (int i = 0; i < c.npkt; i++) free(ref[i]);
    free(ref); free(tex->store); free(tex); free(sy); free_clip(&c);
    fprintf(stderr, "  tex flush: rendered mark in slot %d before the Flush; after it slots %d and %d held together, both drawn with their own pictures\n", b, s1, s2);
}
/* A texture of a format that is not 4 bytes a texel (0x29: 8): no write is tried (write_texels would stop the process on
   its row), GetOutputBuffer succeeds and the sync is signalled */
static void test_tex_format(void) {
    Clip c = load_clip("vp9_b");
    Player p; player_make(&p, MD_TYPE_VP9, MD_FMT_ABGR, MD_MODE_TEX);
    FMD md; memset(&md, 0, sizeof md); md_set_i32(&md, "width", c.w); md_set_i32(&md, "height", c.h);
    player_start(&p, &md);
    FTex *tex = tex_new(0x29, c.w, c.h); FSync *sy = sync_new(); FBuf tb; memset(&tb, 0, sizeof tb); fb_set_data(&tb, tex, 8); tb.sync = sy;
    CHECK(feed(&p, c.pk[0].data, c.pk[0].n, c.pk[0].pts, 0));
    int idx = -1; int64_t pts; uint32_t fl;
    CHECK(acquire_out(&p, &idx, &pts, &fl));
    if (idx >= 0) CHECK(D.get_out(p.obj, idx, &tb) == 0);
    CHECKF(tex->attempts == 0 && tex->writes == 0, "a texture of format 0x29 (8 bytes a texel): %d writes tried", tex->attempts);
    CHECKF(sy->signals == 1, "a texture of format 0x29: its sync signalled %d times", sy->signals);
    player_free(&p); free(tex->store); free(tex); free(sy); free_clip(&c);
}
static void test_tex(void) {
    group = "tex";
    test_tex_clip("vp9_a", 0x25, 0, 0);   /* RGBA8, 72 pictures, the client never releases (> 64 in a row) */
    test_tex_clip("vp9_a", 0x38, 1, 0);   /* RGBA8_SRGB, the client releases */
    test_tex_clip("vp9_b", 0x9a, 0, 0);   /* BGRA8, BT.601 full range */
    test_tex_clip("vp9_c", 0x25, 0, 0);   /* 1280x720, undeclared colour space */
    test_tex_holds_two();
    test_tex_refused();
    test_tex_flush();
    test_tex_format();
}

/* ---------- vorbis ---------- */
typedef struct { int got, n, k; int64_t pts; uint32_t flags; int16_t *v; } AOut;
/* send packet k (flags) and take what it gave: the decode runs inside the call (an audio decoder) */
static int audio_step(Player *p, const Clip *c, int k, uint32_t flags, AOut *o) {
    memset(o, 0, sizeof *o);
    if (!feed(p, c->pk[k].data, c->pk[k].n, c->pk[k].pts, flags)) return -1;
    int idx = -1, left; int64_t pts; uint32_t fl;
    if (D.acq_out(p->obj, &idx, &pts, &fl, &left)) return 0;
    static uint8_t buf[MD_PCM_CAP]; FBuf ob; memset(&ob, 0, sizeof ob); fb_set_data(&ob, buf, sizeof buf);
    CHECK(D.get_out(p->obj, idx, &ob) == 0);
    o->got = 1; o->n = ob.size / 2; o->pts = pts; o->flags = fl; o->k = k;
    o->v = malloc((size_t)ob.size + 2); memcpy(o->v, buf, (size_t)ob.size);
    CHECK(D.rel_out(p->obj, idx) == 0);
    int idx2; CHECK(D.acq_out(p->obj, &idx2, &pts, &fl, &left) == MD_NO_OUTPUT);   /* one output per packet at most */
    return 1;
}
static Player *vorbis_player(Player *p, const Clip *c, int headers) {
    player_make(p, MD_TYPE_VORBIS, MD_FMT_PCM16, MD_MODE_CPU);
    static FMD md; static FBuf b0, b1; memset(&md, 0, sizeof md);
    md_put_str(&md, "mime", "audio/vorbis"); md_set_i32(&md, "channel-count", c->ch); md_set_i32(&md, "sample-rate", c->rate);
    if (headers) { md_put_buf(&md, "csd-0", &b0, c->hdr[0], c->hdrn[0]); md_put_buf(&md, "csd-1", &b1, c->hdr[2], c->hdrn[2]); }
    player_start(p, &md);
    return p;
}
static void test_vorbis_clip(const char *name) {
    Clip c = load_clip(name);
    Player p; vorbis_player(&p, &c, 1);
    int outs = 0, len_bad = 0, first_bad = -1, time_bad = 0, eos_ok = 0; long maxdiff = 0; double sumdiff = 0; long nvals = 0;
    AOut *run = calloc((size_t)c.npkt, sizeof *run);
    for (int k = 0; k < c.npkt; k++) {
        uint32_t fl = k == c.npkt - 1 ? MD_FLAG_EOS : 0;
        int r = audio_step(&p, &c, k, fl, &run[k]);
        CHECK(r >= 0);
        int want = (int)c.refn[k];
        if ((r == 1 ? run[k].n : 0) != want) { len_bad++; if (first_bad < 0) first_bad = k; continue; }
        if (r != 1) continue;
        outs++;
        if (run[k].pts != c.pk[k].pts) time_bad++;
        if (k == c.npkt - 1) eos_ok = (run[k].flags & MD_FLAG_EOS) != 0; else CHECK(!(run[k].flags & MD_FLAG_EOS));
        for (int i = 0; i < want; i++) { long dlt = labs((long)run[k].v[i] - c.ref[k][i]); if (dlt > maxdiff) maxdiff = dlt; sumdiff += (double)dlt; nvals++; }
    }
    CHECKF(len_bad == 0, "%s: %d packets' outputs differ in length from libvorbis' (first: packet %d, %d values against %u)", name, len_bad, first_bad,
           first_bad >= 0 && run[first_bad].got ? run[first_bad].n : 0, first_bad >= 0 ? c.refn[first_bad] : 0);
    CHECKF(maxdiff <= 8 && nvals && sumdiff / (double)nvals < 0.5, "%s: samples against libvorbis' differ by up to %ld (mean %.3f)", name, maxdiff, nvals ? sumdiff / (double)nvals : 0.0);
    CHECK(time_bad == 0);
    CHECKF(eos_ok, "%s: the last output does not carry the end of stream", name);
    { int idx, left; int64_t pts; uint32_t fl; CHECK(D.acq_out(p.obj, &idx, &pts, &fl, &left) == MD_NO_OUTPUT); }   /* no empty output after it */
    FMD of; memset(&of, 0, sizeof of); CHECK(D.out_fmt(p.obj, &of) == 0);
    CHECK(md_get_i32(&of, "channel-count") == c.ch && md_get_i32(&of, "sample-rate") == c.rate);
    int size = 0, mode = 0; CHECK(D.out_size(p.obj, &size, &mode) == 0 && size == MD_PCM_CAP);
    player_free(&p);
    /* Flush, Flush, Start, the same packets again: the same samples again (docs/reference/movies.md:268-277) */
    Player q; vorbis_player(&q, &c, 1);
    int cut = c.npkt / 2, again = 0, same = 0, missing = 0, extra = 0;
    for (int k = 0; k < cut; k++) { AOut o; CHECK(audio_step(&q, &c, k, 0, &o) >= 0); free(o.v); }
    CHECK(D.flush(q.obj) == 0); CHECK(D.flush(q.obj) == 0); CHECK(D.start(q.obj) == 0);
    for (int k = 0; k < c.npkt; k++) {
        AOut o; int r = audio_step(&q, &c, k, k == c.npkt - 1 ? MD_FLAG_EOS : 0, &o);
        if (run[k].got) { if (r == 1) { again++; same += o.n == run[k].n && !memcmp(o.v, run[k].v, (size_t)o.n * 2); } else missing++; }
        else extra += r == 1;   /* the first packet of the restarted stream only primes a fresh decoder */
        free(o.v);
    }
    CHECKF(missing == 0 && extra == 0 && same == outs, "%s: after Flush and Start, %d of %d outputs came again (%d byte for byte, %d missing: silent, %d more than a fresh decoder gives)",
           name, again, outs, same, missing, extra);
    player_free(&q);
    for (int k = 0; k < c.npkt; k++) free(run[k].v);
    free(run);
    fprintf(stderr, "  vorbis %s: %d outputs for %d packets, lengths as libvorbis', samples within %ld (mean %.3f), the same %d again after a Flush\n",
            name, outs, c.npkt, maxdiff, nvals ? sumdiff / (double)nvals : 0.0, same);
    free_clip(&c);
}
/* stb_vorbis puts itself into its page search when it cannot decode a packet (it calls stb_vorbis_flush_pushdata; with a
   libvorbis stream of two modes no garbled packet reaches that path here: 16 decoded without it), and from there the
   one-page-per-packet feed gives nothing again. The same call, made on the backend's decoder between two packets, stands
   for it: the backend opens it again from the headers and the sound goes on (one packet primes the new decoder) */
static void test_vorbis_lost(void) {
    Clip c = load_clip("vorbis_st");
    Player p; vorbis_player(&p, &c, 1);
    int k = 0, cut = 60, garbage = 0, outs_after = 0, loud_after = 0;
    for (; k < cut; k++) { AOut o; CHECK(audio_step(&p, &c, k, 0, &o) >= 0); free(o.v); }
    uint32_t seed = 1;
    for (garbage = 0; garbage < 16; garbage++) {   /* garbled copies of packet `cut`, its mode byte kept: decoded as noise, no lost place */
        uint8_t bad[2048]; uint32_t n = c.pk[cut].n < sizeof bad ? c.pk[cut].n : (uint32_t)sizeof bad;
        memcpy(bad, c.pk[cut].data, n);
        for (uint32_t i = 1; i < n; i++) { seed = seed * 1103515245u + 12345u; bad[i] = (uint8_t)(seed >> 16); }
        CHECK(feed(&p, bad, n, c.pk[cut].pts, 0));
        int idx, left; int64_t pts; uint32_t fl;
        if (!D.acq_out(p.obj, &idx, &pts, &fl, &left)) CHECK(D.rel_out(p.obj, idx) == 0);
    }
    Dec *d = host_of(&p);
    unsigned long before = d && d->sw5 ? d->sw5->resyncs : 0;
    CHECK(d && d->sw5 && d->sw5->vb);
    if (d && d->sw5 && d->sw5->vb) stb_vorbis_flush_pushdata(d->sw5->vb);   /* what stb_vorbis does itself on a packet it cannot decode */
    for (k = cut + 1; k < c.npkt; k++) {
        AOut o; if (audio_step(&p, &c, k, 0, &o) == 1) { outs_after++; int loud = 0; for (int i = 0; i < o.n; i++) loud |= o.v[i] != 0; loud_after += loud; }
        free(o.v);
    }
    unsigned long resyncs = d && d->sw5 ? d->sw5->resyncs : 0;
    if (d) md_unref(d);
    CHECKF(before == 0 && resyncs == 1, "reopenings: %lu after the garbled packets, %lu after the lost place (0 and 1 expected)", before, resyncs);
    int want = c.npkt - cut - 2;   /* the first packet after the reopening only primes it */
    CHECKF(outs_after >= want && loud_after >= want, "after stb_vorbis lost its place: %d outputs (%d with sound) for %d packets: silent",
           outs_after, loud_after, c.npkt - cut - 1);
    player_free(&p); free_clip(&c);
    fprintf(stderr, "  vorbis lost place: %d garbled packets decoded without it; after stb_vorbis_flush_pushdata %lu reopening, then %d outputs with sound for %d packets\n",
            garbage, resyncs, loud_after, c.npkt - cut - 1);
}
static void test_vorbis(void) { group = "vorbis"; test_vorbis_clip("vorbis_st"); test_vorbis_clip("vorbis_51"); test_vorbis_lost(); }

/* ---------- stub ---------- */
/* A backend that cannot open (as libvpx without memory): md_open must replace it by the stub; using it fails the test */
static int tf_open(Dec *d) { (void)d; return -1; }
static int tf_send(Dec *d, const uint8_t *p, int n, int64_t pts, int eos) { (void)d; (void)p; (void)n; (void)pts; (void)eos; runtime_fail("a backend that failed to open was used"); }
static int tf_take(Dec *d, Slot *s, int64_t *pts, int wait_us) { (void)d; (void)s; (void)pts; (void)wait_us; runtime_fail("a backend that failed to open was used"); }
static void tf_none(Dec *d) { (void)d; runtime_fail("a backend that failed to open was used"); }
static const Backend BE_TFAIL = {"test: fails to open", tf_open, tf_send, tf_take, tf_none, tf_none, 0};
/* n packets of a VP9 clip and an end-of-stream packet; the pictures counted: black ones, ones equal to ref (NV12) */
static void video_run(Player *q, const Clip *v, int n, uint8_t **ref, int *pics, int *black, int *same, int *intime) {
    int sent = 0, eos = 0; uint64_t progress = tnow();
    size_t need = (size_t)v->w * v->h * 3 / 2; uint8_t *buf = malloc(need); FBuf ob; memset(&ob, 0, sizeof ob);
    *pics = *black = *same = *intime = 0;
    while (!eos) {
        while (sent <= n) {
            int ok = sent < n ? feed(q, v->pk[sent].data, v->pk[sent].n, v->pk[sent].pts, 0) : feed(q, NULL, 0, -1, MD_FLAG_EOS);
            if (!ok) break;
            sent++; progress = tnow();
        }
        int idx; int64_t pts; uint32_t fl; int left;
        if (D.acq_out(q->obj, &idx, &pts, &fl, &left)) { if (tnow() - progress > 3000000000ull) { CHECKF(0, "stuck at %d pictures", *pics); break; } usleep(200); continue; }
        progress = tnow();
        fb_set_data(&ob, buf, need); CHECK(D.get_out(q->obj, idx, &ob) == 0);
        if (fl & MD_FLAG_EOS) eos = 1;
        else {
            *intime += *pics < n && pts == v->pk[*pics].pts;
            *black += buf[0] == 16 && buf[v->w * v->h] == 128 && !memcmp(buf, buf + 1, (size_t)v->w - 1);
            *same += ref && *pics < n && !memcmp(buf, ref[*pics], need);
            (*pics)++;
        }
        CHECK(D.rel_out(q->obj, idx) == 0);
    }
    free(buf);
}
static void test_stub(void) {
    group = "stub";
    Clip c = load_clip("vorbis_st");
    /* a Vorbis decoder without its headers: not the stub (1,024 samples a packet would run the sound clock wrong); each
       packet an empty output with its time; a Configure that brings the headers is used from the next packet on */
    Player p; vorbis_player(&p, &c, 0);
    int outs = 0, empty = 0, times = 0, n = 20;
    for (int k = 0; k < n; k++) {
        AOut o; int r = audio_step(&p, &c, k, 0, &o);
        if (r == 1) { outs++; times += o.pts == c.pk[k].pts; empty += o.n == 0; }
        free(o.v);
    }
    { Dec *d = host_of(&p); CHECKF(d && d->be == &BE_VORBIS, "Vorbis without headers: backend %s", d ? d->be->name : "-"); if (d) md_unref(d); }
    CHECKF(outs == n && empty == n && times == n, "Vorbis without headers: %d outputs (%d empty, %d with their packet's time) for %d packets", outs, empty, times, n);
    static FMD mh; static FBuf h0, h1; memset(&mh, 0, sizeof mh);
    md_put_str(&mh, "mime", "audio/vorbis"); md_set_i32(&mh, "channel-count", c.ch); md_set_i32(&mh, "sample-rate", c.rate);
    md_put_buf(&mh, "csd-0", &h0, c.hdr[0], c.hdrn[0]); md_put_buf(&mh, "csd-1", &h1, c.hdr[2], c.hdrn[2]);
    CHECK(D.configure(p.obj, &mh) == 0);
    int after = 0, len_ok = 0, loud = 0, first = -1;
    for (int k = n; k < n + 40 && k < c.npkt; k++) {
        AOut o; int r = audio_step(&p, &c, k, 0, &o);
        if (r == 1 && o.n) { if (first < 0) first = k; after++; len_ok += (uint32_t)o.n == c.refn[k]; int z = 1; for (int i = 0; i < o.n; i++) z &= !o.v[i]; loud += !z; }
        free(o.v);
    }
    CHECKF(first == n + 1 && after == 39 && len_ok == after && loud == after,
           "Vorbis, headers by a later Configure: decoded from packet %d (%d expected), %d outputs (%d of libvorbis' length, %d with sound) for 39 packets after the priming one",
           first, n + 1, after, len_ok, loud);
    player_free(&p);
    /* SW5_MOVIE_BACKEND=stub (read at the first decoder: set directly here) for Vorbis: silence of exactly the decoded length */
    int saved = g_sw5_stub; g_sw5_stub = 1;
    Player s; vorbis_player(&s, &c, 1);
    int sl_len = 0, sl_zero = 0, sl_outs = 0, sl_eos = 0, sl_time = 0;
    for (int k = 0; k < c.npkt; k++) {
        AOut o; int r = audio_step(&s, &c, k, k == c.npkt - 1 ? MD_FLAG_EOS : 0, &o);
        int got = r == 1 ? o.n : 0;
        sl_len += (uint32_t)got == c.refn[k];
        if (r == 1) { sl_outs++; sl_time += o.pts == c.pk[k].pts; int z = 1; for (int i = 0; i < o.n; i++) z &= !o.v[i]; sl_zero += z; if (k == c.npkt - 1) sl_eos = (o.flags & MD_FLAG_EOS) != 0; }
        free(o.v);
    }
    { Dec *d = host_of(&s); CHECK(d && d->sw5 && d->sw5->silent == 1); if (d) md_unref(d); }
    g_sw5_stub = saved;
    CHECKF(sl_len == c.npkt && sl_zero == sl_outs && sl_time == sl_outs && sl_eos,
           "Vorbis with SW5_MOVIE_BACKEND=stub: %d of %d packets' outputs of libvorbis' length, %d of %d silent, %d in time, end of stream %d", sl_len, c.npkt, sl_zero, sl_outs, sl_time, sl_eos);
    player_free(&s); free_clip(&c);
    /* SW5_MOVIE_BACKEND=stub and an H.264 decoder: black pictures by time */
    for (int pass = 0; pass < 2; pass++) {
        int keep = g_sw5_stub; if (!pass) g_sw5_stub = 1;
        Clip v = load_clip("vp9_b");
        Player q; player_make(&q, pass ? MD_TYPE_AVC : MD_TYPE_VP9, MD_FMT_NV12, MD_MODE_CPU);
        g_sw5_stub = keep;
        { Dec *d = host_of(&q); CHECK(d && d->be == &BE_STUB); if (d) md_unref(d); }
        FMD md; memset(&md, 0, sizeof md); md_set_i32(&md, "width", v.w); md_set_i32(&md, "height", v.h); player_start(&q, &md);
        int pics, black, same, intime; video_run(&q, &v, v.npkt, NULL, &pics, &black, &same, &intime);
        CHECKF(pics == v.npkt && black == pics && intime == pics, "%s stub: %d black pictures (%d in time) for %d packets", pass ? "H.264" : "VP9", black, intime, v.npkt);
        player_free(&q); free_clip(&v);
    }
    /* a VP9 backend that fails to open: the stub decodes (black pictures by time); a Reset tries libvpx again */
    Clip v = load_clip("vp9_b");
    uint8_t **ref = reference_pictures(&v, 0, v.w, v.h);
    Player q; player_make(&q, MD_TYPE_VP9, MD_FMT_NV12, MD_MODE_CPU);
    { Dec *d = host_of(&q); if (d) { d->be = &BE_TFAIL; md_unref(d); } }
    FMD md; memset(&md, 0, sizeof md); md_set_i32(&md, "width", v.w); md_set_i32(&md, "height", v.h); player_start(&q, &md);
    int pics, black, same, intime; video_run(&q, &v, 8, ref, &pics, &black, &same, &intime);
    { Dec *d = host_of(&q); CHECK(d && d->be == &BE_STUB); if (d) md_unref(d); }
    CHECKF(pics == 8 && black == 8 && intime == 8, "VP9 backend failing to open: %d pictures (%d black, %d in time) for 8 packets", pics, black, intime);
    CHECK(D.reset(q.obj) == 0); CHECK(D.configure(q.obj, &md) == 0); CHECK(D.start(q.obj) == 0);
    video_run(&q, &v, 8, ref, &pics, &black, &same, &intime);
    { Dec *d = host_of(&q); CHECKF(d && d->be == &BE_VPX, "after a Reset: backend %s, libvpx expected", d ? d->be->name : "-"); if (d) md_unref(d); }
    CHECKF(pics == 8 && same == 8, "after a Reset: %d pictures, %d of them libvpx's (8 expected)", pics, same);
    player_free(&q);
    for (int i = 0; i < v.npkt; i++) free(ref[i]);
    free(ref); free_clip(&v);
    fprintf(stderr, "  stub: Vorbis without headers %d empty outputs by time, then decoded from the packet after the Configure; Vorbis under the stub switch silent with libvorbis' lengths (%d packets); VP9 failing to open: the stub, after a Reset libvpx\n",
            n, sl_len);
}

/* ---------- events ---------- */
static _Atomic int g_present_on; static pthread_t g_present; static unsigned g_present_us = 16667;
static void *present_thread(void *a) { (void)a; while (g_present_on) { ksa_movie_tick(); usleep(g_present_us); } return NULL; }
/* wait until one of p's events in mask counts past seen[] or timeout; returns the mask of every event that did */
static unsigned wait_events(Player *p, unsigned seen[4], unsigned mask, int timeout_ms) {
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += timeout_ms / 1000; ts.tv_nsec += (long)(timeout_ms % 1000) * 1000000; if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
    unsigned got = 0;
    pthread_mutex_lock(&g_evm);
    for (;;) {
        for (int i = 0; i < 4; i++) if (p->ev[i].count != seen[i]) { got |= 1u << i; seen[i] = p->ev[i].count; }
        if ((got & mask) || pthread_cond_timedwait(&g_evc, &g_evm, &ts)) break;
    }
    for (int i = 0; i < 4; i++) if (p->ev[i].count != seen[i]) { got |= 1u << i; seen[i] = p->ev[i].count; }
    pthread_mutex_unlock(&g_evm);
    return got;
}
static void events_on(int on) { atomic_store(&g_sw5_ev.on, on); }
/* E1: presents at hz, the deferred thread on or off; the client acts only on its events. Start's input event and the
   longest wait for an event while work was owed, in ms */
static void events_e1(const Clip *c, int hz, int deferred, double *start_ms, double *worst_ms) {
    events_on(deferred);
    g_present_us = 1000000u / (unsigned)hz; g_present_on = 1; pthread_create(&g_present, NULL, present_thread, NULL);
    Player p; player_make(&p, MD_TYPE_VP9, MD_FMT_NV12, MD_MODE_CPU);
    FMD md; memset(&md, 0, sizeof md); md_set_i32(&md, "width", c->w); md_set_i32(&md, "height", c->h);
    CHECK(D.configure(p.obj, &md) == 0); CHECK(D.regev(p.obj, p.evtab) == 0);
    unsigned seen[4] = {0, 0, 0, 0};
    uint64_t t0 = tnow(); CHECK(D.start(p.obj) == 0);
    unsigned got = wait_events(&p, seen, 1, 1000);
    uint64_t first_in = tnow() - t0;
    CHECKF(got & 1, "E1 %d Hz, deferred %d: no input event within 1 s of Start", hz, deferred);
    int sent = 0, pics = 0, eos = 0; uint64_t worst = 0, owed_since = 0;
    static uint8_t buf[320 * 240 * 3 / 2]; FBuf ob; memset(&ob, 0, sizeof ob);
    while (!eos) {
        if (got & 1) for (;;) {   /* input available: as many packets as there are inputs */
            int ok = sent < c->npkt ? feed(&p, c->pk[sent].data, c->pk[sent].n, c->pk[sent].pts, 0) : sent == c->npkt ? feed(&p, NULL, 0, -1, MD_FLAG_EOS) : 0;
            if (!ok) break;
            if (!owed_since) owed_since = tnow();
            sent++;
        }
        if (got & 2) for (;;) {   /* output ready: every output there is */
            int idx; int64_t pts; uint32_t fl; int left;
            if (D.acq_out(p.obj, &idx, &pts, &fl, &left)) break;
            fb_set_data(&ob, buf, sizeof buf); CHECK(D.get_out(p.obj, idx, &ob) == 0);
            if (fl & MD_FLAG_EOS) eos = 1; else pics++;
            CHECK(D.rel_out(p.obj, idx) == 0);
        }
        if (eos) break;
        uint64_t w0 = tnow();
        got = wait_events(&p, seen, 3, 1000);
        uint64_t waited = tnow() - w0;
        if (owed_since && waited > worst) worst = waited;
        if (!got) { CHECKF(0, "E1 %d Hz, deferred %d: no event for 1 s (%d pictures, %d packets sent)", hz, deferred, pics, sent); break; }
    }
    g_present_on = 0; pthread_join(g_present, NULL);
    CHECKF(pics == c->npkt, "E1 %d Hz, deferred %d: %d pictures of %d", hz, deferred, pics, c->npkt);
    player_free(&p);
    *start_ms = first_in / 1e6; *worst_ms = worst / 1e6;
    fprintf(stderr, "  events E1 (presents at %d Hz, deferred thread %s, the client only waits): Start's input event after %.1f ms, longest wait for an event %.1f ms, %d pictures\n",
            hz, deferred ? "on" : "off", *start_ms, *worst_ms, pics);
    events_on(1);
}
/* One packet sent while the pump is held (the test holds the decoder's dmu across the send call), so the call's end cannot
   deliver what the pump makes of it: only the deferred thread or a present can */
static void send_held(Player *q, const void *data, uint32_t n, int64_t pts, uint32_t flags) {
    Dec *d = host_of(q); if (!d) { CHECK(0); return; }
    pthread_mutex_lock(&d->dmu);
    CHECK(feed(q, data, n, pts, flags));
    pthread_mutex_unlock(&d->dmu);
    md_unref(d);
}
/* E2: no presents, no calls while the client waits on an event; returns the bits that came, each within timeout_ms.
   Steps: Start's input event; a picture's output event; the input freed by a packet that gives no output (a VP9 decode
   error); the end-of-stream output's event */
static unsigned events_e2(const Clip *c, int timeout_ms, double *start_ms) {
    Player q; player_make(&q, MD_TYPE_VP9, MD_FMT_NV12, MD_MODE_CPU);
    FMD md; memset(&md, 0, sizeof md); md_set_i32(&md, "width", c->w); md_set_i32(&md, "height", c->h);
    CHECK(D.configure(q.obj, &md) == 0); CHECK(D.regev(q.obj, q.evtab) == 0);
    unsigned s[4] = {0, 0, 0, 0}, came = 0;
    uint64_t t0 = tnow(); CHECK(D.start(q.obj) == 0);
    if (wait_events(&q, s, 1, timeout_ms) & 1) { came |= 1; *start_ms = (tnow() - t0) / 1e6; }
    int idx, left;
    CHECK(D.acq_in(q.obj, &idx, &left) == 0);   /* a call: delivers what is due */
    wait_events(&q, s, 0, 0);
    if (idx >= 0) { CHECK(D.get_in(q.obj, idx, &q.in) == 0); memcpy(fb_data(&q.in), c->pk[0].data, c->pk[0].n); }
    { Dec *d = host_of(&q); if (d) { pthread_mutex_lock(&d->dmu); CHECK(D.send(q.obj, idx, 0, (int)c->pk[0].n, c->pk[0].pts, 0) == 0); pthread_mutex_unlock(&d->dmu); md_unref(d); } }
    if (wait_events(&q, s, 2, timeout_ms) & 2) came |= 2;
    if (!(came & 2)) { ksa_movie_tick(); CHECKF(wait_events(&q, s, 2, 10) & 2, "E2: a present did not deliver the pending output event"); }
    static const uint8_t junk[16] = {0};   /* not a VP9 frame: libvpx refuses it, no output, the input comes back */
    send_held(&q, junk, sizeof junk, c->pk[1].pts, 0);
    if (wait_events(&q, s, 1, timeout_ms) & 1) came |= 4;
    if (!(came & 4)) { ksa_movie_tick(); CHECKF(wait_events(&q, s, 1, 10) & 1, "E2: a present did not deliver the pending input event"); }
    send_held(&q, NULL, 0, -1, MD_FLAG_EOS);   /* no input after it: only the end-of-stream output's event */
    if (wait_events(&q, s, 2, timeout_ms) & 2) came |= 8;
    if (!(came & 8)) { ksa_movie_tick(); CHECKF(wait_events(&q, s, 2, 10) & 2, "E2: a present did not deliver the end-of-stream output event"); }
    player_free(&q);
    return came;
}
static void test_events(void) {
    group = "events";
    Clip c = load_clip("vp9_a");
    /* E2 with the deferred thread (the default) */
    events_on(1);
    unsigned long st0 = atomic_load(&g_sw5_stalls);
    double start_on = -1, start_off = -1;
    unsigned on = events_e2(&c, 300, &start_on);
    unsigned long st1 = atomic_load(&g_sw5_stalls);
    CHECKF(g_threads_made == 1 && g_wrapped == (void *)sw5_ev_body && !((uintptr_t)g_thr_last.stack & 0xfff) && g_thr_last.size == 64u << 10 && g_thr_last.prio == 16,
           "the deferred thread: %d made, body %s, stack %p of %zu bytes, priority %d", (int)g_threads_made, g_wrapped == (void *)sw5_ev_body ? "wrapped" : "not wrapped",
           g_thr_last.stack, g_thr_last.size, g_thr_last.prio);
    CHECKF(on == 15, "E2 with the deferred thread, no presents, no calls: Start's input %s, a picture's output %s, a freed input %s, the end-of-stream output %s",
           on & 1 ? "came" : "did NOT come", on & 2 ? "came" : "did NOT come", on & 4 ? "came" : "did NOT come", on & 8 ? "came" : "did NOT come");
    CHECKF(start_on >= 0 && start_on <= 100.0, "E2 with the deferred thread: Start's input event after %.1f ms (2 ms due)", start_on);
    CHECKF(st1 == st0, "E2 with the deferred thread: the watchdog logged %lu stalls", st1 - st0);
    /* E2 without it (SW5_MOVIE_EVENTS=present): nothing comes; the watchdog logs it */
    events_on(0);
    unsigned off = events_e2(&c, 300, &start_off);
    unsigned long st2 = atomic_load(&g_sw5_stalls);
    events_on(1);
    CHECKF(off == 0, "E2 without the deferred thread: events came with no present and no call (%#x)", off);
    CHECKF(st2 > st1, "E2 without the deferred thread: the watchdog logged no stall (period %u ms)", g_sw5_watch_ms);
    fprintf(stderr, "  events E2 (no presents, no calls): with the deferred thread Start's input after %.1f ms, the output, freed-input and end-of-stream events all came; "
            "without it none in 300 ms (a present delivered each), the watchdog logged %lu stalls\n", start_on, st2 - st1);
    /* Stop: no signal after it returns, with the thread on (right after Start, and with the pump's results pending) */
    for (int pass = 0; pass < 2; pass++) {
        Player r; player_make(&r, MD_TYPE_VP9, MD_FMT_NV12, MD_MODE_CPU);
        FMD md; memset(&md, 0, sizeof md); md_set_i32(&md, "width", c.w); md_set_i32(&md, "height", c.h);
        CHECK(D.configure(r.obj, &md) == 0); CHECK(D.regev(r.obj, r.evtab) == 0); CHECK(D.start(r.obj) == 0);
        if (pass) {
            int idx, left; CHECK(D.acq_in(r.obj, &idx, &left) == 0);
            Dec *d = host_of(&r);
            if (d && idx >= 0) {
                CHECK(D.get_in(r.obj, idx, &r.in) == 0); memcpy(fb_data(&r.in), c.pk[0].data, c.pk[0].n);
                pthread_mutex_lock(&d->dmu); CHECK(D.send(r.obj, idx, 0, (int)c.pk[0].n, c.pk[0].pts, 0) == 0); pthread_mutex_unlock(&d->dmu);
            }
            if (d) md_unref(d);
        }
        CHECK(D.stop(r.obj) == 0);
        unsigned at[4]; for (int i = 0; i < 4; i++) at[i] = r.ev[i].count;
        usleep(30000);
        int later = 0; for (int i = 0; i < 4; i++) later += r.ev[i].count != at[i];
        CHECKF(!later, "Stop %s: %d events signalled after Stop returned", pass ? "with a picture being decoded" : "right after Start", later);
        player_free(&r);
    }
    /* E1: measured, presents at 60 and 30 Hz, the thread on and off */
    double s60on, w60on, s60off, w60off, s30on, w30on, s30off, w30off;
    events_e1(&c, 60, 1, &s60on, &w60on); events_e1(&c, 60, 0, &s60off, &w60off);
    events_e1(&c, 30, 1, &s30on, &w30on); events_e1(&c, 30, 0, &s30off, &w30off);
    CHECKF(s60on <= 100 && s30on <= 100, "E1 with the deferred thread: Start's input event after %.1f / %.1f ms (60 / 30 Hz)", s60on, s30on);
    CHECKF(s60off <= 17 + 100 && s30off <= 34 + 100, "E1 without it: Start's input event after %.1f / %.1f ms (a present expected)", s60off, s30off);
    free_clip(&c);
    /* E3: an audio output is signalled by the call that decoded it */
    Clip a = load_clip("vorbis_st");
    Player r; vorbis_player(&r, &a, 1);
    int with = 0, outs = 0;
    for (int k = 0; k < 8; k++) {
        int ix = -1, lf; CHECK(D.acq_in(r.obj, &ix, &lf) == 0); if (ix < 0) break;
        CHECK(D.get_in(r.obj, ix, &r.in) == 0); memcpy(fb_data(&r.in), a.pk[k].data, a.pk[k].n);
        unsigned before = r.ev[1].count;
        CHECK(D.send(r.obj, ix, 0, (int)a.pk[k].n, a.pk[k].pts, 0) == 0);
        int idx2, lf2; int64_t pts; uint32_t fl;
        if (!D.acq_out(r.obj, &idx2, &pts, &fl, &lf2)) { outs++; with += r.ev[1].count != before; CHECK(D.rel_out(r.obj, idx2) == 0); }
    }
    CHECKF(outs == 7 && with == outs, "E3: %d of %d audio outputs signalled by their send call", with, outs);
    player_free(&r); free_clip(&a);
}

/* ---------- chain ---------- */
static void test_chain(void) {
    group = "chain";
    int n = 0;
    for (int i = 0; i < MOVIE_ENTRIES; i++) { CHECKF(ksa_movie_override(NAMES[i]) != NULL, "upstream movie_host.c's %s is not answered here", NAMES[i]); n++; }
    CHECK(ksa_movie_override("_ZN5movie7DecoderC2ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeEi") != NULL);
    CHECK(ksa_movie_override("_ZN5movie7DecoderD1Ev") != NULL);
    CHECK(ksa_movie_override("_ZN5movie9Extractor13SetDataSourceEPKc") == NULL);   /* the Extractor runs natively (5.11) */
    fprintf(stderr, "  chain: all %d of upstream movie_host.c's names (and its two aliases) answered by ksa_movie_override\n", n);
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: sw5_movie_test <clips folder> [group ...]\n"); return 2; }
    g_clips = argv[1];
    signal(SIGSEGV, crash); signal(SIGBUS, crash); signal(SIGABRT, crash); signal(SIGFPE, crash);
    g_bad_page = mmap(NULL, 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    g_sw5_watch_ms = 50;   /* the watchdog's period here (250 ms in the game), read by its thread at every look */
    load_names();
    static const struct { const char *name; void (*fn)(void); } groups[] = {
        {"chain", test_chain}, {"vp9", test_vp9}, {"tex", test_tex}, {"vorbis", test_vorbis}, {"stub", test_stub}, {"events", test_events}};
    for (size_t g = 0; g < sizeof groups / sizeof *groups; g++) {
        int want = argc == 2;
        for (int i = 2; i < argc; i++) want |= !strcmp(argv[i], groups[g].name);
        if (want) groups[g].fn();
    }
    fprintf(stderr, "%s: %d checks, %d failed\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures != 0;
}
