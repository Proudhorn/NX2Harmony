/* Mario Kart World 1.8.0 (v917504, SDK 21.4.0): the SDK functions its modules reach that this runtime answers on the host,
   beyond what Ocarina of Time's runtime already answers (docs/DESIGN-MKW.md 4.6; the list and every name's source in
   docs/review/imports-v917504.md sections 4, 4.1 and 5 and imports-v917504.tsv). Built for --version mkw917504 only
   (build_ohos.py); services.c runtime_override asks runtime_mkw_override first, before its own table and the GAME_NS2
   chain, so a name answered here wins and NULL leaves it to the rest. None of these names is one Ocarina of Time's chain
   answers (imports-v917504.tsv's first category), so nothing the OoT runtime answers is taken over here.
   - Ported (33): the semantics of seedds/nxnative dm/host/hle_*.c and dm/gfx/hle_*.c (seedds/nxnative, MIT, 028a263),
     each with its file:line below, mapped onto this runtime's own pieces: the account table (account.c), the native handle
     table and dm_native_image (ns2_codec.c), the host NVN layer (hle_nvn.c, through nvn_slot_fn), the OutputStream of
     ns2_audio.c and the socket state of offline_host.c (through their own override tables, so their state stays one).
   - Not imports but called by the SDK through its own PLT, which the loader resolves through runtime_override too
     (imports-v917504.md 4.1): nn::fs's path limits, access log switch, IsPathMounted, RenameDirectory, DeleteDirectory
     (SDK 21's C library checks every path with them before nn::fs, and would otherwise open fsp-srv), and the camera
     session CreateCameraContext gives (a session of ipc.c that answers as a console with no camera).
   - Stubbed (73 with code, decision D6 offline single player): GameChat, ssl, socket, nifm, the network service account,
     ldn, the camera and gs::sdk's native memory, each returning what imports-v917504.md section 5 lists (nxnative's where it
     has one: RES_FAIL is its failure for cut features, dm/host/hle.h:14). The 14 weak imports nobody defines resolve to 0
     in the loader, as for Ocarina of Time, and need nothing here.
   - Left to the sdk: subsdk1's (Mono's) nn::ro::LookupSymbol and LookupModuleSymbol, which imports-v917504.tsv files as
     ported (nxnative dm/host/hle_ro.c:19, 35): DESIGN-MKW.md 4.6 moves them to the sdk, since Mono never starts
     (docs/review/sdk21-and-mono.md section 4); only subsdk1+0x256f84 and +0x2570d4 call them. */
#include "runtime.h"
#include "ipc.h"
#include "nvn.h"   /* gfx/nvn/include: the NVN types and enums the native image calls take */
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

typedef uint32_t Result;
#define RES_OK 0u
#define RES_FAIL 0x2A2u              /* nxnative's failure for cut features (dm/host/hle.h:14) */
#define RES_NO_CAMERA 0xdc4u         /* what MKW takes from the camera as "no camera" (main+0xcded80) */
#define RES_ACCOUNT_FAIL 0x7c67u     /* account.c's failure */

void runtime_describe_address(uint64_t a, char *out, size_t n);   /* loader.c */
void *runtime_ns2_audio_override(const char *name);                 /* ns2_audio.c */
void runtime_account_uid(uint64_t out[2]);                          /* account.c */
uint32_t runtime_account_open_user(void *out, const void *uid);     /* account.c (TOTK_GAME_MKW) */
unsigned runtime_fs_path_mounted(const char *path);                 /* fs_host.c (TOTK_GAME_MKW) */
unsigned runtime_fs_delete_directory(const char *path);             /* fs_host.c (TOTK_GAME_MKW) */
/* ns2_codec.c: the one table of native handles (TOTK_GAME_MKW) and the picture of a handle */
enum { NH_MEMORY = 1, NH_PICTURE = 2 };
uint32_t runtime_native_handle_new(int kind, void *mem, uint64_t size, uint32_t w, uint32_t h, uint32_t stride);
int runtime_native_handle_free(uint32_t handle, void **mem, uint64_t *size);
int dm_native_image(uint32_t handle, uint8_t **mem, uint64_t *size, uint32_t *w, uint32_t *h, uint32_t *stride);
void *nvn_slot_fn(const char *name);                    /* gfx/nvn/hle_nvn.c: the host's implementation of an NVN entry */
int nvn_fmt_bpb(int format, int *bw, int *bh);           /* gfx/nvn (nvn_tex.h): bytes per block, 0 for an unknown format */
int runtime_module_offset(uint64_t pc, const char **name, uint64_t *off);   /* loader.c: 1 when pc is in a loaded module */
extern int host_safe_read(uint64_t a, void *out, size_t n);                 /* host_os.c: 1 when the n bytes at a were read */

/* The game's call site of a host answer, for the [RED] lines: the first return address on the frame chain that lies in a
   loaded module. A call made on a guest stack enters through runtime_hle_switch, whose frame record {guest x29, guest x30}
   is the one above the answer's frame (hle_stack.S:24-27, 41: blr x16), so the answer's own return address is the
   trampoline's there; a call already on a host stack keeps x30, the caller itself (hle_stack.S:65-68: br x16). As
   hle_nvn.c guest_main_caller walks; 0 when no module address is within 6 frames. */
static __attribute__((noinline)) uint64_t mkw_guest_caller(void) {
    uint64_t fp = (uint64_t)(uintptr_t)__builtin_frame_address(0);
    for (int i = 0; i < 6 && fp && !(fp & 7); i++) {
        uint64_t f[2], off; const char *nm;
        if (!host_safe_read(fp, f, sizeof f)) break;
        if (runtime_module_offset(f[1], &nm, &off)) return f[1];
        if (f[0] <= fp) break;
        fp = f[0];
    }
    return 0;
}
/* Diagnostics: every call site has its own budget of MKW_SAY_MAX lines (the static in the macros), so a site that speaks
   on each call cannot use up the lines of a later [RED] one. */
#define MKW_SAY_MAX 16
static __attribute__((noinline)) void mkw_say(_Atomic unsigned *said, const char *what, int with_caller) {
    if (atomic_fetch_add(said, 1) >= MKW_SAY_MAX) return;
    if (!with_caller) { fprintf(stderr, "[mkw-hle] %s\n", what); return; }
    char at[96]; uint64_t lr = mkw_guest_caller();
    if (lr) runtime_describe_address(lr, at, sizeof at); else snprintf(at, sizeof at, "no module frame");
    fprintf(stderr, "[mkw-hle] %s (from %s)\n", what, at);
}
#define mkw_log(what) do { static _Atomic unsigned said_; mkw_say(&said_, (what), 0); } while (0)
#define mkw_log_caller(what) do { static _Atomic unsigned said_; mkw_say(&said_, (what), 1); } while (0)
static void mkw_noop(void) {}
static Result mkw_ok(void) { return RES_OK; }
static Result mkw_fail(void) { return RES_FAIL; }
static uint32_t mkw_zero(void) { return 0; }

/* ---------- oe: photographed contents, screenshots and recording (nxnative dm/host/hle_oe.c:100-101, 113, 254, 258-259) ----------
   No capture service on the host: the sections and switches are noted nowhere. */

/* ---------- hid ---------- */
/* SDK 21's Nmouse calls on a handle (nxnative dm/host/hle_hid.c:715-728): they return the SDK's bool. The merged handle (0,
   ns2_host.c GetMergedNmouseHandle) takes the pointer settings and has no device; any other handle is unknown. */
static int g_nmouse_range[2];
static unsigned mkw_nmouse_enable(uint64_t h, unsigned on) { (void)on; return h == 0; }
static unsigned mkw_nmouse_position(uint64_t h, int x, int y) { (void)x; (void)y; return h == 0; }
static void mkw_nmouse_ranges(int w, int h) { g_nmouse_range[0] = w; g_nmouse_range[1] = h; }
static void mkw_swap_npad(const uint32_t *a, const uint32_t *b) { (void)a; (void)b; }   /* hle_hid.c:528: ignored */
/* TouchScreenState<16> = { int64 sampling number; int32 count; int32 reserved; TouchState[16] (0x28 bytes each) }. The SDK
   reads it from hid shared memory the host never maps (input.c:134-136 for GetTouchScreenState<1>): one state, no touch
   (nxnative hle_hid.c:866-869 gives no touches outside handheld mode; the phone's touches are the on-screen pad's). */
typedef struct { int64_t sampling; int32_t count, reserved; uint8_t touch[16][0x28]; } mkw_touch16;
_Static_assert(sizeof(mkw_touch16) == 0x290, "nn::hid::TouchScreenState<16>");
static int mkw_touch_states16(mkw_touch16 *s, int n) {
    static _Atomic int64_t sampling;
    if (n <= 0 || !s) return 0;
    memset(s, 0, sizeof *s); s->sampling = atomic_fetch_add(&sampling, 1) + 1;
    return 1;
}

/* ---------- account (nxnative dm/host/hle_account.c) ---------- */
/* ListAllUsers (:19): the one local user, as account.c's list_users does for Breath of the Wild. OpenUser (:42): account.c,
   so GetUserId / CloseUser know the handle. */
static Result mkw_list_all_users(int *count, uint64_t *out, int max) {
    if (!count || (max > 0 && !out)) return RES_ACCOUNT_FAIL;
    *count = 0; if (max > 0) { runtime_account_uid(out); *count = 1; }
    return RES_OK;
}
static Result mkw_open_user(void *handle, const void *uid) { return runtime_account_open_user(handle, uid); }
/* AsyncContext (:137-140): account.c makes the context empty (constructor, destructor, an event signalled at once and a
   failed result); these three go with it. */
static Result mkw_async_has_done(void *self, uint8_t *done) { (void)self; if (done) *done = 1; return RES_OK; }
static Result mkw_async_cancel(void *self) { (void)self; return RES_OK; }
static void *mkw_async_move(void *self, void *other) { (void)other; return self; }
/* The network service account (:135, stub): none, the game stays offline. */
static Result mkw_nsa_available(uint8_t *out, const void *handle) { (void)handle; if (out) *out = 0; return RES_OK; }

/* ---------- graphics: gs, nv, vi ---------- */
/* gs::sdk::CheckGraphicsSystemInitialized (nxnative dm/gfx/hle_nv.c:30): the SDK's aborts unless its own graphics boot ran;
   the host's graphics layer is up from the start. MKW checks it before it makes its camera context (main+0xcdebf4). */
static void mkw_gs_check(const char *who, uint64_t n) { (void)who; (void)n; }
/* nv::GetGraphicsMemoryInfo (hle_nv.c:35): the SDK reads the NV driver object the host never makes. nv::MemoryInfo is 0x40
   bytes from SDK 11 on; a Switch 2 game hands nv::InitializeGraphics no pool (gfx_bridge.c), so every counter is 0. */
static void mkw_nv_memory_info(uint64_t *out) { if (out) memset(out, 0, 0x40); }
/* vi::SetLayerNextHdrAdjustableBezierMetadata (dm/gfx/hle_vi.c:164): SDR output, nothing to apply; the SDK forwards it
   through a table its graphics system fills, null on the host (ns2_host.c answers the other HDR metadata calls). */
static Result mkw_vi_bezier(void *layer, float a, float b, float c) { (void)layer; (void)a; (void)b; (void)c; return RES_OK; }

/* gs::sdk native memory (no nxnative counterpart, imports-v917504.md section 5): the SDK sends a gsv request (svc 0x21) and
   maps with svc 0x80, neither of which the runtime serves. The memory is the game's; the handle names it in ns2_codec.c's
   table (the camera's output buffer pools take it: main+0x1c6bc98, reached only with an open camera). NativeMemoryHandle
   is 32 bits (sdk+0x485d08). */
static Result mkw_gs_create_native_memory(uint32_t *out, void *mem, uint64_t size, int permission, int cacheability) {
    (void)permission; (void)cacheability;
    uint32_t h = runtime_native_handle_new(NH_MEMORY, mem, size, 0, 0, 0);
    if (!h) return RES_FAIL;
    if (out) *out = h;
    return RES_OK;
}
static void mkw_gs_destroy_native_memory(uint32_t h) { runtime_native_handle_free(h, NULL, NULL); }

/* ---------- blank pictures (GameChat's camera storage, below) ----------
   A picture the system would fill that the host has no source for: zeroed memory with room for 16 bytes a pixel (any
   uncompressed format: the format is known only when the game makes its texture, and the pool covers only the rows that
   texture uses, so the rest is never touched), named in ns2_codec.c's handle table with stride 0 (nxnative
   hle_codec_video.c dm_native_image_blank). Its memory outlives the memory pools made on it: the Vulkan backend maps a
   native buffer over a pool's range and copies it back when the pool goes (android/gfx/nvn_vk.c unback_pool), and MKW
   finalizes the storage and the native images in two separate functions (main+0x2996920, main+0x2996a70), in an order
   not read here. Freeing the storage drops the handle at once and the memory when its last pool goes. */
#define BLANK_MAX 32
/* Start and size on 64 KiB: the backend rounds a pool's range out to its page, up to the host-pointer import alignment
   (android/gfx/nvn_vk.c add_range), and that range must stay inside the picture's own mapping */
#define BLANK_ALIGN 0x10000ull
static struct { uint8_t *mem, *raw; uint64_t size, raw_size; uint32_t handle; int pools, released; } g_blank[BLANK_MAX];
static pthread_mutex_t g_blank_mu = PTHREAD_MUTEX_INITIALIZER;
static uint32_t blank_picture(uint32_t w, uint32_t h) {
    uint64_t size = ((uint64_t)((w * 16 + 63) & ~63u) * h + BLANK_ALIGN - 1) & ~(BLANK_ALIGN - 1), raw_size = size + BLANK_ALIGN;
    uint8_t *raw = mmap(NULL, (size_t)raw_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (raw == MAP_FAILED) return 0;
    uint8_t *mem = (uint8_t *)(((uintptr_t)raw + BLANK_ALIGN - 1) & ~(uintptr_t)(BLANK_ALIGN - 1));
    pthread_mutex_lock(&g_blank_mu);
    int k = 0; while (k < BLANK_MAX && g_blank[k].mem) k++;
    uint32_t handle = k < BLANK_MAX ? runtime_native_handle_new(NH_PICTURE, mem, size, w, h, 0) : 0;
    if (handle) { g_blank[k].mem = mem; g_blank[k].raw = raw; g_blank[k].size = size; g_blank[k].raw_size = raw_size; g_blank[k].handle = handle; g_blank[k].pools = 0; g_blank[k].released = 0; }
    pthread_mutex_unlock(&g_blank_mu);
    if (!handle) { munmap(raw, (size_t)raw_size); mkw_log("[RED] blank pictures: no room (32 at once, or the native handle table is full)"); }
    return handle;
}
static void blank_release(int k) {   /* g_blank_mu held: the memory goes once nothing names it and no pool is on it */
    if (g_blank[k].released && !g_blank[k].pools) { munmap(g_blank[k].raw, (size_t)g_blank[k].raw_size); memset(&g_blank[k], 0, sizeof g_blank[k]); }
}
static void blank_free(uint32_t handle) {
    if (!handle) return;
    pthread_mutex_lock(&g_blank_mu);
    for (int k = 0; k < BLANK_MAX; k++) if (g_blank[k].mem && !g_blank[k].released && g_blank[k].handle == handle) {
        runtime_native_handle_free(handle, NULL, NULL);
        g_blank[k].released = 1; g_blank[k].handle = 0; blank_release(k);
        break;
    }
    pthread_mutex_unlock(&g_blank_mu);
}
static int blank_pin(const uint8_t *mem) {   /* a pool on a blank picture's memory: its slot + 1, else 0 */
    int slot = 0;
    pthread_mutex_lock(&g_blank_mu);
    for (int k = 0; k < BLANK_MAX; k++) if (g_blank[k].mem && !g_blank[k].released && mem >= g_blank[k].mem && mem < g_blank[k].mem + g_blank[k].size) { g_blank[k].pools++; slot = k + 1; break; }
    pthread_mutex_unlock(&g_blank_mu);
    return slot;
}
static void blank_unpin(int slot) {
    if (slot <= 0 || slot > BLANK_MAX) return;
    pthread_mutex_lock(&g_blank_mu);
    if (g_blank[slot - 1].pools > 0) g_blank[slot - 1].pools--;
    blank_release(slot - 1);
    pthread_mutex_unlock(&g_blank_mu);
}

/* ---------- NVN native images (nxnative dm/gfx/nvn/hle_nvn.c:2639-2673) ----------
   main imports them by their C++ names from the sdk; they are not in the NVN proc table. MKW makes them only on GameChat's
   camera pictures (main+0xd31b98-0xd31d10 remote, +0xd322d8-0xd32410 local: RGBA8_SRGB, 384x216, three each) and stops
   (abort) when nvnNativeImageInitialize or nvnTextureInitializeFromNativeImage fails (main+0xd31ddc, +0xd31de0). The
   builder keeps the SDK's own fields (sdk+0x6bb080: +8 handle, +0xc permission, +0x10 format); the image is the game's
   0x200 bytes (main+0xd32328: the texture at +0x200), of which the SDK's own Initialize clears 0x1a0 (sdk+0x6bb130).
   A texture is a linear one over the picture's memory in a host memory pool, as in nxnative: CPU_UNCACHED pools are
   hashed once a frame by the Vulkan backend and re-uploaded when they change (android/gfx/vk_res.c), so a picture written
   later shows. */
typedef struct { NVNdevice *dev; uint32_t handle, permission, format; } mkw_ni_builder;
typedef struct { NVNdevice *dev; uint32_t handle, format, has_pool; int32_t blank; uint64_t span; NVNmemoryPool pool; } mkw_ni_image;   /* blank: blank_pin's slot; span: the pool's size */
_Static_assert(sizeof(mkw_ni_image) <= 0x1a0, "the game's NVNnativeImage");
static struct {
    void (*pb_defaults)(NVNmemoryPoolBuilder *), (*pb_device)(NVNmemoryPoolBuilder *, NVNdevice *);
    void (*pb_storage)(NVNmemoryPoolBuilder *, void *, size_t), (*pb_flags)(NVNmemoryPoolBuilder *, int);
    NVNboolean (*pool_init)(NVNmemoryPool *, const NVNmemoryPoolBuilder *); void (*pool_fini)(NVNmemoryPool *);
    void (*tb_defaults)(NVNtextureBuilder *), (*tb_device)(NVNtextureBuilder *, NVNdevice *), (*tb_target)(NVNtextureBuilder *, int);
    void (*tb_format)(NVNtextureBuilder *, int), (*tb_size2d)(NVNtextureBuilder *, int, int), (*tb_levels)(NVNtextureBuilder *, int);
    void (*tb_flags)(NVNtextureBuilder *, int), (*tb_stride)(NVNtextureBuilder *, ptrdiff_t), (*tb_storage)(NVNtextureBuilder *, NVNmemoryPool *, ptrdiff_t);
    NVNboolean (*tex_init)(NVNtexture *, const NVNtextureBuilder *);
} g_nvn;
static pthread_once_t g_nvn_once = PTHREAD_ONCE_INIT;
static void nvn_bind(void) {
#define BIND(field, name) g_nvn.field = (typeof(g_nvn.field))nvn_slot_fn(name)
    BIND(pb_defaults, "nvnMemoryPoolBuilderSetDefaults"); BIND(pb_device, "nvnMemoryPoolBuilderSetDevice");
    BIND(pb_storage, "nvnMemoryPoolBuilderSetStorage"); BIND(pb_flags, "nvnMemoryPoolBuilderSetFlags");
    BIND(pool_init, "nvnMemoryPoolInitialize"); BIND(pool_fini, "nvnMemoryPoolFinalize");
    BIND(tb_defaults, "nvnTextureBuilderSetDefaults"); BIND(tb_device, "nvnTextureBuilderSetDevice"); BIND(tb_target, "nvnTextureBuilderSetTarget");
    BIND(tb_format, "nvnTextureBuilderSetFormat"); BIND(tb_size2d, "nvnTextureBuilderSetSize2D"); BIND(tb_levels, "nvnTextureBuilderSetLevels");
    BIND(tb_flags, "nvnTextureBuilderSetFlags"); BIND(tb_stride, "nvnTextureBuilderSetStride"); BIND(tb_storage, "nvnTextureBuilderSetStorage");
    BIND(tex_init, "nvnTextureInitialize");
#undef BIND
}
static void mkw_ni_set_defaults(mkw_ni_builder *b) { b->handle = 0; b->permission = 0; b->format = 0; }   /* the device stays (the game sets it first) */
static void mkw_ni_set_device(mkw_ni_builder *b, NVNdevice *d) { b->dev = d; }
static void mkw_ni_set_handle(mkw_ni_builder *b, uint32_t h) { b->handle = h; }
static void mkw_ni_set_permission(mkw_ni_builder *b, int p) { b->permission = (uint32_t)p; }   /* no meaning for the host's memory */
static void mkw_ni_set_format(mkw_ni_builder *b, int f) { b->format = (uint32_t)f; }
static NVNboolean mkw_ni_initialize(mkw_ni_image *i, const mkw_ni_builder *b) {
    i->dev = b->dev; i->handle = b->handle; i->format = b->format; i->has_pool = 0; i->blank = 0; i->span = 0;
    return 1;
}
static void mkw_ni_finalize(mkw_ni_image *i) {
    if (i->has_pool) { pthread_once(&g_nvn_once, nvn_bind); g_nvn.pool_fini(&i->pool); blank_unpin(i->blank); }
    i->has_pool = 0; i->blank = 0; i->span = 0;
}
static NVNboolean mkw_ni_texture(NVNtexture *t, mkw_ni_image *i) {
    uint8_t *mem; uint64_t size; uint32_t w, h, stride;
    char line[160];
    if (!dm_native_image(i->handle, &mem, &size, &w, &h, &stride)) {
        snprintf(line, sizeof line, "[RED] nvnTextureInitializeFromNativeImage: handle %#x names no picture", i->handle);
        mkw_log_caller(line); return 0;
    }
    int bw = 1, bh = 1, bpb = nvn_fmt_bpb((int)i->format, &bw, &bh);
    /* A picture registered with stride 0 is blank: its rows are laid out as this texture's format asks */
    uint32_t rows = stride ? stride : ((uint32_t)bpb * w + 63) & ~63u;
    uint64_t span = ((uint64_t)rows * h + 0xfff) & ~0xfffull;
    if (bpb <= 0 || bw != 1 || bh != 1 || (uint64_t)bpb * w > rows || span > size || (i->has_pool && span > i->span)) {   /* a later texture fits the image's pool */
        snprintf(line, sizeof line, "[RED] nvnTextureInitializeFromNativeImage: format %#x on a %ux%u picture (rows %u, %llu bytes) not served",
                 i->format, w, h, rows, (unsigned long long)size);
        mkw_log_caller(line); return 0;
    }
    pthread_once(&g_nvn_once, nvn_bind);
    if (!i->has_pool) {
        NVNmemoryPoolBuilder pb;
        g_nvn.pb_defaults(&pb); g_nvn.pb_device(&pb, i->dev); g_nvn.pb_storage(&pb, mem, (size_t)span);
        g_nvn.pb_flags(&pb, NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED);
        if (!g_nvn.pool_init(&i->pool, &pb)) { mkw_log("[RED] nvnTextureInitializeFromNativeImage: the picture's memory pool failed"); return 0; }
        i->has_pool = 1; i->blank = blank_pin(mem); i->span = span;
    }
    NVNtextureBuilder tb;
    g_nvn.tb_defaults(&tb); g_nvn.tb_device(&tb, i->dev);
    g_nvn.tb_target(&tb, NVN_TEXTURE_TARGET_2D); g_nvn.tb_format(&tb, (int)i->format); g_nvn.tb_size2d(&tb, (int)w, (int)h); g_nvn.tb_levels(&tb, 1);
    g_nvn.tb_flags(&tb, NVN_TEXTURE_FLAGS_LINEAR); g_nvn.tb_stride(&tb, (ptrdiff_t)rows); g_nvn.tb_storage(&tb, &i->pool, 0);
    static _Atomic unsigned said;
    if (atomic_fetch_add(&said, 1) < 8) fprintf(stderr, "[mkw-hle] native image %#x: %ux%u format %#x, a linear texture over the host's picture\n", i->handle, w, h, i->format);
    return g_nvn.tex_init(t, &tb);
}

/* ---------- GameChat (nn::chat, D6: no chat; nxnative dm/host/hle_misc.c:245-322) ----------
   Each of the SDK's calls goes through the service object its Initialize makes from chat:u; the host has none. The camera
   video storage: SDK 22.2.0 (sdk+0x6b43c0, per nxnative) takes 32-1920 x 32-1080 pixels, 1-4 images and a page-aligned buffer,
   and zeroes the 0xe0-byte storage type. With no camera each image is a blank picture of that size (above), whose handles
   the storage type keeps; the game's buffer stays unused, so it needs only a page. */
typedef struct { uint32_t magic, count, image[4]; } mkw_chat_video;
_Static_assert(sizeof(mkw_chat_video) <= 0xe0, "nn::chat::LocalCameraVideoType / RemoteCameraVideoType");
#define CHAT_VIDEO_MAGIC 0x6d436d44u   /* "DmCm", as nxnative's */
static void chat_video_init(void *type, int w, int h, int n) {
    mkw_chat_video *v = type; memset(type, 0, 0xe0);
    if (w < 32 || w > 1920 || h < 32 || h > 1080 || n < 1 || n > 4) {
        char line[96]; snprintf(line, sizeof line, "[RED] chat: camera video storage %dx%d x%d is out of the SDK's range", w, h, n);
        mkw_log(line); return;
    }
    v->magic = CHAT_VIDEO_MAGIC; v->count = (uint32_t)n;
    for (int i = 0; i < n; i++) v->image[i] = blank_picture((uint32_t)w, (uint32_t)h);
    static _Atomic unsigned said;
    if (atomic_fetch_add(&said, 1) < 4) fprintf(stderr, "[mkw-hle] chat: camera video storage %dx%d x%d: blank pictures (no camera)\n", w, h, n);
}
static void chat_video_fini(void *type) {
    mkw_chat_video *v = type;
    if (v->magic == CHAT_VIDEO_MAGIC) for (uint32_t i = 0; i < v->count && i < 4; i++) blank_free(v->image[i]);
    memset(type, 0, 0xe0);
}
static uint32_t chat_video_image(const void *type, int i) {
    const mkw_chat_video *v = type;
    return v->magic == CHAT_VIDEO_MAGIC && i >= 0 && (uint32_t)i < v->count ? v->image[i] : 0;
}
static uint32_t mkw_chat_is_chatting(void) { return 0; }
static void mkw_chat_share_mode(int mode) { (void)mode; }
static Result mkw_chat_room_event(void *ev) { if (ev) hle_bind_system_event(ev, 0); return RES_OK; }   /* bound, never signalled */
static uint64_t mkw_chat_buffer_size(int w, int h, int n) { (void)w; (void)h; (void)n; return 0x1000; }
static void mkw_chat_storage_init(void *type, int w, int h, int n, void *buf, uint64_t size) { (void)buf; (void)size; chat_video_init(type, w, h, n); }
static void mkw_chat_storage_fini(void *type) { chat_video_fini(type); }
static uint32_t mkw_chat_image(const void *type, int i) { return chat_video_image(type, i); }
static Result mkw_chat_room_info(void *info) {   /* no room: fails, the structure as it was (the game ignores the result, main+0x2995d6c) */
    (void)info; static int once; if (!once++) mkw_log("chat: GetRoomInfo with no chat room: fails"); return RES_FAIL;
}
static Result mkw_chat_ok_p(const void *p) { (void)p; return RES_OK; }
static Result mkw_chat_ok_i(int v) { (void)v; return RES_OK; }   /* also ShowLocalCameraConfigurationVersion0: no nxnative counterpart, not shown as ShowCameraSharingGuide (:300) */
static Result mkw_chat_next_local(void *sync, void *type, int i, void *sync2) { (void)sync; (void)type; (void)i; (void)sync2; return RES_FAIL; }
static Result mkw_chat_next_remote(void *sync, void *type, int i, void *sync2, const void *id) { (void)sync; (void)type; (void)i; (void)sync2; (void)id; return RES_FAIL; }

/* ---------- the camera (D6: none; nxnative dm/host/hle_sf.c:35-57) ----------
   camera::sdk::CreateCameraContext asks the graphics system's user session (gsv) for a camera session; with none the SDK
   fails 0x3af3 (sdk+0x2bea10) and MKW aborts (main+0xcded98). Here it is a session of ipc.c that answers as a console with no
   camera, as nxnative did for MKW 1.8.0 (pull request #1116): every command 0xdc4, except 21, which copies the read end of
   an event that never fires. Read offline from main's proxy (vtable at main+0x352b3d0): MKW opens the device "Default"
   with command 3 and takes 0xdc4 as "no camera", any other failure aborts (main+0xcded80); it asks command 21 right after
   and aborts on any failure (main+0xcdc5b8); command 29 takes 0x7c4, 0xdc4 or 0xfc4 (main+0x25a6cc-0x25a6e4). The open of
   a camera, main+0x2995000 in state 2 of MKW's camera state machine (update main+0x2994bb0, main+0x2994bcc), tries four
   devices through main+0x1c6b630: command 25, then 22. A failure of 25 that is 0x7c4, 0xfc4 or 0x9c4 / 0xdc4 ((r & ~0x400)
   == 0x9c4) is returned, 0x5c4, 0xcdc4 and any other value abort (main+0x1c6b6d8-0x1c6b734); a failure of 22 is returned
   as it is. The caller takes 0xdc4 as no device (main+0x2995068-0x29950d4), so state 3, whose update (main+0x2994c70,
   set at main+0xcdc484) goes on to the commands of an open camera (main+0x2994c84 -> main+0x29950f0), is never entered
   (main+0x2994bd4). To be confirmed on the device: the first answer to every command is logged. The context is a
   32-bit handle (sdk+0x2beb78). */
static void camera_session(IpcSession *s, const IpcRequest *rq, IpcResponse *rs) {
    (void)s;
    /* The proxy's commands reach 210 (vtable main+0x352b3d0: +0xe8-0xf8 are 202-204): 256 bits, a count above */
    static _Atomic uint64_t seen[4]; static _Atomic unsigned above;
    unsigned cmd = rq->cmd;
    uint64_t bit = 1ull << (cmd & 63);
    int first = cmd < 256 ? !(atomic_fetch_or(&seen[cmd >> 6], bit) & bit) : atomic_fetch_add(&above, 1) < 8;
    if (cmd == 21) {
        static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; static uint32_t ev;
        pthread_mutex_lock(&mu); if (!ev) ev = runtime_event_new(); uint32_t w = ev; pthread_mutex_unlock(&mu);
        rs->copy[rs->ncopy++] = runtime_event_readable(w);
        if (first) fprintf(stderr, "[mkw-hle] camera: command 21 (the camera's event): an event that never fires\n");
        return;
    }
    rs->result = RES_NO_CAMERA;
    if (first) fprintf(stderr, "[mkw-hle] camera: command %u answered 0xdc4 (no camera)\n", cmd);   /* once a command, outside the per-site budget */
}
static Result mkw_camera_context(uint32_t *out) {
    uint32_t h = runtime_ipc_new_session("camera", camera_session, NULL, NULL);
    if (out) *out = h;
    char line[80]; snprintf(line, sizeof line, "camera context -> session %#x (no camera)", h); mkw_log(line);
    return RES_OK;
}
/* The applet's camera resource (hle_sf.c:55-56): always this game's. The output buffer pools (no nxnative counterpart; the
   SDK's reach svc 0x21): "no camera", reached only with an open camera (main+0x1c6bb10). */
static Result mkw_camera_none(void) { return RES_NO_CAMERA; }

/* ---------- network: ssl, socket, nifm, ldn (D6 offline; nxnative dm/host/hle_net.c, hle_offline.c) ---------- */
/* nnsslInitialize / nnsslFinalize succeed (hle_net.c:33-34: the network library's global init needs them); the rest of the
   C interface fails (:198-230). */
/* socket: SDK 21's internal::Initialize(int) is the service connection (hle_net.c:9): success, no session; SetAllocator
   (:156) keeps nothing. Recv with a MsgFlag (:167) fails as offline_host.c's Recv does, through its entry, so
   GetLastError there reads ENETDOWN. That entry is socket_down, an int (void) (offline_host.c:82, :278): it is called as
   such and its -1 widened here, since the 32-bit -1 it leaves in w0 reads as 4294967295 in the ssize_t x0 of this Recv
   (nxnative hle_net.c:167 returns a long -1). Name resolution with options fails as offline_host.c's GetAddrInfo
   (hle_offline.c:197). */
static Result mkw_socket_initialize(int n) { (void)n; return RES_OK; }
static void mkw_socket_allocator(void *resource) { (void)resource; }
static int64_t mkw_socket_recv(int s, void *buf, uint64_t n, int flags) {
    (void)s; (void)buf; (void)n; (void)flags;
    static int (*down)(void);
    if (!down) down = (int (*)(void))runtime_offline_override("_ZN2nn6socket4RecvEiPvmi");
    return down ? (int64_t)down() : -1;
}
static const char *mkw_gai_str(int e) { (void)e; return "network unavailable"; }   /* hle_offline.c:86, :200 */
static int mkw_gai_options(const char *node, const char *service, const void *hints, void **res, const void *opts, uint64_t n) {
    (void)opts; (void)n;
    static int (*gai)(const char *, const char *, const void *, void **);
    if (!gai) gai = (int (*)(const char *, const char *, const void *, void **))runtime_offline_override("nnsocketGetAddrInfo");
    if (gai) return gai(node, service, hints, res);
    if (res) *res = NULL;
    return 4;   /* EAI_FAIL */
}
/* nifm::GetCurrentIpConfigInfo with socket::InAddr (hle_offline.c:137): no configuration. */
static Result mkw_nifm_ip_config(uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d, uint32_t *e) {
    uint32_t *p[5] = {a, b, c, d, e}; for (int i = 0; i < 5; i++) if (p[i]) *p[i] = 0;
    return RES_FAIL;
}
/* ldn (hle_offline.c:23-51): ldn::Initialize already fails (offline_host.c), so the game takes its offline path; these fail
   too, GetDisconnectReason is 0. SetProtocol: no nxnative counterpart (the SDK's reaches the ldn service through its proxy),
   nothing to set: 0. */

/* ---------- audio: the device manager calls SDK 21 forms differently (auddmg:u, which the runtime does not serve) ---------- */
/* OpenOutputStream without the BitFlagSet (nxnative dm/host/hle_audio.c:618, OoT ns2_audio.c:70): the same stream as the
   overload with flags, flags 0. MKW opens one on the default virtual output (main+0x2979cc8) and aborts on failure. */
static Result mkw_open_output_stream(void *g, void *ev, void *buf, uint64_t size, const char *dev, const int32_t *fmt, int frames, int threshold) {
    static Result (*open)(void *, void *, void *, uint64_t, const char *, const int32_t *, int, int, uint32_t);
    if (!open) open = (Result (*)(void *, void *, void *, uint64_t, const char *, const int32_t *, int, int, uint32_t))runtime_ns2_audio_override(
        "_ZN2nn5audio16OpenOutputStreamEPNS0_16OutputStreamTypeEPNS_2os11SystemEventEPvmRKNS0_15AudioDeviceNameERKNS0_12StreamFormatEiiNS_4util10BitFlagSetILi32ENS0_16OutputStreamFlagEEE");
    if (!open) { mkw_log("[RED] OpenOutputStream: ns2_audio.c has no OutputStream"); return RES_FAIL; }
    return open(g, ev, buf, size, dev, fmt, frames, threshold, 0);
}
/* GetVirtualOutputDeviceProperties (no nxnative counterpart; the SDK's asks auddmg:u for the device profile). Its layout,
   from sdk+0x220fa8-0x220fc8: +0 the device name (0x100 bytes), +0x100 a 64-bit value and +0x108 a 32-bit value from the
   profile, whose meaning is not known; 0 here. MKW aborts on failure (main+0x2979d00, +0xbc5cb8) and reads none of the
   fields at either call. The device is ns2_audio.c's one "AudioVirtualOutput". */
static Result mkw_virtual_output_properties(uint8_t *props, const char *name) {
    if (!props || !name) return RES_FAIL;
    memset(props, 0, 0x110);
    memcpy(props, name, strnlen(name, 0xff));
    static int once; if (!once++) { char line[160]; snprintf(line, sizeof line, "audio: virtual output device properties of \"%.64s\": name only, the profile's two values 0", name); mkw_log_caller(line); }
    return RES_OK;
}

/* ---------- time, pl, diag, err ---------- */
static uint32_t mkw_network_clock_accurate(void) { return 0; }   /* nxnative dm/host/hle_time.c:87: offline, never sufficient */
static void mkw_request_font_load(int type) { (void)type; }        /* hle_sdk16.c:200: shared_font.c has them loaded at the first read */
static int mkw_backtrace(uint64_t *out, int n) { (void)out; (void)n; return 0; }   /* hle_sdk16.c:348: no frames */
static uint64_t mkw_symbol_name(char *buf, uint64_t n, uint64_t addr) { (void)addr; if (buf && n) buf[0] = 0; return 0; }   /* :359 */
static void mkw_show_error(const void *variant) { (void)variant; mkw_log_caller("[RED] the game asks to show an error (ErrorResultVariant): only logged"); }   /* hle_offline.c:168 */

/* ---------- nn::fs as SDK 21's C library calls it (imports-v917504.md 4.1; nxnative dm/host/hle_fs.c:629-646, 1011, 1031, 1174-1175) ----------
   Horizon's 0x300-byte limits for paths and entry names, no separate UTF-16 limit, no access log. RenameDirectory is
   fs_host.c's rename (rename(2) takes a directory as well); IsPathMounted and DeleteDirectory are fs_host.c's. */
static Result mkw_fs_path_max(uint64_t *out, const char *path) { (void)path; if (out) *out = 0x300; return RES_OK; }
static Result mkw_fs_utf16_max(uint8_t *limited, uint64_t *out, const char *path) { (void)path; if (limited) *limited = 0; if (out) *out = 0x300; return RES_OK; }
static uint32_t mkw_fs_access_log_mask(unsigned mask) { (void)mask; return 0; }
static uint32_t mkw_fs_path_mounted(const char *path) { return runtime_fs_path_mounted(path); }
static Result mkw_fs_delete_directory(const char *path) { return runtime_fs_delete_directory(path); }
static Result mkw_fs_rename_directory(const char *from, const char *to) {
    static Result (*rename_entry)(const char *, const char *);
    if (!rename_entry) rename_entry = (Result (*)(const char *, const char *))runtime_fs_override("_ZN2nn2fs10RenameFileEPKcS2_");
    return rename_entry ? rename_entry(from, to) : RES_FAIL;
}

void *runtime_mkw_override(const char *name) {
    static const struct { const char *name; void *fn; } entries[] = {
        /* ---- ported from nxnative (imports-v917504.md section 4) ---- */
        {"_ZN2nn2oe32BeginPresentPhotographedContentsEv", (void *)mkw_noop}, {"_ZN2nn2oe30EndPresentPhotographedContentsEv", (void *)mkw_noop},
        {"_ZN2nn2oe16EnableScreenShotEv", (void *)mkw_noop}, {"_ZN2nn2oe17DisableScreenShotEv", (void *)mkw_noop},
        {"_ZN2nn2oe15EnableRecordingEv", (void *)mkw_noop}, {"_ZN2nn2oe16DisableRecordingEv", (void *)mkw_noop},
        {"_ZN2nn3hid19EnableNmousePointerENS0_12NmouseHandleEb", (void *)mkw_nmouse_enable},
        {"_ZN2nn3hid24SetNmousePointerPositionENS0_12NmouseHandleEii", (void *)mkw_nmouse_position},
        {"_ZN2nn3hid22SetNmousePointerRangesEii", (void *)mkw_nmouse_ranges},
        {"_ZN2nn3hid18SwapNpadAssignmentERKjS2_", (void *)mkw_swap_npad},
        {"_ZN2nn3hid20GetTouchScreenStatesILm16EEEiPNS0_16TouchScreenStateIXT_EEEi", (void *)mkw_touch_states16},
        {"_ZN2nn7account8OpenUserEPNS0_10UserHandleERKNS0_3UidE", (void *)mkw_open_user},
        {"_ZN2nn7account12ListAllUsersEPiPNS0_3UidEi", (void *)mkw_list_all_users},
        {"_ZN2nn7account12AsyncContext7HasDoneEPb", (void *)mkw_async_has_done}, {"_ZN2nn7account12AsyncContext6CancelEv", (void *)mkw_async_cancel},
        {"_ZN2nn7account12AsyncContextaSEOS1_", (void *)mkw_async_move},
        {"_Z32nvnNativeImageBuilderSetDefaultsP21NVNnativeImageBuilder", (void *)mkw_ni_set_defaults},
        {"_Z30nvnNativeImageBuilderSetDeviceP21NVNnativeImageBuilderP9NVNdevice", (void *)mkw_ni_set_device},
        {"_Z41nvnNativeImageBuilderSetNativeImageHandleP21NVNnativeImageBuilderN2nn2gs17NativeImageHandleE", (void *)mkw_ni_set_handle},
        {"_Z40nvnNativeImageBuilderSetMemoryPermissionP21NVNnativeImageBuilder30NVNnativeImageMemoryPermission", (void *)mkw_ni_set_permission},
        {"_Z30nvnNativeImageBuilderSetFormatP21NVNnativeImageBuilder9NVNformat", (void *)mkw_ni_set_format},
        {"_Z24nvnNativeImageInitializeP14NVNnativeImagePK21NVNnativeImageBuilder", (void *)mkw_ni_initialize},
        {"_Z22nvnNativeImageFinalizeP14NVNnativeImage", (void *)mkw_ni_finalize},
        {"_Z35nvnTextureInitializeFromNativeImageP10NVNtextureP14NVNnativeImage", (void *)mkw_ni_texture},
        {"_ZN2nn2gs3sdk30CheckGraphicsSystemInitializedEPKcm", (void *)mkw_gs_check},
        {"_ZN2nv21GetGraphicsMemoryInfoEPNS_10MemoryInfoE", (void *)mkw_nv_memory_info},
        {"_ZN2nn2vi39SetLayerNextHdrAdjustableBezierMetadataEPNS0_5LayerEfff", (void *)mkw_vi_bezier},
        {"_ZN2nn4time26StandardNetworkSystemClock20IsAccuracySufficientEv", (void *)mkw_network_clock_accurate},
        {"_ZN2nn2pl21RequestSharedFontLoadENS0_14SharedFontTypeE", (void *)mkw_request_font_load},
        {"_ZN2nn4diag12GetBacktraceEPmi", (void *)mkw_backtrace}, {"_ZN2nn4diag13GetSymbolNameEPcmm", (void *)mkw_symbol_name},
        {"_ZN2nn3err9ShowErrorERKNS0_18ErrorResultVariantE", (void *)mkw_show_error},
        {"_ZN2nn5audio16OpenOutputStreamEPNS0_16OutputStreamTypeEPNS_2os11SystemEventEPvmRKNS0_15AudioDeviceNameERKNS0_12StreamFormatEii", (void *)mkw_open_output_stream},
        /* ---- the SDK's own calls (section 4.1) ---- */
        {"_ZN2nn2fs16GetPathLengthMaxEPmPKc", (void *)mkw_fs_path_max}, {"_ZN2nn2fs21GetEntryNameLengthMaxEPmPKc", (void *)mkw_fs_path_max},
        {"_ZN2nn2fs21GetUtf16PathLengthMaxEPbPmPKc", (void *)mkw_fs_utf16_max}, {"_ZN2nn2fs26GetUtf16EntryNameLengthMaxEPbPmPKc", (void *)mkw_fs_utf16_max},
        {"_ZN2nn2fs6detail18IsEnabledAccessLogEj", (void *)mkw_fs_access_log_mask}, {"_ZN2nn2fs6detail18IsEnabledAccessLogEv", (void *)mkw_zero},
        {"_ZN2nn2fs15RenameDirectoryEPKcS2_", (void *)mkw_fs_rename_directory}, {"_ZN2nn2fs15DeleteDirectoryEPKc", (void *)mkw_fs_delete_directory},
        {"_ZN2nn2fs13IsPathMountedEPKc", (void *)mkw_fs_path_mounted},
        /* ---- stubs (section 5) ---- */
        /* GameChat (26) */
        {"_ZN2nn4chat10InitializeEv", (void *)mkw_noop}, {"_ZN2nn4chat10IsChattingEv", (void *)mkw_chat_is_chatting},
        {"_ZN2nn4chat20SetScreenSharingModeENS0_17ScreenSharingModeE", (void *)mkw_chat_share_mode},
        {"_ZN2nn4chat28AttachToRoomInfoChangedEventEPNS_2os11SystemEventE", (void *)mkw_chat_room_event},
        {"_ZN2nn4chat35CalculateLocalCameraVideoBufferSizeEiii", (void *)mkw_chat_buffer_size},
        {"_ZN2nn4chat36CalculateRemoteCameraVideoBufferSizeEiii", (void *)mkw_chat_buffer_size},
        {"_ZN2nn4chat33InitializeLocalCameraVideoStorageEPNS0_20LocalCameraVideoTypeEiiiPvm", (void *)mkw_chat_storage_init},
        {"_ZN2nn4chat34InitializeRemoteCameraVideoStorageEPNS0_21RemoteCameraVideoTypeEiiiPvm", (void *)mkw_chat_storage_init},
        {"_ZN2nn4chat31FinalizeLocalCameraVideoStorageEPNS0_20LocalCameraVideoTypeE", (void *)mkw_chat_storage_fini},
        {"_ZN2nn4chat32FinalizeRemoteCameraVideoStorageEPNS0_21RemoteCameraVideoTypeE", (void *)mkw_chat_storage_fini},
        {"_ZN2nn4chat25GetLocalCameraImageHandleEPKNS0_20LocalCameraVideoTypeEi", (void *)mkw_chat_image},
        {"_ZN2nn4chat26GetRemoteCameraImageHandleEPKNS0_21RemoteCameraVideoTypeEi", (void *)mkw_chat_image},
        {"_ZN2nn4chat11GetRoomInfoEPNS0_8RoomInfoE", (void *)mkw_chat_room_info},
        {"_ZN2nn4chat13SetSharingKeyERKNS0_10SharingKeyE", (void *)mkw_chat_ok_p}, {"_ZN2nn4chat15ClearSharingKeyEv", (void *)mkw_noop},
        {"_ZN2nn4chat13ShowChatStartERKNS_7account3UidE", (void *)mkw_chat_ok_p}, {"_ZN2nn4chat22ShowCameraSharingGuideEv", (void *)mkw_ok},
        {"_ZN2nn4chat36ShowLocalCameraConfigurationVersion0ENS0_25CameraImageProcessingModeE", (void *)mkw_chat_ok_i},
        {"_ZN2nn4chat25StartLocalCameraStreamingEv", (void *)mkw_ok}, {"_ZN2nn4chat24StopLocalCameraStreamingEv", (void *)mkw_ok},
        {"_ZN2nn4chat26StartRemoteCameraStreamingERKNS_7account23NetworkServiceAccountIdE", (void *)mkw_chat_ok_p},
        {"_ZN2nn4chat25StopRemoteCameraStreamingERKNS_7account23NetworkServiceAccountIdE", (void *)mkw_chat_ok_p},
        {"_ZN2nn4chat27RequestNextLocalCameraImageEPNS_2gs16NativeSyncHandleEPNS0_20LocalCameraVideoTypeEiS2_", (void *)mkw_chat_next_local},
        {"_ZN2nn4chat28RequestNextRemoteCameraImageEPNS_2gs16NativeSyncHandleEPNS0_21RemoteCameraVideoTypeEiS2_RKNS_7account23NetworkServiceAccountIdE", (void *)mkw_chat_next_remote},
        {"_ZN2nn4chat46BeginFullScreenWithLocalCameraAvailableSectionEb", (void *)mkw_chat_ok_i},
        {"_ZN2nn4chat44EndFullScreenWithLocalCameraAvailableSectionEv", (void *)mkw_noop},
        /* ssl (21) */
        {"nnsslInitialize", (void *)mkw_ok}, {"nnsslFinalize", (void *)mkw_ok},
        {"nnsslConnectionCreate", (void *)mkw_fail}, {"nnsslConnectionDestroy", (void *)mkw_fail}, {"nnsslConnectionDoHandshakeWithCertBuffer", (void *)mkw_fail},
        {"nnsslConnectionGetConnectionId", (void *)mkw_fail}, {"nnsslConnectionGetNextAlpnProto", (void *)mkw_fail}, {"nnsslConnectionGetVerifyCertError", (void *)mkw_fail},
        {"nnsslConnectionPeek", (void *)mkw_fail}, {"nnsslConnectionPending", (void *)mkw_fail}, {"nnsslConnectionRead", (void *)mkw_fail},
        {"nnsslConnectionSetHostName", (void *)mkw_fail}, {"nnsslConnectionSetIoMode", (void *)mkw_fail}, {"nnsslConnectionSetNextAlpnProto", (void *)mkw_fail},
        {"nnsslConnectionSetOption", (void *)mkw_fail}, {"nnsslConnectionSetSessionCacheMode", (void *)mkw_fail}, {"nnsslConnectionSetSocketDescriptor", (void *)mkw_fail},
        {"nnsslConnectionSetVerifyOption", (void *)mkw_fail}, {"nnsslConnectionWrite", (void *)mkw_fail},
        {"nnsslContextDestroy", (void *)mkw_fail}, {"nnsslContextGetContextId", (void *)mkw_fail},
        /* socket (6) */
        {"_ZN2nn6socket8internal10InitializeEi", (void *)mkw_socket_initialize}, {"_ZN2nn6socket12SetAllocatorEPNS_14MemoryResourceE", (void *)mkw_socket_allocator},
        {"_ZN2nn6socket4RecvEiPvmNS0_7MsgFlagE", (void *)mkw_socket_recv},
        {"_ZN2nn6socket11GAIStrErrorENS0_7AiErrnoE", (void *)mkw_gai_str}, {"nnsocketGAIStrError", (void *)mkw_gai_str},
        {"nnsocketGetAddrInfoWithOptions", (void *)mkw_gai_options},
        /* nifm and the network service account (2) */
        {"_ZN2nn4nifm22GetCurrentIpConfigInfoEPNS_6socket6InAddrES3_S3_S3_S3_", (void *)mkw_nifm_ip_config},
        {"_ZN2nn7account32IsNetworkServiceAccountAvailableEPbRKNS0_10UserHandleE", (void *)mkw_nsa_available},
        /* ldn (8) */
        {"_ZN2nn3ldn20CreateNetworkPrivateERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_17SecurityParameterERKNS0_10UserConfigEiPKNS0_12AddressEntryE", (void *)mkw_fail},
        {"_ZN2nn3ldn14ConnectPrivateERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_17SecurityParameterERKNS0_10UserConfigEiNS0_13ConnectOptionE", (void *)mkw_fail},
        {"_ZN2nn3ldn14DestroyNetworkEv", (void *)mkw_fail}, {"_ZN2nn3ldn20GetSecurityParameterEPNS0_17SecurityParameterE", (void *)mkw_fail},
        {"_ZN2nn3ldn22SetStationAcceptPolicyENS0_12AcceptPolicyE", (void *)mkw_fail}, {"_ZN2nn3ldn20AddAcceptFilterEntryENS0_10MacAddressE", (void *)mkw_fail},
        {"_ZN2nn3ldn19GetDisconnectReasonEv", (void *)mkw_zero}, {"_ZN2nn3ldn11SetProtocolENS0_8ProtocolE", (void *)mkw_zero},
        /* camera (7) */
        {"_ZN2nn6camera3sdk19CreateCameraContextEPNS_5gsdrv18UniqueNativeHandleE", (void *)mkw_camera_context},
        {"_ZN2nn6applet24BeginUsingCameraResourceEv", (void *)mkw_ok}, {"_ZN2nn6applet22EndUsingCameraResourceEv", (void *)mkw_ok},
        {"_ZN2nn6camera3sdk23CalculateImageArraySizeEPNS_3gsv10MemorySizeES4_RKNS2_7imgdesc4impl4user5ounce25CameraUserImagePreferenceEj", (void *)mkw_camera_none},
        {"_ZN2nn6camera3sdk22CreateOutputBufferPoolEPNS_3gsv15UserImageHandleERKNS2_7imgdesc4impl4user5ounce25CameraUserImagePreferenceEjNS2_16UserMemoryHandleE", (void *)mkw_camera_none},
        {"_ZN2nn6camera3sdk23DestroyOutputBufferPoolENS_3gsv15UserImageHandleE", (void *)mkw_camera_none},
        {"_ZN2nn6camera3sdk28DestroyAliasOutputBufferPoolENS_3gsv15UserImageHandleE", (void *)mkw_camera_none},
        /* no counterpart, written here (3) */
        {"_ZN2nn2gs3sdk18CreateNativeMemoryEPNS0_18NativeMemoryHandleEPvmNS_2os16MemoryPermissionENS0_3cpu18MemoryCacheabilityE", (void *)mkw_gs_create_native_memory},
        {"_ZN2nn2gs3sdk19DestroyNativeMemoryENS0_18NativeMemoryHandleE", (void *)mkw_gs_destroy_native_memory},
        {"_ZN2nn5audio32GetVirtualOutputDevicePropertiesEPNS0_23VirtualDevicePropertiesERKNS0_15AudioDeviceNameE", (void *)mkw_virtual_output_properties},
    };
    for (size_t i = 0; i < sizeof entries / sizeof *entries; i++) if (!strcmp(name, entries[i].name)) return entries[i].fn;
    return NULL;
}
