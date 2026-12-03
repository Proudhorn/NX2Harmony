/* Host test: Mario Kart World 1.8.0's services (overlay/runtime/mkw_hle.c) and the native handle table they share with
   ns2_codec.c (TOTK_GAME_MKW). mkw_hle.c is included here; ns2_codec.c is linked as its own object (its libvpx and dav1d
   calls are stubbed below and never reached). The other runtime pieces mkw_hle.c calls are fakes that record their
   arguments.

   Build and run on Linux from a folder holding this file and mkw_names.h (mkw_hle_gen_names.py), with
     RT  = the staged runtime folder (<totk-android>/games/totk/runtime with native-harmonyos/overlay/runtime copied over it,
           as build_ohos.py stages them)   UP = <totk-android>/games/totk   VPX = <libvpx include folder>
     gcc -std=gnu11 -O1 -g -fno-omit-frame-pointer -Wall -Wno-unused-function -Wno-format -D_GNU_SOURCE -DTOTK_GAME_MKW=1 -DGAME_NS2=1 -pthread \
         -I. -I$RT -I$UP/third_party/d2r_gfx/gfx/nvn/include -I$VPX \
         mkw_hle_test.c $RT/ns2_codec.c -o mkw_hle_test && ./mkw_hle_test
   Exit status 0: every check passed. */
#include "mkw_hle.c"
#include "mkw_names.h"
#include <stdarg.h>
#include <stdlib.h>
#include <unistd.h>
#include "vpx/vpx_decoder.h"
#include "vpx/vp8dx.h"
#include "ns2_av1.h"

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* ---------- runtime fakes ---------- */
_Noreturn void runtime_fail(const char *m) { fprintf(stderr, "runtime_fail: %s\n", m); exit(2); }
/* Two "guest" call sites (test_logging): through a stand-in for runtime_hle_switch, and directly (a nested call) */
typedef void (*show_fn)(const void *);
static __attribute__((noinline)) void fake_switch(show_fn f) { f(NULL); __asm__ volatile("" ::: "memory"); }
static __attribute__((noinline)) int guest_via_switch(show_fn f) { fake_switch(f); return checks; }
static __attribute__((noinline)) int guest_direct(show_fn f) { f(NULL); return checks; }
int runtime_module_offset(uint64_t pc, const char **name, uint64_t *off) {
    static const char *const names[2] = {"main", "subsdk0"};
    uintptr_t g[2] = {(uintptr_t)guest_via_switch, (uintptr_t)guest_direct};
    for (int i = 0; i < 2; i++) {   /* each up to the other when that one follows it closely */
        uintptr_t end = g[i] + 0x80; if (g[1 - i] > g[i] && g[1 - i] < end) end = g[1 - i];
        if (pc >= g[i] && pc < end) { *name = names[i]; *off = pc - g[i]; return 1; }
    }
    return 0;
}
int host_safe_read(uint64_t a, void *out, size_t n) { memcpy(out, (const void *)(uintptr_t)a, n); return 1; }
void runtime_describe_address(uint64_t a, char *out, size_t n) {
    const char *nm; uint64_t off;
    if (runtime_module_offset(a, &nm, &off)) snprintf(out, n, "%s+%#llx", nm, (unsigned long long)off); else snprintf(out, n, "%#llx", (unsigned long long)a);
}
/* stderr captured into a buffer */
static char g_cap[16384]; static int g_cap_saved = -1; static FILE *g_cap_file;
static void cap_begin(void) { fflush(stderr); g_cap_saved = dup(2); g_cap_file = tmpfile(); dup2(fileno(g_cap_file), 2); }
static const char *cap_end(void) {
    fflush(stderr); dup2(g_cap_saved, 2); close(g_cap_saved); rewind(g_cap_file);
    size_t n = fread(g_cap, 1, sizeof g_cap - 1, g_cap_file); g_cap[n] = 0; fclose(g_cap_file); fputs(g_cap, stderr); return g_cap;
}
static int count_of(const char *hay, const char *needle) { int c = 0; for (const char *p = hay; (p = strstr(p, needle)); p += strlen(needle)) c++; return c; }
void hle_bind_system_event(void *ev, int autoclear) { (void)autoclear; ((uint8_t *)ev)[0] = 0xbd; }
void hle_signal_system_event(void *ev) { (void)ev; }
void *runtime_symbol(const char *name) { (void)name; return NULL; }   /* ns2_codec.c's; never reached here */
static uint64_t g_uid[2] = {0x1111, 0x2222};
void runtime_account_uid(uint64_t out[2]) { out[0] = g_uid[0]; out[1] = g_uid[1]; }
static const void *g_open_user_uid;
uint32_t runtime_account_open_user(void *out, const void *uid) { g_open_user_uid = uid; memset(out, 0x5a, 24); return 0; }
static const char *g_mounted_path, *g_deleted_path;
unsigned runtime_fs_path_mounted(const char *path) { g_mounted_path = path; return !strncmp(path, "save:", 5); }
unsigned runtime_fs_delete_directory(const char *path) { g_deleted_path = path; return 0x1002; }
static const char *g_rename_from, *g_rename_to;
static Result fake_rename(const char *a, const char *b) { g_rename_from = a; g_rename_to = b; return 0; }
void *runtime_fs_override(const char *name) { return !strcmp(name, "_ZN2nn2fs10RenameFileEPKcS2_") ? (void *)fake_rename : NULL; }
static int g_recv_calls;
static int fake_down(void) { g_recv_calls++; return -1; }   /* offline_host.c's socket_down: an int (void) */
static int g_gai_calls;
static int fake_gai(const char *a, const char *b, const void *c, void **res) { (void)a; (void)b; (void)c; g_gai_calls++; if (res) *res = NULL; return 4; }
void *runtime_offline_override(const char *name) {
    if (!strcmp(name, "_ZN2nn6socket4RecvEiPvmi")) return (void *)fake_down;
    if (!strcmp(name, "nnsocketGetAddrInfo")) return (void *)fake_gai;
    return NULL;
}
static struct { void *g, *ev, *buf; uint64_t size; const char *dev; const int32_t *fmt; int frames, threshold; uint32_t flags; int calls; } g_os;
static Result fake_open_stream(void *g, void *ev, void *buf, uint64_t size, const char *dev, const int32_t *fmt, int frames, int threshold, uint32_t flags) {
    g_os.g = g; g_os.ev = ev; g_os.buf = buf; g_os.size = size; g_os.dev = dev; g_os.fmt = fmt; g_os.frames = frames; g_os.threshold = threshold; g_os.flags = flags; g_os.calls++;
    return 0;
}
void *runtime_ns2_audio_override(const char *name) {
    return !strcmp(name, "_ZN2nn5audio16OpenOutputStreamEPNS0_16OutputStreamTypeEPNS_2os11SystemEventEPvmRKNS0_15AudioDeviceNameERKNS0_12StreamFormatEiiNS_4util10BitFlagSetILi32ENS0_16OutputStreamFlagEEE")
        ? (void *)fake_open_stream : NULL;
}
/* ipc.c / threads.c */
static IpcHandler g_session_handler; static const char *g_session_name; static uint32_t g_events, g_readables;
uint32_t runtime_ipc_new_session(const char *name, IpcHandler handler, void *state, void (*close)(void *)) { (void)state; (void)close; g_session_name = name; g_session_handler = handler; return 0xd00d; }
uint32_t runtime_event_new(void) { return 0xe000 + ++g_events; }
uint32_t runtime_event_readable(uint32_t w) { g_readables++; return w | 0x100; }
/* NVN: the host implementations the native image calls use, recorded */
static struct { void *pool_mem; size_t pool_size; int pool_flags, pool_inits, pool_finis; NVNdevice *pool_dev;
                int tex_target, tex_format, tex_w, tex_h, tex_levels, tex_flags, tex_inits; ptrdiff_t tex_stride, tex_off; NVNmemoryPool *tex_pool; NVNdevice *tex_dev; } g_nv;
static void f_pb_defaults(NVNmemoryPoolBuilder *b) { memset(b, 0, sizeof *b); }
static void f_pb_device(NVNmemoryPoolBuilder *b, NVNdevice *d) { (void)b; g_nv.pool_dev = d; }
static void f_pb_storage(NVNmemoryPoolBuilder *b, void *m, size_t n) { (void)b; g_nv.pool_mem = m; g_nv.pool_size = n; }
static void f_pb_flags(NVNmemoryPoolBuilder *b, int f) { (void)b; g_nv.pool_flags = f; }
static NVNboolean f_pool_init(NVNmemoryPool *p, const NVNmemoryPoolBuilder *b) { (void)p; (void)b; g_nv.pool_inits++; return 1; }
static void f_pool_fini(NVNmemoryPool *p) { (void)p; g_nv.pool_finis++; }
static void f_tb_defaults(NVNtextureBuilder *b) { memset(b, 0, sizeof *b); }
static void f_tb_device(NVNtextureBuilder *b, NVNdevice *d) { (void)b; g_nv.tex_dev = d; }
static void f_tb_target(NVNtextureBuilder *b, int t) { (void)b; g_nv.tex_target = t; }
static void f_tb_format(NVNtextureBuilder *b, int f) { (void)b; g_nv.tex_format = f; }
static void f_tb_size2d(NVNtextureBuilder *b, int w, int h) { (void)b; g_nv.tex_w = w; g_nv.tex_h = h; }
static void f_tb_levels(NVNtextureBuilder *b, int l) { (void)b; g_nv.tex_levels = l; }
static void f_tb_flags(NVNtextureBuilder *b, int f) { (void)b; g_nv.tex_flags = f; }
static void f_tb_stride(NVNtextureBuilder *b, ptrdiff_t s) { (void)b; g_nv.tex_stride = s; }
static void f_tb_storage(NVNtextureBuilder *b, NVNmemoryPool *p, ptrdiff_t o) { (void)b; g_nv.tex_pool = p; g_nv.tex_off = o; }
static NVNboolean f_tex_init(NVNtexture *t, const NVNtextureBuilder *b) { (void)t; (void)b; g_nv.tex_inits++; return 1; }
void *nvn_slot_fn(const char *name) {
    static const struct { const char *n; void *f; } t[] = {
        {"nvnMemoryPoolBuilderSetDefaults", f_pb_defaults}, {"nvnMemoryPoolBuilderSetDevice", f_pb_device}, {"nvnMemoryPoolBuilderSetStorage", f_pb_storage},
        {"nvnMemoryPoolBuilderSetFlags", f_pb_flags}, {"nvnMemoryPoolInitialize", f_pool_init}, {"nvnMemoryPoolFinalize", f_pool_fini},
        {"nvnTextureBuilderSetDefaults", f_tb_defaults}, {"nvnTextureBuilderSetDevice", f_tb_device}, {"nvnTextureBuilderSetTarget", f_tb_target},
        {"nvnTextureBuilderSetFormat", f_tb_format}, {"nvnTextureBuilderSetSize2D", f_tb_size2d}, {"nvnTextureBuilderSetLevels", f_tb_levels},
        {"nvnTextureBuilderSetFlags", f_tb_flags}, {"nvnTextureBuilderSetStride", f_tb_stride}, {"nvnTextureBuilderSetStorage", f_tb_storage},
        {"nvnTextureInitialize", f_tex_init}};
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) if (!strcmp(t[i].n, name)) return t[i].f;
    fprintf(stderr, "nvn_slot_fn: unknown %s\n", name); exit(2);
}
int nvn_fmt_bpb(int f, int *bw, int *bh) { *bw = *bh = 1; return f == 0x25 || f == 0x38 ? 4 : f == 0x2e ? 16 : f == 0x42 ? 8 : 0; }   /* RGBA8, RGBA8_SRGB, 16 / 8 for two others */
/* libvpx / dav1d: ns2_codec.c links them; the table tests never decode */
vpx_codec_err_t vpx_codec_dec_init_ver(vpx_codec_ctx_t *c, vpx_codec_iface_t *i, const vpx_codec_dec_cfg_t *cfg, vpx_codec_flags_t f, int v) { (void)c; (void)i; (void)cfg; (void)f; (void)v; abort(); }
vpx_codec_err_t vpx_codec_decode(vpx_codec_ctx_t *c, const uint8_t *d, unsigned int n, void *u, long dl) { (void)c; (void)d; (void)n; (void)u; (void)dl; abort(); }
vpx_image_t *vpx_codec_get_frame(vpx_codec_ctx_t *c, vpx_codec_iter_t *i) { (void)c; (void)i; abort(); }
vpx_codec_err_t vpx_codec_destroy(vpx_codec_ctx_t *c) { (void)c; abort(); }
const char *vpx_codec_error(const vpx_codec_ctx_t *c) { (void)c; abort(); }
vpx_codec_iface_t *vpx_codec_vp9_dx(void) { abort(); }
vpx_image_t *vpx_img_alloc(vpx_image_t *img, vpx_img_fmt_t f, unsigned int w, unsigned int h, unsigned int a) { (void)img; (void)f; (void)w; (void)h; (void)a; abort(); }
void vpx_img_free(vpx_image_t *img) { (void)img; abort(); }
mav1 *mav1_new(void) { abort(); }
void mav1_free(mav1 *a) { (void)a; abort(); }
void mav1_reset(mav1 *a) { (void)a; abort(); }
int mav1_decode(mav1 *a, const uint8_t *d, size_t n, mav1_picture *o) { (void)a; (void)d; (void)n; (void)o; abort(); }
const char *mav1_backend(const mav1 *a) { (void)a; abort(); }

/* ---------- tests ---------- */
static void test_names(void) {
    for (size_t i = 0; i < sizeof MKW_ANSWERED / sizeof *MKW_ANSWERED; i++) {
        int ok = runtime_mkw_override(MKW_ANSWERED[i]) != NULL; CHECK(ok);
        if (!ok) fprintf(stderr, "  not answered: %s\n", MKW_ANSWERED[i]);
    }
    for (size_t i = 0; i < sizeof MKW_NOT_ANSWERED / sizeof *MKW_NOT_ANSWERED; i++) {   /* left to Ocarina of Time's chain, or 0 */
        int ok = runtime_mkw_override(MKW_NOT_ANSWERED[i]) == NULL; CHECK(ok);
        if (!ok) fprintf(stderr, "  taken over: %s\n", MKW_NOT_ANSWERED[i]);
    }
    CHECK(sizeof MKW_ANSWERED / sizeof *MKW_ANSWERED == 115);
}
static IpcResponse ask(unsigned cmd) {
    IpcRequest rq; IpcResponse rs; memset(&rq, 0, sizeof rq); memset(&rs, 0, sizeof rs);
    rq.type = 4; rq.cmd = cmd; g_session_handler(NULL, &rq, &rs); return rs;
}
static void test_camera(void) {
    Result (*ctx)(uint32_t *) = runtime_mkw_override("_ZN2nn6camera3sdk19CreateCameraContextEPNS_5gsdrv18UniqueNativeHandleE");
    uint32_t h = 0; CHECK(ctx(&h) == 0); CHECK(h == 0xd00d); CHECK(g_session_handler != NULL); CHECK(!strcmp(g_session_name, "camera"));
    IpcResponse a = ask(3); CHECK(a.result == 0xdc4); CHECK(a.ncopy == 0);
    IpcResponse b = ask(21); CHECK(b.result == 0); CHECK(b.ncopy == 1); CHECK(b.copy[0] == (0xe001 | 0x100));
    IpcResponse c = ask(21); CHECK(c.copy[0] == (0xe001 | 0x100)); CHECK(g_events == 1);   /* one event, a readable end per ask */
    IpcResponse d = ask(29); CHECK(d.result == 0xdc4);
    IpcResponse e = ask(9); CHECK(e.result == 0xdc4);
    cap_begin();   /* the first answer to every command is logged, past 63 as well (the proxy's 202-204) */
    ask(202); ask(203); ask(202); ask(204); ask(9); ask(300); ask(301);
    const char *out = cap_end();
    CHECK(count_of(out, "command 202 answered") == 1); CHECK(count_of(out, "command 203 answered") == 1); CHECK(count_of(out, "command 204 answered") == 1);
    CHECK(count_of(out, "command 9 answered") == 0); CHECK(count_of(out, "command 300 answered") == 1); CHECK(count_of(out, "command 301 answered") == 1);
    Result (*none)(void) = runtime_mkw_override("_ZN2nn6camera3sdk23DestroyOutputBufferPoolENS_3gsv15UserImageHandleE");
    CHECK(none() == 0xdc4);
    Result (*res)(void) = runtime_mkw_override("_ZN2nn6applet24BeginUsingCameraResourceEv"); CHECK(res() == 0);
}
typedef struct { uint8_t bytes[0xe0]; } chat_type;
static void test_chat_and_native_images(void) {
    void (*init)(void *, int, int, int, void *, uint64_t) = runtime_mkw_override("_ZN2nn4chat33InitializeLocalCameraVideoStorageEPNS0_20LocalCameraVideoTypeEiiiPvm");
    void (*fini)(void *) = runtime_mkw_override("_ZN2nn4chat31FinalizeLocalCameraVideoStorageEPNS0_20LocalCameraVideoTypeE");
    uint32_t (*image)(const void *, int) = runtime_mkw_override("_ZN2nn4chat25GetLocalCameraImageHandleEPKNS0_20LocalCameraVideoTypeEi");
    uint64_t (*bufsize)(int, int, int) = runtime_mkw_override("_ZN2nn4chat35CalculateLocalCameraVideoBufferSizeEiii");
    CHECK(bufsize(384, 216, 3) == 0x1000);
    chat_type t; memset(&t, 0xcc, sizeof t);
    init(&t, 384, 216, 3, NULL, 0x1000);
    uint32_t h0 = image(&t, 0), h1 = image(&t, 1), h2 = image(&t, 2);
    CHECK(h0 && h1 && h2 && h0 != h1 && h1 != h2 && h0 != h2); CHECK(h0 & 0x80000000u); CHECK(image(&t, 3) == 0); CHECK(image(&t, -1) == 0);
    CHECK(t.bytes[0xdf] == 0);   /* the 0xe0-byte type is cleared */
    uint8_t *mem; uint64_t size; uint32_t w, h, stride;
    CHECK(dm_native_image(h0, &mem, &size, &w, &h, &stride) == 1); CHECK(w == 384 && h == 216 && stride == 0); CHECK(size >= 384ull * 16 * 216);
    CHECK(mem[0] == 0 && mem[size - 1] == 0); CHECK(((uintptr_t)mem & 0xffff) == 0 && (size & 0xffff) == 0);   /* 64 KiB start and size */

    /* the game's sequence (main+0xd322d8-0xd32358): builder, image, texture */
    uint8_t builder[0x40] __attribute__((aligned(8))), img[0x200] __attribute__((aligned(16))), tex[0x80] __attribute__((aligned(16)));
    memset(builder, 0xee, sizeof builder); memset(img, 0xee, sizeof img);
    NVNdevice *dev = (NVNdevice *)(uintptr_t)0x1234000;
    ((void (*)(void *, NVNdevice *))runtime_mkw_override("_Z30nvnNativeImageBuilderSetDeviceP21NVNnativeImageBuilderP9NVNdevice"))(builder, dev);
    ((void (*)(void *))runtime_mkw_override("_Z32nvnNativeImageBuilderSetDefaultsP21NVNnativeImageBuilder"))(builder);
    ((void (*)(void *, int))runtime_mkw_override("_Z30nvnNativeImageBuilderSetFormatP21NVNnativeImageBuilder9NVNformat"))(builder, 0x38);
    ((void (*)(void *, int))runtime_mkw_override("_Z40nvnNativeImageBuilderSetMemoryPermissionP21NVNnativeImageBuilder30NVNnativeImageMemoryPermission"))(builder, 1);
    ((void (*)(void *, uint32_t))runtime_mkw_override("_Z41nvnNativeImageBuilderSetNativeImageHandleP21NVNnativeImageBuilderN2nn2gs17NativeImageHandleE"))(builder, h0);
    CHECK(builder[0x14] == 0xee);   /* nothing past the SDK's fields is written */
    NVNboolean (*ni_init)(void *, const void *) = runtime_mkw_override("_Z24nvnNativeImageInitializeP14NVNnativeImagePK21NVNnativeImageBuilder");
    NVNboolean (*ni_tex)(void *, void *) = runtime_mkw_override("_Z35nvnTextureInitializeFromNativeImageP10NVNtextureP14NVNnativeImage");
    void (*ni_fini)(void *) = runtime_mkw_override("_Z22nvnNativeImageFinalizeP14NVNnativeImage");
    CHECK(ni_init(img, builder) == 1);
    CHECK(img[0x1a0] == 0xee);   /* within the 0x1a0 bytes the SDK's own Initialize clears */
    CHECK(ni_tex(tex, img) == 1);
    CHECK(g_nv.pool_inits == 1); CHECK(g_nv.pool_mem == mem); CHECK(g_nv.pool_size == ((1536ull * 216 + 0xfff) & ~0xfffull)); CHECK(g_nv.pool_flags == 0x22); CHECK(g_nv.pool_dev == dev);
    CHECK(g_nv.tex_inits == 1); CHECK(g_nv.tex_format == 0x38); CHECK(g_nv.tex_w == 384 && g_nv.tex_h == 216); CHECK(g_nv.tex_stride == 1536);
    CHECK(g_nv.tex_flags == 0x10); CHECK(g_nv.tex_target == 1); CHECK(g_nv.tex_levels == 1); CHECK(g_nv.tex_off == 0); CHECK(g_nv.tex_dev == dev);
    CHECK((uint8_t *)g_nv.tex_pool > img && (uint8_t *)g_nv.tex_pool < img + 0x1a0);
    CHECK(ni_tex(tex, img) == 1); CHECK(g_nv.pool_inits == 1); CHECK(g_nv.tex_inits == 2);   /* one pool per image */
    ni_fini(img); CHECK(g_nv.pool_finis == 1); ni_fini(img); CHECK(g_nv.pool_finis == 1);

    /* a format wider than the picture's room: refused, the game would stop with the red line */
    uint8_t img2[0x200] __attribute__((aligned(16))); memset(img2, 0, sizeof img2);
    ((void (*)(void *, int))runtime_mkw_override("_Z30nvnNativeImageBuilderSetFormatP21NVNnativeImageBuilder9NVNformat"))(builder, 0x2e);   /* 16 bytes: fits */
    CHECK(ni_init(img2, builder) == 1); CHECK(ni_tex(tex, img2) == 1); CHECK(g_nv.tex_stride == 384 * 16); ni_fini(img2);
    ((void (*)(void *, int))runtime_mkw_override("_Z30nvnNativeImageBuilderSetFormatP21NVNnativeImageBuilder9NVNformat"))(builder, 0x9999);   /* unknown format */
    CHECK(ni_init(img2, builder) == 1); CHECK(ni_tex(tex, img2) == 0);
    ((void (*)(void *, uint32_t))runtime_mkw_override("_Z41nvnNativeImageBuilderSetNativeImageHandleP21NVNnativeImageBuilderN2nn2gs17NativeImageHandleE"))(builder, 0x80000123u);
    ((void (*)(void *, int))runtime_mkw_override("_Z30nvnNativeImageBuilderSetFormatP21NVNnativeImageBuilder9NVNformat"))(builder, 0x38);
    CHECK(ni_init(img2, builder) == 1); CHECK(ni_tex(tex, img2) == 0);   /* a handle nobody made */

    int live = 0; for (int k = 0; k < BLANK_MAX; k++) live += g_blank[k].mem != NULL;
    CHECK(live == 3);
    fini(&t);   /* the images' pools are gone already: the memory goes with the storage */
    CHECK(dm_native_image(h0, &mem, &size, &w, &h, &stride) == 0); CHECK(image(&t, 0) == 0);
    live = 0; for (int k = 0; k < BLANK_MAX; k++) live += g_blank[k].mem != NULL;
    CHECK(live == 0);

    /* the other order: the storage first, then the native image (its pool still on the memory) */
    init(&t, 384, 216, 3, NULL, 0x1000);
    uint32_t g0 = image(&t, 0); CHECK(g0 && g0 != h0);   /* a new generation */
    CHECK(dm_native_image(g0, &mem, &size, &w, &h, &stride) == 1);
    ((void (*)(void *, uint32_t))runtime_mkw_override("_Z41nvnNativeImageBuilderSetNativeImageHandleP21NVNnativeImageBuilderN2nn2gs17NativeImageHandleE"))(builder, g0);
    CHECK(ni_init(img, builder) == 1); CHECK(ni_tex(tex, img) == 1);
    fini(&t);
    CHECK(dm_native_image(g0, &mem, &size, &w, &h, &stride) == 0);   /* the handle names nothing now */
    live = 0; int kept = -1; for (int k = 0; k < BLANK_MAX; k++) if (g_blank[k].mem) { live++; kept = k; }
    CHECK(live == 1); CHECK(kept >= 0 && g_blank[kept].released == 1 && g_blank[kept].pools == 1 && g_blank[kept].mem == mem);
    CHECK(mem[0] == 0 && mem[1536 * 216 - 1] == 0);   /* still mapped while the pool is on it */
    ni_fini(img);
    live = 0; for (int k = 0; k < BLANK_MAX; k++) live += g_blank[k].mem != NULL;
    CHECK(live == 0);

    init(&t, 16, 216, 3, NULL, 0x1000); CHECK(image(&t, 0) == 0);   /* out of the SDK's range: no pictures */
    init(&t, 384, 216, 5, NULL, 0x1000); CHECK(image(&t, 0) == 0);
}
static void test_native_memory(void) {
    Result (*create)(uint32_t *, void *, uint64_t, int, int) = runtime_mkw_override("_ZN2nn2gs3sdk18CreateNativeMemoryEPNS0_18NativeMemoryHandleEPvmNS_2os16MemoryPermissionENS0_3cpu18MemoryCacheabilityE");
    void (*destroy)(uint32_t) = runtime_mkw_override("_ZN2nn2gs3sdk19DestroyNativeMemoryENS0_18NativeMemoryHandleE");
    static uint8_t block[0x10000];
    uint32_t a = 0, b = 0; CHECK(create(&a, block, sizeof block, 3, 0) == 0); CHECK(a & 0x80000000u);
    uint8_t *mem; uint64_t size; uint32_t w, h, stride;
    CHECK(dm_native_image(a, &mem, &size, &w, &h, &stride) == 0);   /* memory, not a picture */
    destroy(a); CHECK(create(&b, block, sizeof block, 3, 0) == 0); CHECK(b != a);   /* a stale handle stays stale */
    destroy(a); CHECK(runtime_native_handle_free(b, NULL, NULL) == NH_MEMORY);
    uint32_t hs[64]; int made = 0;
    for (int i = 0; i < 64; i++) if (!create(&hs[i], block, sizeof block, 3, 0)) made++;
    CHECK(made == 64); uint32_t extra = 0; CHECK(create(&extra, block, sizeof block, 3, 0) == RES_FAIL); CHECK(extra == 0);
    for (int i = 0; i < 64; i++) destroy(hs[i]);
    CHECK(create(&extra, block, sizeof block, 3, 0) == 0); destroy(extra);
    CHECK(dm_native_image(0x101, &mem, &size, &w, &h, &stride) == 0);   /* a decoder pool handle no pool holds */
}
static void test_audio(void) {
    Result (*open)(void *, void *, void *, uint64_t, const char *, const int32_t *, int, int) =
        runtime_mkw_override("_ZN2nn5audio16OpenOutputStreamEPNS0_16OutputStreamTypeEPNS_2os11SystemEventEPvmRKNS0_15AudioDeviceNameERKNS0_12StreamFormatEii");
    int32_t fmt[3] = {5, 2, 48000}; char dev[0x100] = "AudioVirtualOutput"; uint8_t g[0x40], ev[0x30], buf[0x100];
    CHECK(open(g, ev, buf, sizeof buf, dev, fmt, 960, 480) == 0);
    CHECK(g_os.calls == 1 && g_os.g == g && g_os.ev == ev && g_os.buf == buf && g_os.size == sizeof buf && g_os.dev == dev && g_os.fmt == fmt);
    CHECK(g_os.frames == 960 && g_os.threshold == 480 && g_os.flags == 0);
    Result (*props)(uint8_t *, const char *) = runtime_mkw_override("_ZN2nn5audio32GetVirtualOutputDevicePropertiesEPNS0_23VirtualDevicePropertiesERKNS0_15AudioDeviceNameE");
    uint8_t p[0x120]; memset(p, 0xcc, sizeof p);
    CHECK(props(p, dev) == 0); CHECK(!strcmp((char *)p, "AudioVirtualOutput")); CHECK(p[0xff] == 0 && p[0x100] == 0 && p[0x10f] == 0); CHECK(p[0x110] == 0xcc);
}
static void test_small(void) {
    int (*touch)(void *, int) = runtime_mkw_override("_ZN2nn3hid20GetTouchScreenStatesILm16EEEiPNS0_16TouchScreenStateIXT_EEEi");
    uint8_t s[0x2a0]; memset(s, 0xcc, sizeof s);
    CHECK(touch(s, 0) == 0); CHECK(s[0] == 0xcc);
    CHECK(touch(s, 4) == 1); int64_t n1; memcpy(&n1, s, 8); CHECK(n1 >= 1); CHECK(s[8] == 0 && s[0x28f] == 0 && s[0x290] == 0xcc);
    CHECK(touch(s, 1) == 1); int64_t n2; memcpy(&n2, s, 8); CHECK(n2 == n1 + 1);
    unsigned (*en)(uint64_t, unsigned) = runtime_mkw_override("_ZN2nn3hid19EnableNmousePointerENS0_12NmouseHandleEb");
    CHECK(en(0, 1) == 1); CHECK(en(7, 1) == 0);
    Result (*list)(int *, uint64_t *, int) = runtime_mkw_override("_ZN2nn7account12ListAllUsersEPiPNS0_3UidEi");
    int count = -1; uint64_t uid[2] = {0, 0}; CHECK(list(&count, uid, 8) == 0); CHECK(count == 1 && uid[0] == 0x1111 && uid[1] == 0x2222);
    CHECK(list(&count, NULL, 0) == 0); CHECK(count == 0); CHECK(list(NULL, uid, 1) != 0);
    Result (*open_user)(void *, const void *) = runtime_mkw_override("_ZN2nn7account8OpenUserEPNS0_10UserHandleERKNS0_3UidE");
    uint8_t handle[24]; CHECK(open_user(handle, uid) == 0); CHECK(g_open_user_uid == uid);
    Result (*done)(void *, uint8_t *) = runtime_mkw_override("_ZN2nn7account12AsyncContext7HasDoneEPb");
    uint8_t d = 0; CHECK(done(NULL, &d) == 0 && d == 1);
    void *(*move)(void *, void *) = runtime_mkw_override("_ZN2nn7account12AsyncContextaSEOS1_"); CHECK(move(handle, uid) == handle);
    Result (*nsa)(uint8_t *, const void *) = runtime_mkw_override("_ZN2nn7account32IsNetworkServiceAccountAvailableEPbRKNS0_10UserHandleE");
    uint8_t avail = 1; CHECK(nsa(&avail, handle) == 0 && avail == 0);
    Result (*pathmax)(uint64_t *, const char *) = runtime_mkw_override("_ZN2nn2fs16GetPathLengthMaxEPmPKc");
    uint64_t m = 0; CHECK(pathmax(&m, "save:/a") == 0 && m == 0x300);
    Result (*u16)(uint8_t *, uint64_t *, const char *) = runtime_mkw_override("_ZN2nn2fs26GetUtf16EntryNameLengthMaxEPbPmPKc");
    uint8_t lim = 1; m = 0; CHECK(u16(&lim, &m, "save:/a") == 0 && lim == 0 && m == 0x300);
    uint32_t (*alog)(void) = runtime_mkw_override("_ZN2nn2fs6detail18IsEnabledAccessLogEv"); CHECK(alog() == 0);
    uint32_t (*mounted)(const char *) = runtime_mkw_override("_ZN2nn2fs13IsPathMountedEPKc");
    CHECK(mounted("save:/x") == 1 && !strcmp(g_mounted_path, "save:/x")); CHECK(mounted("nope:/x") == 0);
    Result (*rmd)(const char *) = runtime_mkw_override("_ZN2nn2fs15DeleteDirectoryEPKc"); CHECK(rmd("save:/d") == 0x1002 && !strcmp(g_deleted_path, "save:/d"));
    Result (*rnd)(const char *, const char *) = runtime_mkw_override("_ZN2nn2fs15RenameDirectoryEPKcS2_");
    CHECK(rnd("save:/a", "save:/b") == 0 && !strcmp(g_rename_from, "save:/a") && !strcmp(g_rename_to, "save:/b"));
    int64_t (*recv)(int, void *, uint64_t, int) = runtime_mkw_override("_ZN2nn6socket4RecvEiPvmNS0_7MsgFlagE");
    int64_t got = recv(3, s, 8, 0); CHECK(got == -1 && g_recv_calls == 1);   /* a long -1, not 4294967295 */
    int (*gai)(const char *, const char *, const void *, void **, const void *, uint64_t) = runtime_mkw_override("nnsocketGetAddrInfoWithOptions");
    void *res = (void *)1; CHECK(gai("a", "b", NULL, &res, NULL, 0) == 4 && res == NULL && g_gai_calls == 1);
    const char *(*gstr)(int) = runtime_mkw_override("nnsocketGAIStrError"); CHECK(!strcmp(gstr(4), "network unavailable"));
    Result (*ssl_init)(void) = runtime_mkw_override("nnsslInitialize"); CHECK(ssl_init() == 0);
    Result (*ssl_create)(void) = runtime_mkw_override("nnsslConnectionCreate"); CHECK(ssl_create() == 0x2A2);
    Result (*ip)(uint32_t *, uint32_t *, uint32_t *, uint32_t *, uint32_t *) = runtime_mkw_override("_ZN2nn4nifm22GetCurrentIpConfigInfoEPNS_6socket6InAddrES3_S3_S3_S3_");
    uint32_t ipv[5] = {9, 9, 9, 9, 9}; CHECK(ip(&ipv[0], &ipv[1], &ipv[2], &ipv[3], &ipv[4]) == 0x2A2 && !ipv[0] && !ipv[4]);
    uint32_t (*reason)(void) = runtime_mkw_override("_ZN2nn3ldn19GetDisconnectReasonEv"); CHECK(reason() == 0);
    Result (*ldn)(void) = runtime_mkw_override("_ZN2nn3ldn14DestroyNetworkEv"); CHECK(ldn() == 0x2A2);
    Result (*room)(void *) = runtime_mkw_override("_ZN2nn4chat11GetRoomInfoEPNS0_8RoomInfoE"); CHECK(room(s) == 0x2A2);
    Result (*room_ev)(void *) = runtime_mkw_override("_ZN2nn4chat28AttachToRoomInfoChangedEventEPNS_2os11SystemEventE");
    uint8_t sev[0x30] = {0}; CHECK(room_ev(sev) == 0 && sev[0] == 0xbd);
    uint32_t (*chatting)(void) = runtime_mkw_override("_ZN2nn4chat10IsChattingEv"); CHECK(chatting() == 0);
    void (*meminfo)(uint64_t *) = runtime_mkw_override("_ZN2nv21GetGraphicsMemoryInfoEPNS_10MemoryInfoE");
    uint64_t mi[9]; memset(mi, 0xcc, sizeof mi); meminfo(mi); CHECK(mi[0] == 0 && mi[7] == 0 && mi[8] == 0xccccccccccccccccull);
    uint64_t (*symname)(char *, uint64_t, uint64_t) = runtime_mkw_override("_ZN2nn4diag13GetSymbolNameEPcmm");
    char nb[8] = "xxxxxxx"; CHECK(symname(nb, sizeof nb, 0x1234) == 0 && nb[0] == 0);
    CHECK(runtime_mkw_override("_ZN2nn2ro12LookupSymbolEPmPKc") == NULL && runtime_mkw_override("_ZN2nn2ro18LookupModuleSymbolEPmPKNS0_6ModuleEPKc") == NULL);
}

/* [RED] lines name the game's call site, and every call site has its own budget */
static void test_logging(void) {
    show_fn show = runtime_mkw_override("_ZN2nn3err9ShowErrorERKNS0_18ErrorResultVariantE");
    void (*init)(void *, int, int, int, void *, uint64_t) = runtime_mkw_override("_ZN2nn4chat33InitializeLocalCameraVideoStorageEPNS0_20LocalCameraVideoTypeEiiiPvm");
    cap_begin();
    guest_via_switch(show); guest_direct(show);
    for (int i = 0; i < 20; i++) guest_via_switch(show);
    chat_type t; init(&t, 8, 8, 1, NULL, 0x1000);   /* another site: still says its [RED] line */
    const char *out = cap_end();
    CHECK(count_of(out, "show an error") == 16);
    CHECK(count_of(out, "show an error (ErrorResultVariant): only logged (from main+0x") == 15);
    CHECK(count_of(out, "show an error (ErrorResultVariant): only logged (from subsdk0+0x") == 1);
    CHECK(count_of(out, "camera video storage 8x8 x1 is out of the SDK's range") == 1);
}

int main(void) {
    test_names();
    test_camera();
    test_chat_and_native_images();
    test_native_memory();
    test_audio();
    test_small();
    test_logging();
    fprintf(stderr, "%d checks, %d failed\n", checks, failures);
    return failures != 0;
}
