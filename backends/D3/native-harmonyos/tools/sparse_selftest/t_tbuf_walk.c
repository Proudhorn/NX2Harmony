/* T14.4 / T14.5 / T14.7 (SW5 P1b): the runtime's side of the buffer textures' view format, as it is. run_p1b.py lifts
   vk_res.c's SW5 block (g_tbuf_fview, tbuf_class_usable, tbuf_class_note, tbuf_as), vk_shader.c's tbuf_classes and
   vk_draw.c's three texel-buffer sites (the recorder's and the walker's bindings, the empty-slot fallback; as site_record,
   site_walk, site_fill) into tbuf_walk_lifted.inc, and checks on the text that vk_shader.c runs tbuf_classes on every
   module after its binding lines. Around them, stubs: the texture registry (vk_treg_get, vk_tex_get, nvn_hm_get), vk_fmt
   over a few NVN formats, tbuf_by_id handing out the NVN format's view the test sets (tbv over tb_buffer / tb_offset /
   tb_range), vkCreateBufferView and retire_bview logged, the device's uniform texel buffer formats.
     T14.4 tbuf_as: a view of the declared class made once and kept, one a class, the NVN view where the class is its
           own or the binding is writable or has no class, made again when the NVN view's range moves (the old one
           retired), the NVN view where no view keeps the bits or the device lacks the format (a red line once); storage
           bindings (VK_TBUF_STORAGE, or writable) keep the NVN view, another class red once; with g_tbuf_fview 0 (the
           probe found float views losing integer bits) a float declaration over R32UI keeps the NVN view (red once),
           the other classes and float data as before;
     T14.5 tbuf_classes: is_int of each texel buffer binding from t_tbuf_scan.comp's module (float 0, uint 1, sint 2),
           other bindings untouched. argv: t_tbuf_scan.spv;
     T14.7 the three vk_draw.c sites: each asks for vk_tbuf_bind_class of the binding (the declared class, with
           VK_TBUF_STORAGE for a storage texel buffer descriptor or a written binding) through the class forms
           (vk_tbuf_by_id_record_as, vk_tbuf_by_id_as, vk_dummy_tbuf_as), a texture or none, images and textures. */
#include <vulkan/vulkan.h>
#include <pthread.h>
#include "vk_tbuf_fmt.h"
#include "selftest.h"

static unsigned g_red, g_logs;
#define LOGV(...) do { char l_[512]; snprintf(l_, sizeof l_, __VA_ARGS__); g_logs++; if (strstr(l_, "【红】")) g_red++; if (getenv("TB_VERBOSE")) printf("    log: %s\n", l_); } while (0)
typedef struct { struct { int format; } d; uint64_t serial; } tex_t;
typedef struct { tex_t t; int ok; } vk_treg;
typedef struct vk_tex {
    uint64_t serial;
    VkBufferView tbv; VkBuffer tb_buffer; VkDeviceSize tb_offset, tb_range;
    VkBufferView tbv_as[3]; VkBuffer tba_buffer[3]; VkDeviceSize tba_offset[3], tba_range[3];
} vk_tex;
static vk_tex g_tex[16]; static tex_t g_reg[16]; static int g_reg_ok[16];
static pthread_mutex_t g_tex_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_by_serial;
static int vk_treg_get(int tid, vk_treg *out) { if (tid <= 0 || tid >= 16 || !g_reg_ok[tid]) return 0; out->t = g_reg[tid]; out->ok = 1; return 1; }
static vk_tex *vk_tex_get(const tex_t *t) { return t->serial < 16 && (t->serial & 1) ? &g_tex[t->serial] : NULL; }   /* odd serials: vk_tex_get finds it */
static vk_tex *nvn_hm_get(int *map, const uint64_t *serial) { (void)map; return *serial < 16 ? &g_tex[*serial] : NULL; }
enum { NVN_R8UI = 0x02, NVN_R32F = 0x0A, NVN_R32UI = 0x0B, NVN_R32I = 0x0C, NVN_RGB32UI = 0x2B, NVN_RGBA32F = 0x2E, NVN_RGBA32UI = 0x2F };
static int vk_fmt(int nvn, VkFormat *f, VkComponentMapping *m) {
    (void)m;
    switch (nvn) {
        case NVN_R8UI: *f = VK_FORMAT_R8_UINT; return 1;
        case NVN_R32F: *f = VK_FORMAT_R32_SFLOAT; return 1;
        case NVN_R32UI: *f = VK_FORMAT_R32_UINT; return 1;
        case NVN_R32I: *f = VK_FORMAT_R32_SINT; return 1;
        case NVN_RGB32UI: *f = VK_FORMAT_R32G32B32_UINT; return 1;
        case NVN_RGBA32F: *f = VK_FORMAT_R32G32B32A32_SFLOAT; return 1;
        case NVN_RGBA32UI: *f = VK_FORMAT_R32G32B32A32_UINT; return 1;
        default: return 0;
    }
}
static VkBufferView g_main_of[16];   /* tbuf_by_id's answer per tid (the test sets g_tex[...].tbv to it) */
static VkBufferView tbuf_by_id(int tid, int writable, VkDescriptorBufferInfo *live, uint32_t *reason) { (void)writable; (void)live; (void)reason; return tid > 0 && tid < 16 ? g_main_of[tid] : VK_NULL_HANDLE; }
typedef struct { VkBufferView bv; VkBuffer buf; } retired_t;
static retired_t g_retired[64]; static int g_nretired;
static void retire_bview(VkBufferView bv, VkBuffer buffer) { if (g_nretired < 64) g_retired[g_nretired++] = (retired_t){bv, buffer}; }
static struct { VkFormat format; VkBuffer buffer; VkDeviceSize offset, range; } g_made[64]; static int g_nmade; static uintptr_t g_handle = 0x9000;
static VkResult fake_create_view(VkDevice d, const VkBufferViewCreateInfo *ci, const VkAllocationCallbacks *a, VkBufferView *v) {
    (void)d; (void)a;
    if (g_nmade < 64) { g_made[g_nmade].format = ci->format; g_made[g_nmade].buffer = ci->buffer; g_made[g_nmade].offset = ci->offset; g_made[g_nmade].range = ci->range; g_nmade++; }
    *v = (VkBufferView)(g_handle += 0x10); return VK_SUCCESS;
}
#define vkCreateBufferView fake_create_view
static VkFormat g_unsupported = VK_FORMAT_R32G32B32_SFLOAT;
static void fake_props(VkPhysicalDevice pd, VkFormat f, VkFormatProperties *p) { (void)pd; memset(p, 0, sizeof *p); if (f != g_unsupported) p->bufferFeatures = VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT; }
static struct { VkDevice dev; VkPhysicalDevice pd; void (*get_format_props)(VkPhysicalDevice, VkFormat, VkFormatProperties *); } V = {0, 0, fake_props};
typedef struct { uint16_t binding, count; uint8_t kind, dtype, target, rw, is_int; int16_t reg, sreg; uint16_t off; uint64_t extent; } vk_bind;
typedef struct { int nb; vk_bind *b; } vk_shader;
/* vk_draw.c's sites around them (T14.7): the shader state's texture and image handles, the descriptors they fill, and the
   calls they make (logged) */
enum { RB_TEX = 1, RB_IMG = 2 };
static struct { uint64_t img[3][32], tex[3][128]; } S;
typedef struct { VkBufferView t; VkDescriptorBufferInfo lag_range; uint32_t lag_reason; } rec_desc;
typedef struct { VkBufferView t; } walk_desc;
typedef struct { VkBufferView t; } fill_desc;
static struct { const char *fn; int tid, writable, cls; } g_call[8]; static int g_ncall;
static VkBufferView called(const char *fn, int tid, int writable, int cls, VkBufferView v) {
    if (g_ncall < 8) { g_call[g_ncall].fn = fn; g_call[g_ncall].tid = tid; g_call[g_ncall].writable = writable; g_call[g_ncall].cls = cls; g_ncall++; }
    return v;
}
static VkBufferView vk_tbuf_by_id_record_as(int tid, int writable, VkDescriptorBufferInfo *live, uint32_t *reason, int cls) { (void)live; (void)reason; return called("record_as", tid, writable, cls, (VkBufferView)(uintptr_t)(0x7000 + tid)); }
static VkBufferView vk_tbuf_by_id_record(int tid, int writable, VkDescriptorBufferInfo *live, uint32_t *reason) { (void)live; (void)reason; return called("record_nvn", tid, writable, -9, (VkBufferView)(uintptr_t)(0x7800 + tid)); }
static VkBufferView vk_tbuf_by_id_as(int tid, int writable, int cls) { return called("walk_as", tid, writable, cls, (VkBufferView)(uintptr_t)(0x7000 + tid)); }
static VkBufferView vk_tbuf_by_id(int tid, int writable) { return called("walk_nvn", tid, writable, -9, (VkBufferView)(uintptr_t)(0x7800 + tid)); }
static VkBufferView vk_dummy_tbuf_as(int cls) { return called("dummy_as", 0, 0, cls, (VkBufferView)(uintptr_t)(0x6000 + cls)); }
static VkBufferView vk_dummy_tbuf(void) { return called("dummy", 0, 0, -9, (VkBufferView)(uintptr_t)0x6f00); }
#include "tbuf_walk_lifted.inc"

static VkBuffer BUF(uintptr_t n) { return (VkBuffer)n; }
static VkBufferView VIEW(uintptr_t n) { return (VkBufferView)n; }
static void texture(int tid, int nvn, uint64_t serial, uintptr_t view, uintptr_t buf, VkDeviceSize off, VkDeviceSize range) {
    g_reg[tid].d.format = nvn; g_reg[tid].serial = serial; g_reg_ok[tid] = 1;
    vk_tex *x = &g_tex[serial]; x->serial = serial; x->tbv = VIEW(view); x->tb_buffer = BUF(buf); x->tb_offset = off; x->tb_range = range;
    g_main_of[tid] = VIEW(view);
}
static void t_as(void) {
    item_begin();
    texture(1, NVN_R32UI, 3, 0x100, 0xa0, 0x100, 0x400);   /* KTGL's list: R32UI words */
    VkBufferView f1 = tbuf_as(1, 0, NULL, NULL, VK_TBUF_FLOAT);
    CHECK(f1 && f1 != VIEW(0x100) && g_nmade == 1 && g_made[0].format == VK_FORMAT_R32_SFLOAT && g_made[0].buffer == BUF(0xa0) && g_made[0].offset == 0x100 && g_made[0].range == 0x400,
          "float over R32UI: a R32_SFLOAT view of the same range (made %d, format %d)", g_nmade, g_nmade ? (int)g_made[0].format : -1);
    CHECK(tbuf_as(1, 0, NULL, NULL, VK_TBUF_FLOAT) == f1 && g_nmade == 1, "float again: the same view, none made");
    CHECK(tbuf_as(1, 0, NULL, NULL, VK_TBUF_UINT) == VIEW(0x100) && g_nmade == 1, "uint: the NVN view");
    VkBufferView s1 = tbuf_as(1, 0, NULL, NULL, VK_TBUF_SINT);
    CHECK(s1 && s1 != f1 && s1 != VIEW(0x100) && g_nmade == 2 && g_made[1].format == VK_FORMAT_R32_SINT, "sint: its own view beside the float one");
    CHECK(tbuf_as(1, 0, NULL, NULL, VK_TBUF_FLOAT) == f1, "the float view kept beside the sint one");
    CHECK(tbuf_as(1, 1, NULL, NULL, VK_TBUF_FLOAT) == VIEW(0x100), "writable: the NVN view");
    CHECK(tbuf_as(1, 0, NULL, NULL, -1) == VIEW(0x100), "no class: the NVN view");
    texture(1, NVN_R32UI, 3, 0x200, 0xa0, 0x300, 0x400);   /* the NVN view made again over another range */
    int retired0 = g_nretired;
    VkBufferView f2 = tbuf_as(1, 0, NULL, NULL, VK_TBUF_FLOAT);
    CHECK(f2 && f2 != f1 && g_nmade == 3 && g_made[2].offset == 0x300 && g_nretired == retired0 + 1 && g_retired[retired0].bv == f1 && g_retired[retired0].buf == BUF(0xa0),
          "the range moved: the float view made again (made %d, retired %d)", g_nmade, g_nretired - retired0);
    texture(2, NVN_R32F, 5, 0x300, 0xb0, 0, 0x40);
    VkBufferView u2 = tbuf_as(2, 0, NULL, NULL, VK_TBUF_UINT);
    CHECK(u2 != VIEW(0x300) && g_made[g_nmade - 1].format == VK_FORMAT_R32_UINT, "uint over R32F: a R32_UINT view");
    CHECK(tbuf_as(2, 0, NULL, NULL, VK_TBUF_FLOAT) == VIEW(0x300), "float over R32F: the NVN view");
    texture(3, NVN_RGBA32UI, 6, 0x400, 0xc0, 0x40, 0x800);   /* even serial: found through nvn_hm_get */
    VkBufferView f3 = tbuf_as(3, 0, NULL, NULL, VK_TBUF_FLOAT);
    CHECK(f3 != VIEW(0x400) && g_made[g_nmade - 1].format == VK_FORMAT_R32G32B32A32_SFLOAT, "float over RGBA32UI: a RGBA32_SFLOAT view");
    int made = g_nmade; unsigned red = g_red;
    texture(4, NVN_R8UI, 7, 0x500, 0xd0, 0, 0x10);
    CHECK(tbuf_as(4, 0, NULL, NULL, VK_TBUF_SINT) == VIEW(0x500) && g_nmade == made && g_red == red + 1, "sint over R8UI: the NVN view, a red line (red %u)", g_red - red);
    CHECK(tbuf_as(4, 0, NULL, NULL, VK_TBUF_SINT) == VIEW(0x500) && g_red == red + 1, "the red line once a format and class");
    texture(5, NVN_RGB32UI, 1, 0x600, 0xe0, 0, 0xc0);
    CHECK(tbuf_as(5, 0, NULL, NULL, VK_TBUF_FLOAT) == VIEW(0x600) && g_nmade == made && g_red == red + 2, "RGB32_SFLOAT not a uniform texel buffer here: the NVN view, a red line");
    g_main_of[6] = VK_NULL_HANDLE; g_reg_ok[6] = 1; g_reg[6].d.format = NVN_R32UI; g_reg[6].serial = 3;
    CHECK(tbuf_as(6, 0, NULL, NULL, VK_TBUF_FLOAT) == VK_NULL_HANDLE, "no NVN view: none");
    texture(7, NVN_R32UI, 3, 0x700, 0xa0, 0x300, 0x400); g_tex[3].tbv = VIEW(0x200);   /* tbuf_by_id answered a view that is not the kept one */
    CHECK(tbuf_as(7, 0, NULL, NULL, VK_TBUF_FLOAT) == VIEW(0x700), "a view that is not the texture's kept one: as it is");
    /* storage texel buffers (vk_tbuf_bind_class: the descriptor, or a written binding): the NVN view; another class red once */
    texture(10, NVN_R32I, 13, 0xa00, 0xa8, 0, 0x100);   /* (a format no earlier case read as storage: the red lines are once a format, class and kind) */
    red = g_red; made = g_nmade;
    CHECK(tbuf_as(10, 0, NULL, NULL, VK_TBUF_STORAGE | VK_TBUF_FLOAT) == VIEW(0xa00) && g_nmade == made && g_red == red + 1, "storage, float over R32I: the NVN view, red (red %u)", g_red - red);
    CHECK(tbuf_as(10, 0, NULL, NULL, VK_TBUF_STORAGE | VK_TBUF_FLOAT) == VIEW(0xa00) && g_red == red + 1, "storage: the red line once");
    CHECK(tbuf_as(10, 0, NULL, NULL, VK_TBUF_STORAGE | VK_TBUF_SINT) == VIEW(0xa00) && g_red == red + 1, "storage of its own class: the NVN view, no red line");
    CHECK(tbuf_as(10, 1, NULL, NULL, VK_TBUF_UINT) == VIEW(0xa00) && g_nmade == made && g_red == red + 2, "written, uint over R32I: the NVN view, red");
    CHECK(tbuf_as(10, 0, NULL, NULL, VK_TBUF_FLOAT) != VIEW(0xa00) && g_nmade == made + 1 && g_made[g_nmade - 1].format == VK_FORMAT_R32_SFLOAT,
          "the same texture read-only through a uniform texel buffer: the class view");
    /* the probe found float views losing integer bits here (g_tbuf_fview 0, vk_tbuf_probe_init): a float declaration over
       32-bit integer channels keeps the NVN view (red once); the integer classes and float data as before */
    g_tbuf_fview = 0; red = g_red; made = g_nmade;
    texture(8, NVN_R32UI, 9, 0x800, 0xf0, 0, 0x100);
    CHECK(tbuf_as(8, 0, NULL, NULL, VK_TBUF_FLOAT) == VIEW(0x800) && g_nmade == made && g_red == red + 1, "fview 0, float over R32UI: the NVN view, red (red %u)", g_red - red);
    CHECK(tbuf_as(8, 0, NULL, NULL, VK_TBUF_FLOAT) == VIEW(0x800) && g_red == red + 1, "fview 0: the red line once");
    VkBufferView s8 = tbuf_as(8, 0, NULL, NULL, VK_TBUF_SINT);
    CHECK(s8 != VIEW(0x800) && g_nmade == made + 1 && g_made[g_nmade - 1].format == VK_FORMAT_R32_SINT, "fview 0, sint over R32UI: the class view");
    texture(11, NVN_RGBA32UI, 15, 0xb00, 0xf8, 0, 0x100);
    CHECK(tbuf_as(11, 0, NULL, NULL, VK_TBUF_FLOAT) == VIEW(0xb00) && g_nmade == made + 1, "fview 0, float over RGBA32UI: the NVN view");
    texture(9, NVN_R32F, 11, 0x900, 0xe8, 0, 0x100);
    CHECK(tbuf_as(9, 0, NULL, NULL, VK_TBUF_FLOAT) == VIEW(0x900), "fview 0, float over R32F: its own view");
    VkBufferView u9 = tbuf_as(9, 0, NULL, NULL, VK_TBUF_UINT);
    CHECK(u9 != VIEW(0x900) && g_made[g_nmade - 1].format == VK_FORMAT_R32_UINT, "fview 0, uint over R32F: the class view");
    g_tbuf_fview = 1;
    VkBufferView f8 = tbuf_as(8, 0, NULL, NULL, VK_TBUF_FLOAT);
    CHECK(f8 != VIEW(0x800) && g_made[g_nmade - 1].format == VK_FORMAT_R32_SFLOAT, "fview 1 again: the float view");
    item_end("T14.4", "tbuf_as: the declared class's view made once a range and class and kept, the NVN view otherwise (same class, writable or storage, no class, bits not kept, "
                      "format missing, the probe's verdict), red once");
}
static void t_classes(const char *spv) {
    item_begin();
    FILE *f = fopen(spv, "rb"); size_t nw = 0; uint32_t *w = NULL;
    if (f) { fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET); w = malloc((size_t)n); nw = fread(w, 1, (size_t)n, f) / 4; fclose(f); }
    CHECK(w && nw > 5, "no module %s", spv);
    vk_bind b[] = {
        {0, 1, 0, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 10, 0, 0, 16, -1, 0, 0},
        {1, 1, 0, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 10, 0, 1, 17, -1, 0, 0},
        {2, 1, 0, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 10, 0, 1, 18, -1, 0, 0},
        {3, 1, 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, 0, 0, 1, -1, 0, 0},
        {4, 1, 0, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 10, 1, 1, 2, -1, 0, 0},
        {5, 1, 0, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 10, 0, 1, 19, -1, 0, 0},
        {6, 1, 0, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 10, 0, 0, 23, -1, 0, 0},    /* the module's binding 6 is in set 2: kept */
        {7, 3, 0, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 10, 0, 0, 20, -1, 0, 0},
        {8, 1, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 0, 1, 1, 3, -1, 0, 0},
        {9, 1, 0, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 10, 1, 1, 4, -1, 0, 0},
        {10, 1, 0, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 10, 0, 0, 21, -1, 0, 0},
        {40, 1, 0, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 10, 0, 1, 22, -1, 0, 0},   /* not in the module: kept */
    };
    static const uint8_t want[] = {VK_TBUF_FLOAT, VK_TBUF_UINT, VK_TBUF_SINT, 0, VK_TBUF_UINT, VK_TBUF_SINT, 0, VK_TBUF_FLOAT, 1, VK_TBUF_SINT, VK_TBUF_FLOAT, 1};
    vk_shader sh = {(int)(sizeof b / sizeof b[0]), b};
    int n = w ? tbuf_classes(&sh, w, nw) : -1;
    CHECK(n == 8, "%d bindings classed, 8 expected", n);
    for (int i = 0; i < sh.nb; i++) CHECK(b[i].is_int == want[i], "binding %u: is_int %u, expected %u", b[i].binding, b[i].is_int, want[i]);
    vk_bind keep = b[1]; uint32_t bad[5] = {0x07230203u, 0, 0, 0, 0}; b[1].is_int = 1;
    CHECK(tbuf_classes(&sh, bad, 5) == 0 && b[1].is_int == keep.is_int, "a module with nothing to read: nothing changed");
    free(w);
    item_end("T14.5", "tbuf_classes: each texel buffer's is_int from the module (float 0, uint 1, sint 2), other bindings, set 2's and bindings outside the module untouched");
}
/* ---------- T14.7: vk_draw.c's sites ---------- */
static void t_sites(void) {
    item_begin();
    static const struct { int dtype, rw, is_int, kind, reg; } c[] = {
        {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 0, VK_TBUF_FLOAT, RB_TEX, 5}, {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 0, VK_TBUF_UINT, RB_TEX, 17},
        {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 0, VK_TBUF_SINT, RB_TEX, 127}, {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 0, VK_TBUF_FLOAT, RB_IMG, 3},
        {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 0, VK_TBUF_UINT, RB_IMG, 31}, {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 1, VK_TBUF_SINT, RB_IMG, 0},
        {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 1, VK_TBUF_FLOAT, RB_TEX, 2}};
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) for (int present = 0; present < 2; present++) {
        vk_bind b; memset(&b, 0, sizeof b);
        b.binding = 1; b.count = 1; b.dtype = (uint8_t)c[i].dtype; b.rw = (uint8_t)c[i].rw; b.is_int = (uint8_t)c[i].is_int; b.kind = (uint8_t)c[i].kind; b.reg = (int16_t)c[i].reg;
        int want = ((c[i].dtype == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER || c[i].rw) ? VK_TBUF_STORAGE : 0) | c[i].is_int;
        uint64_t handle = present ? 0x00100123u : 0;   /* the texture id in the low 20 bits */
        memset(&S, 0, sizeof S);
        if (c[i].kind == RB_IMG) S.img[1][c[i].reg] = handle; else S.tex[1][c[i].reg] = handle;
        /* the recorder's packet */
        rec_desc rd; memset(&rd, 0, sizeof rd); g_ncall = 0;
        site_record(&b, handle, &rd);
        if (present) CHECK(g_ncall == 1 && !strcmp(g_call[0].fn, "record_as") && g_call[0].tid == 0x123 && g_call[0].writable == c[i].rw && g_call[0].cls == want && rd.t == (VkBufferView)(uintptr_t)(0x7000 + 0x123),
                           "case %zu, recorder: %s tid %#x writable %d class %d (expected record_as class %d)", i, g_ncall ? g_call[0].fn : "no call", g_ncall ? g_call[0].tid : 0, g_ncall ? g_call[0].writable : -1, g_ncall ? g_call[0].cls : -1, want);
        else CHECK(g_ncall == 1 && !strcmp(g_call[0].fn, "dummy_as") && g_call[0].cls == want, "case %zu, recorder, empty: %s class %d (expected dummy_as %d)", i, g_ncall ? g_call[0].fn : "no call", g_ncall ? g_call[0].cls : -1, want);
        /* the walker's own descriptors */
        walk_desc wd; memset(&wd, 0, sizeof wd); g_ncall = 0;
        site_walk(&b, 1, &wd);
        if (present) CHECK(g_ncall == 1 && !strcmp(g_call[0].fn, "walk_as") && g_call[0].tid == 0x123 && g_call[0].writable == c[i].rw && g_call[0].cls == want && wd.t,
                           "case %zu, walker: %s class %d (expected walk_as class %d)", i, g_ncall ? g_call[0].fn : "no call", g_ncall ? g_call[0].cls : -1, want);
        else CHECK(g_ncall == 1 && !strcmp(g_call[0].fn, "dummy_as") && g_call[0].cls == want && wd.t, "case %zu, walker, empty: %s class %d (expected dummy_as %d)", i, g_ncall ? g_call[0].fn : "no call", g_ncall ? g_call[0].cls : -1, want);
        /* the empty-slot fallback of the push / template path */
        fill_desc fd; memset(&fd, 0, sizeof fd); g_ncall = 0;
        site_fill(&b, &fd);
        CHECK(g_ncall == 1 && !strcmp(g_call[0].fn, "dummy_as") && g_call[0].cls == want && fd.t, "case %zu, fill: %s class %d (expected dummy_as %d)", i, g_ncall ? g_call[0].fn : "no call", g_ncall ? g_call[0].cls : -1, want);
        fd.t = VIEW(0x55); g_ncall = 0; site_fill(&b, &fd);
        CHECK(!g_ncall && fd.t == VIEW(0x55), "case %zu, fill: a filled slot left as it is", i);
    }
    item_end("T14.7", "vk_draw.c's three texel buffer sites ask for vk_tbuf_bind_class (the declared class, storage descriptors and written bindings flagged) through the class forms");
}
int main(int argc, char **argv) {
    t_as();
    t_sites();
    if (argc > 1) t_classes(argv[1]); else item_skip("T14.5", "tbuf_classes", "argv: t_tbuf_scan.spv");
    return finish();
}
