/* T14 (SW5 P1b, docs/DESIGN-SW5.md 5.14): a buffer texture's view format by the class the shader declares
   (overlay android/gfx/vk_tbuf_fmt.h). argv: the SPIR-V of t_tbuf_scan.comp, then (lavapipe) the six of t_tbuf_read.comp
   (float, uint, sint; one channel, then four).
     T14.1 vk_spirv_texel_classes on t_tbuf_scan.comp: samplerBuffer float, usamplerBuffer uint, isamplerBuffer sint, the
           storage forms (uimageBuffer, iimageBuffer), the separate ones (itextureBuffer, textureBuffer), an array of them;
           a sampler2D, a storage buffer and a texel buffer of set 2 left alone; unreadable modules refused (no magic,
           an instruction of no words or past the end, a bound past 2^22), each truncation of the module read safely;
     T14.2 vk_tbuf_view_format / vk_tbuf_format_class: 32-bit channels take the declared class (the same bits), a format
           of the declared class stays, narrower channels stay and are not exact;
     T14.3 (lavapipe) uint, sint and float declarations each read a buffer of words (negative integers, -0.0, a NaN with
           a payload, a denormal, ~0) through the view vk_tbuf_view_format picks for the class vk_spirv_texel_classes
           finds in that module, over R32 / RGBA32 UINT, SINT and SFLOAT buffer textures: every word comes back as its
           bits, with no validation error. Built with -DTBUF_NVN_VIEW (a reverse control): the NVN format's view
           instead, which must fail;
     T14.2b (no GPU) vk_tbuf_bind_class (storage descriptors and written bindings flagged); the probe's words (denormals,
           NaN payloads, ~0, -0.0); vk_tbuf_probe_judge against a simulated device that flushes denormals and one that
           makes NaNs canonical; vk_tbuf_fview_pick's table (TOTK_OHOS_TBUF_FVIEW included);
     T14.6 (lavapipe) vk_tbuf_probe.h's probe through the float views (every word back, no validation error) and through
           the NVN format's integer views (every word back here; the validation layer reports the class mismatch), and
           vk_res.c's vk_tbuf_probe_init lifted as it is (run_p1b.py: tbuf_probe_lifted.inc) on this device: the float
           view kept; over a simulated device whose float reads flush denormals and make NaNs canonical, the integer
           view, a red line; TOTK_OHOS_TBUF_FVIEW=1 over that device, the float view. */
#include <vulkan/vulkan.h>
#include "vk_tbuf_fmt.h"
#include "vk_tbuf_probe.h"
#include "selftest.h"

static uint32_t *read_words(const char *path, size_t *nw) {
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint32_t *w = malloc((size_t)n + 4); size_t got = fread(w, 1, (size_t)n, f); fclose(f);
    *nw = got / 4; return w;
}
/* ---------- T14.1 ---------- */
static void t_scan(const char *path) {
    item_begin();
    size_t nw = 0; uint32_t *w = read_words(path, &nw);
    CHECK(w && nw > 5, "no module at %s", path);
    if (!w) { item_end("T14.1", "vk_spirv_texel_classes"); return; }
    uint8_t c[16]; memset(c, 0, sizeof c);
    int n = vk_spirv_texel_classes(w, nw, c, 16);
    static const uint8_t want[16] = {1 + VK_TBUF_FLOAT, 1 + VK_TBUF_UINT, 1 + VK_TBUF_SINT, 0, 1 + VK_TBUF_UINT, 1 + VK_TBUF_SINT, 0, 1 + VK_TBUF_FLOAT, 0, 1 + VK_TBUF_SINT, 1 + VK_TBUF_FLOAT};
    CHECK(n == 8, "%d texel buffers classed, 8 expected", n);
    for (int b = 0; b < 16; b++) CHECK(c[b] == want[b], "binding %d: %d, expected %d", b, c[b], want[b]);
    uint8_t s[4]; memset(s, 0, sizeof s);
    CHECK(vk_spirv_texel_classes(w, nw, s, 4) == 3 && s[0] == 1 && s[1] == 2 && s[2] == 3 && s[3] == 0, "nout 4: only bindings below it");
    uint32_t keep = w[0]; w[0] = 0x12345678; memset(c, 0, sizeof c);
    CHECK(vk_spirv_texel_classes(w, nw, c, 16) == -1 && !c[0], "no magic: refused"); w[0] = keep;
    keep = w[3]; w[3] = 1u << 23; CHECK(vk_spirv_texel_classes(w, nw, c, 16) == -1, "bound past 2^22: refused"); w[3] = keep;
    keep = w[5]; w[5] &= 0xffff; CHECK(vk_spirv_texel_classes(w, nw, c, 16) == -1, "an instruction of no words: refused"); w[5] = keep;
    CHECK(vk_spirv_texel_classes(NULL, 0, c, 16) == -1 && vk_spirv_texel_classes(w, 4, c, 16) == -1, "no module / header only: refused");
    int crashes = 0;   /* every prefix of the module: read within it (AddressSanitizer), refused or partial */
    for (size_t k = 5; k < nw; k++) { uint8_t t[16]; memset(t, 0, sizeof t); uint32_t *cp = malloc(k * 4); memcpy(cp, w, k * 4); int r = vk_spirv_texel_classes(cp, k, t, 16); free(cp); crashes += r < -1; }
    CHECK(!crashes, "prefixes");
    for (int k = 0; k < 2000; k++) {   /* random corruptions of one word: no crash, no out-of-range binding written */
        uint32_t *cp = malloc(nw * 4); memcpy(cp, w, nw * 4); cp[5 + rnd_below((uint32_t)nw - 5)] = (uint32_t)rnd();
        uint8_t t[17]; memset(t, 0xee, sizeof t); memset(t, 0, 16);
        (void)vk_spirv_texel_classes(cp, nw, t, 16); free(cp);
        CHECK(t[16] == 0xee, "corruption %d wrote past nout", k);
        for (int b = 0; b < 16; b++) CHECK(t[b] <= 3, "corruption %d: class %d", k, t[b]);
    }
    free(w);
    item_end("T14.1", "vk_spirv_texel_classes: sampled, storage, separate and arrayed texel buffers classed float / uint / sint; other bindings and set 2 left; unreadable modules refused");
}
/* ---------- T14.2 ---------- */
static void t_formats(void) {
    item_begin();
    static const struct { VkFormat f; int cls; VkFormat out; int exact; } c[] = {
        {VK_FORMAT_R32_UINT, VK_TBUF_FLOAT, VK_FORMAT_R32_SFLOAT, 1},   /* KTGL's lists read as float (AoC: as_type<int>) */
        {VK_FORMAT_R32_UINT, VK_TBUF_UINT, VK_FORMAT_R32_UINT, 1},
        {VK_FORMAT_R32_UINT, VK_TBUF_SINT, VK_FORMAT_R32_SINT, 1},
        {VK_FORMAT_R32_SINT, VK_TBUF_UINT, VK_FORMAT_R32_UINT, 1},
        {VK_FORMAT_R32_SFLOAT, VK_TBUF_UINT, VK_FORMAT_R32_UINT, 1},
        {VK_FORMAT_R32_SFLOAT, VK_TBUF_SINT, VK_FORMAT_R32_SINT, 1},
        {VK_FORMAT_R32_SFLOAT, VK_TBUF_FLOAT, VK_FORMAT_R32_SFLOAT, 1},
        {VK_FORMAT_R32G32_UINT, VK_TBUF_FLOAT, VK_FORMAT_R32G32_SFLOAT, 1},
        {VK_FORMAT_R32G32B32_SINT, VK_TBUF_FLOAT, VK_FORMAT_R32G32B32_SFLOAT, 1},
        {VK_FORMAT_R32G32B32A32_UINT, VK_TBUF_FLOAT, VK_FORMAT_R32G32B32A32_SFLOAT, 1},
        {VK_FORMAT_R32G32B32A32_SFLOAT, VK_TBUF_SINT, VK_FORMAT_R32G32B32A32_SINT, 1},
        {VK_FORMAT_R8_UINT, VK_TBUF_SINT, VK_FORMAT_R8_UINT, 0},          /* narrower channels: extension differs */
        {VK_FORMAT_R16_UINT, VK_TBUF_FLOAT, VK_FORMAT_R16_UINT, 0},
        {VK_FORMAT_R16G16B16A16_SFLOAT, VK_TBUF_UINT, VK_FORMAT_R16G16B16A16_SFLOAT, 0},
        {VK_FORMAT_R8G8B8A8_UNORM, VK_TBUF_UINT, VK_FORMAT_R8G8B8A8_UNORM, 0},
        {VK_FORMAT_R8G8B8A8_UNORM, VK_TBUF_FLOAT, VK_FORMAT_R8G8B8A8_UNORM, 1},
        {VK_FORMAT_A2B10G10R10_UINT_PACK32, VK_TBUF_FLOAT, VK_FORMAT_A2B10G10R10_UINT_PACK32, 0},
        {VK_FORMAT_B10G11R11_UFLOAT_PACK32, VK_TBUF_FLOAT, VK_FORMAT_B10G11R11_UFLOAT_PACK32, 1},
        {VK_FORMAT_R16_SINT, VK_TBUF_SINT, VK_FORMAT_R16_SINT, 1},
        {VK_FORMAT_R32_UINT, -1, VK_FORMAT_R32_UINT, 0},                   /* no class: the format, not exact */
        {VK_FORMAT_R32_UINT, 3, VK_FORMAT_R32_UINT, 0},
    };
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        int exact = -7; VkFormat out = vk_tbuf_view_format(c[i].f, c[i].cls, &exact);
        CHECK(out == c[i].out && exact == c[i].exact, "case %zu: format %d class %d -> %d exact %d, expected %d exact %d", i, (int)c[i].f, c[i].cls, (int)out, exact, (int)c[i].out, c[i].exact);
        CHECK(vk_tbuf_view_format(c[i].f, c[i].cls, NULL) == c[i].out, "case %zu: NULL exact", i);
        if (c[i].exact && c[i].cls >= 0 && c[i].cls <= 2) CHECK(vk_tbuf_format_class(out) == c[i].cls, "case %zu: the view's class %d", i, vk_tbuf_format_class(out));
    }
    CHECK(vk_tbuf_format_class(VK_FORMAT_R32_UINT) == VK_TBUF_UINT && vk_tbuf_format_class(VK_FORMAT_R8G8B8A8_SINT) == VK_TBUF_SINT &&
          vk_tbuf_format_class(VK_FORMAT_R16_SNORM) == VK_TBUF_FLOAT && vk_tbuf_format_class(VK_FORMAT_A2B10G10R10_UINT_PACK32) == VK_TBUF_UINT, "classes");
    item_end("T14.2", "vk_tbuf_view_format: 32-bit channels switched to the declared class (bits kept), the same class kept, narrower channels kept and not exact");
}
/* a device whose float reads flush denormals to zero (keeping the sign) and / or make NaNs canonical */
static uint32_t simulate(uint32_t w, int ftz, int nan) {
    uint32_t e = w >> 23 & 0xff, m = w & 0x7fffff;
    if (ftz && !e && m) return w & 0x80000000u;
    if (nan && e == 0xff && m) return 0x7fc00000u;
    return w;
}
/* ---------- T14.2b ---------- */
static void t_probe_logic(void) {
    item_begin();
    static const struct { int sd, rw, is_int, want; } bc[] = {{0, 0, VK_TBUF_FLOAT, 0}, {0, 0, VK_TBUF_UINT, 1}, {0, 0, VK_TBUF_SINT, 2}, {1, 0, VK_TBUF_FLOAT, 4},
                                                                {1, 0, VK_TBUF_UINT, 5}, {0, 1, VK_TBUF_SINT, 6}, {1, 1, VK_TBUF_UINT, 5}};
    for (size_t i = 0; i < sizeof bc / sizeof bc[0]; i++)
        CHECK(vk_tbuf_bind_class(bc[i].sd, bc[i].rw, bc[i].is_int) == bc[i].want, "vk_tbuf_bind_class(%d, %d, %d) = %d, expected %d", bc[i].sd, bc[i].rw, bc[i].is_int, vk_tbuf_bind_class(bc[i].sd, bc[i].rw, bc[i].is_int), bc[i].want);
    uint32_t w[2 * VK_TBUF_PROBE_N]; int denormals = 0, nans = 0, ones = 0, payload = 0, negzero = 0, halves = 1;
    for (uint32_t i = 0; i < 2 * VK_TBUF_PROBE_N; i++) {
        w[i] = vk_tbuf_probe_word(i);
        uint32_t e = w[i] >> 23 & 0xff, m = w[i] & 0x7fffff;
        denormals += !e && m; nans += e == 0xff && m; ones += w[i] == 0xffffffffu; payload += w[i] == 0x7fc00001u; negzero += w[i] == 0x80000000u;
    }
    for (uint32_t i = 0; i < 32; i++) { int found = 0; for (uint32_t k = 32; k < VK_TBUF_PROBE_N; k++) found |= vk_tbuf_probe_word(k) == vk_tbuf_probe_word(i); halves &= found; }
    CHECK(denormals >= 16 && nans >= 8 && ones && payload && negzero, "the probe's words: %d denormals, %d NaNs, ~0 %d, 0x7fc00001 %d, -0.0 %d", denormals, nans, ones, payload, negzero);
    CHECK(halves && vk_tbuf_probe_word(5 + VK_TBUF_PROBE_N) == vk_tbuf_probe_word(5), "each word in both halves of the buffer, and the four-channel half of the result the same words");
    uint32_t first = 0;
    CHECK(vk_tbuf_probe_judge(w, &first) == 0 && first == 2 * VK_TBUF_PROBE_N, "every word back: %u changed", vk_tbuf_probe_judge(w, NULL));
    uint32_t g[2 * VK_TBUF_PROBE_N], first_dn = UINT32_MAX, first_nan = UINT32_MAX;
    for (uint32_t i = 0; i < 2 * VK_TBUF_PROBE_N; i++) {
        uint32_t e = w[i] >> 23 & 0xff, m = w[i] & 0x7fffff;
        if (!e && m && first_dn == UINT32_MAX) first_dn = i;
        if (e == 0xff && m && w[i] != 0x7fc00000u && first_nan == UINT32_MAX) first_nan = i;
    }
    for (uint32_t i = 0; i < 2 * VK_TBUF_PROBE_N; i++) g[i] = simulate(w[i], 1, 0);
    uint32_t bad = vk_tbuf_probe_judge(g, &first);
    CHECK(bad == (uint32_t)denormals && first == first_dn, "a device that flushes denormals: %u changed (first %u), %d denormals (first %u)", bad, first, denormals, first_dn);
    for (uint32_t i = 0; i < 2 * VK_TBUF_PROBE_N; i++) g[i] = simulate(w[i], 0, 1);
    bad = vk_tbuf_probe_judge(g, &first);
    CHECK(bad > 0 && first == first_nan, "a device that makes NaNs canonical: %u changed (first %u, expected %u)", bad, first, first_nan);
    memcpy(g, w, sizeof g); g[100] ^= 1;
    CHECK(vk_tbuf_probe_judge(g, &first) == 1 && first == 100, "one bit of word 100: found");
    static const struct { long cls_bad, nvn_bad; const char *env; int want; } pk[] = {
        {0, 0, NULL, 1}, {0, 5, NULL, 1}, {-1, -1, NULL, 1}, {-1, 0, NULL, 1}, {5, 0, NULL, 0}, {5, 3, NULL, 1}, {5, -1, NULL, 1},
        {5, 0, "1", 1}, {0, 0, "0", 0}, {5, 0, "", 0}, {0, 0, "", 1}};
    for (size_t i = 0; i < sizeof pk / sizeof pk[0]; i++)
        CHECK(vk_tbuf_fview_pick(pk[i].cls_bad, pk[i].nvn_bad, pk[i].env) == pk[i].want, "vk_tbuf_fview_pick(%ld, %ld, %s) = %d, expected %d", pk[i].cls_bad, pk[i].nvn_bad,
              pk[i].env ? pk[i].env : "NULL", vk_tbuf_fview_pick(pk[i].cls_bad, pk[i].nvn_bad, pk[i].env), pk[i].want);
    item_end("T14.2b", "vk_tbuf_bind_class; the probe's words (denormals, NaN payloads, ~0, -0.0); the judge against flushing and NaN-canonical devices; vk_tbuf_fview_pick");
}

#ifndef TBUF_NO_GPU
/* ---------- T14.3: lavapipe ---------- */
static VkInstance inst; static VkPhysicalDevice pd; static VkDevice dev; static VkQueue queue; static uint32_t qfam; static VkPhysicalDeviceMemoryProperties memp;
static VkCommandPool cpool; static VkDescriptorPool dpool; static unsigned g_vk_errors; static int g_validation;
typedef struct { VkBuffer b; VkDeviceMemory m; void *p; VkDeviceSize size; } buf_t;
static uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < memp.memoryTypeCount; i++) if ((bits >> i & 1) && (memp.memoryTypes[i].propertyFlags & want) == want) return i;
    return UINT32_MAX;
}
static int mkbuf(buf_t *o, VkDeviceSize size, VkBufferUsageFlags use) {
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = use};
    if (vkCreateBuffer(dev, &bi, NULL, &o->b)) return 0;
    VkMemoryRequirements r; vkGetBufferMemoryRequirements(dev, o->b, &r);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = mem_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(dev, &ai, NULL, &o->m) || vkBindBufferMemory(dev, o->b, o->m, 0) || vkMapMemory(dev, o->m, 0, size, 0, &o->p)) return 0;
    o->size = size; memset(o->p, 0, size); return 1;
}
static VKAPI_ATTR VkBool32 VKAPI_CALL on_message(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT type, const VkDebugUtilsMessengerCallbackDataEXT *d, void *user) {
    (void)type; (void)user;
    if (sev & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) { g_vk_errors++; if (g_vk_errors <= 6) fprintf(stderr, "    validation: %.400s\n", d->pMessage); }
    return VK_FALSE;
}
static const char *setup(void) {
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    uint32_t nl = 0; vkEnumerateInstanceLayerProperties(&nl, NULL);
    VkLayerProperties *lp = calloc(nl ? nl : 1, sizeof *lp); vkEnumerateInstanceLayerProperties(&nl, lp);
    for (uint32_t i = 0; i < nl; i++) if (!strcmp(lp[i].layerName, "VK_LAYER_KHRONOS_validation")) g_validation = 1;
    free(lp);
    static const char *layer = "VK_LAYER_KHRONOS_validation", *ext = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    VkDebugUtilsMessengerCreateInfoEXT mci = {VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT, .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
        .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, .pfnUserCallback = on_message};
    if (g_validation) { ici.pNext = &mci; ici.enabledLayerCount = 1; ici.ppEnabledLayerNames = &layer; ici.enabledExtensionCount = 1; ici.ppEnabledExtensionNames = &ext; }
    if (vkCreateInstance(&ici, NULL, &inst)) return "no Vulkan instance";
    if (g_validation) { PFN_vkCreateDebugUtilsMessengerEXT make = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(inst, "vkCreateDebugUtilsMessengerEXT");
                        static VkDebugUtilsMessengerEXT m; if (!make || make(inst, &mci, NULL, &m)) g_validation = 0; }
    printf("  Khronos validation: %s\n", g_validation ? "on (an error fails the item)" : "not in this container");
    uint32_t n = 8; VkPhysicalDevice pds[8]; if (vkEnumeratePhysicalDevices(inst, &n, pds) || !n) return "no Vulkan device";
    pd = pds[0];
    uint32_t nq = 8; VkQueueFamilyProperties qf[8]; vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qf);
    qfam = UINT32_MAX; for (uint32_t i = 0; i < nq; i++) if (qf[i].queueFlags & VK_QUEUE_COMPUTE_BIT) { qfam = i; break; }
    if (qfam == UINT32_MAX) return "no compute queue";
    float prio = 1; VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qfam, .queueCount = 1, .pQueuePriorities = &prio};
    VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f13};
    vkGetPhysicalDeviceFeatures2(pd, &f2);
    if (!f13.synchronization2) return "no synchronization2 (vk_tbuf_probe.h records with it, as the backend does)";
    VkPhysicalDeviceVulkan13Features e13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, .synchronization2 = 1};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &e13, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci};
    if (vkCreateDevice(pd, &dci, NULL, &dev)) return "vkCreateDevice failed";
    vkGetDeviceQueue(dev, qfam, 0, &queue); vkGetPhysicalDeviceMemoryProperties(pd, &memp);
    VkCommandPoolCreateInfo cpi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = qfam};
    if (vkCreateCommandPool(dev, &cpi, NULL, &cpool)) return "no command pool";
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 64}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 64}};
    VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT, .maxSets = 64, .poolSizeCount = 2, .pPoolSizes = ps};
    if (vkCreateDescriptorPool(dev, &dpi, NULL, &dpool)) return "no descriptor pool";
    return NULL;
}
enum { TEXELS = 64 };
static const uint32_t WORDS[16] = {0x00000000u, 0x00000001u /* denormal */, 0x80000000u /* -0.0, INT_MIN */, 0xffffffffu /* -1, NaN */, 0x7fc00001u /* NaN payload */,
                                   0x3f800000u /* 1.0 */, 0xbf800000u, 0x7f800000u /* inf */, 0x00800000u, 0x12345678u, 0xdeadbeefu, 0x7fffffffu,
                                   0xfffffffeu, 0x00000100u, 0x80000001u, 0x4b000000u};
/* one read: the module (class from its SPIR-V), the buffer texture's NVN format f, channels 1 or 4 */
static void read_case(const char *spv, VkFormat f, int channels, const char *what) {
    size_t nw = 0; uint32_t *w = read_words(spv, &nw);
    CHECK(w, "%s: no module %s", what, spv); if (!w) return;
    uint8_t cls[2] = {0, 0}; int found = vk_spirv_texel_classes(w, nw, cls, 2);
    CHECK(found == 1 && cls[0], "%s: the module's texel buffer not classed (%d)", what, found);
    int c = cls[0] ? cls[0] - 1 : -1, exact = 0;
#ifdef TBUF_NVN_VIEW
    VkFormat vf = f; exact = 1;   /* reverse control: the NVN format's view, as before */
#else
    VkFormat vf = vk_tbuf_view_format(f, c, &exact);
#endif
    CHECK(exact, "%s: no exact view (format %d, class %d)", what, (int)f, c);
    buf_t src, out;
    CHECK(mkbuf(&src, TEXELS * 16, VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT) && mkbuf(&out, TEXELS * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT), "%s: buffers", what);
    uint32_t *s = src.p; for (int i = 0; i < TEXELS * channels; i++) s[i] = WORDS[(i * 7 + i / 16) % 16] ^ (i >= 16 ? (uint32_t)i << 24 & 0x0f000000u : 0);
    memset(out.p, 0xcd, out.size);
    VkBufferViewCreateInfo vci = {VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO, .buffer = src.b, .format = vf, .range = (VkDeviceSize)TEXELS * 4 * channels};
    VkBufferView view; CHECK(!vkCreateBufferView(dev, &vci, NULL, &view), "%s: view of format %d", what, (int)vf);
    VkShaderModuleCreateInfo si = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = nw * 4, .pCode = w}; VkShaderModule sm; CHECK(!vkCreateShaderModule(dev, &si, NULL, &sm), "%s: module", what);
    VkDescriptorSetLayoutBinding lb[2] = {{0, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = lb}; VkDescriptorSetLayout dsl; vkCreateDescriptorSetLayout(dev, &li, NULL, &dsl);
    VkPushConstantRange pcr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 4};
    VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pcr}; VkPipelineLayout pl; vkCreatePipelineLayout(dev, &pli, NULL, &pl);
    VkComputePipelineCreateInfo pci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = sm, .pName = "main"}, .layout = pl};
    VkPipeline pipe; CHECK(!vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &pci, NULL, &pipe), "%s: pipeline", what);
    VkDescriptorSetAllocateInfo dai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dpool, .descriptorSetCount = 1, .pSetLayouts = &dsl}; VkDescriptorSet ds; vkAllocateDescriptorSets(dev, &dai, &ds);
    VkDescriptorBufferInfo ob = {out.b, 0, out.size};
    VkWriteDescriptorSet wr[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, .pTexelBufferView = &view},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &ob}};
    vkUpdateDescriptorSets(dev, 2, wr, 0, NULL);
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cpool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1}; VkCommandBuffer cb; vkAllocateCommandBuffers(dev, &cai, &cb);
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT}; vkBeginCommandBuffer(cb, &bi);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe); vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, NULL);
    uint32_t n = TEXELS; vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &n); vkCmdDispatch(cb, 1, 1, 1);
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    vkEndCommandBuffer(cb);
    VkSubmitInfo sub = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
    CHECK(!vkQueueSubmit(queue, 1, &sub, VK_NULL_HANDLE) && !vkQueueWaitIdle(queue), "%s: submission", what);
    const uint32_t *o = out.p; int bad = 0;
    for (int i = 0; i < TEXELS * channels; i++) if (o[i] != s[i]) { if (bad++ < 3) CHECK(0, "%s: word %d came back %#010x, stored %#010x (view format %d)", what, i, o[i], s[i], (int)vf); }
    CHECK(!g_vk_errors, "%s: %u validation errors", what, g_vk_errors); g_vk_errors = 0;
    vkFreeCommandBuffers(dev, cpool, 1, &cb); vkFreeDescriptorSets(dev, dpool, 1, &ds);
    vkDestroyPipeline(dev, pipe, NULL); vkDestroyPipelineLayout(dev, pl, NULL); vkDestroyDescriptorSetLayout(dev, dsl, NULL); vkDestroyShaderModule(dev, sm, NULL);
    vkDestroyBufferView(dev, view, NULL); vkDestroyBuffer(dev, src.b, NULL); vkFreeMemory(dev, src.m, NULL); vkDestroyBuffer(dev, out.b, NULL); vkFreeMemory(dev, out.m, NULL);
    free(w);
}
/* ---------- T14.6 ---------- */
static int g_tbuf_fview = -7; static unsigned g_logs, g_red; static int g_flush;
#define LOGV(...) do { char l_[600]; snprintf(l_, sizeof l_, __VA_ARGS__); g_logs++; if (strstr(l_, "【红】")) g_red++; if (getenv("TB_VERBOSE")) printf("    log: %s\n", l_); } while (0)
static struct { VkDevice dev; VkQueue queue; uint32_t qfam; VkPhysicalDeviceMemoryProperties mp; } V;
/* the probe as it runs, over a simulated device when g_flush: its float reads flush denormals and make NaNs canonical */
static const char *t_probe_run(VkDevice d, VkQueue q, uint32_t f, const VkPhysicalDeviceMemoryProperties *mp, VkFormat r1, VkFormat r4, uint32_t out[2 * VK_TBUF_PROBE_N]) {
    const char *why = vk_tbuf_probe_run(d, q, f, mp, r1, r4, out);
    if (!why && g_flush && vk_tbuf_format_class(r1) == VK_TBUF_FLOAT) for (uint32_t i = 0; i < 2 * VK_TBUF_PROBE_N; i++) out[i] = simulate(out[i], 1, 1);
    return why;
}
#define vk_tbuf_probe_run t_probe_run
#include "tbuf_probe_lifted.inc"
#undef vk_tbuf_probe_run
static void t_probe(void) {
    item_begin();
    uint32_t got[2 * VK_TBUF_PROBE_N], first = 0;
    g_vk_errors = 0;
    const char *why = vk_tbuf_probe_run(dev, queue, qfam, &memp, VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT, got);
    CHECK(!why, "the probe through the float views did not run: %s", why ? why : "");
    uint32_t bad = why ? 0 : vk_tbuf_probe_judge(got, &first);
    CHECK(!why && !bad, "the float views: %u words changed (first %u: %#x came back %#x)", bad, first, vk_tbuf_probe_word(first), first < 2 * VK_TBUF_PROBE_N ? got[first] : 0);
    CHECK(!g_vk_errors, "the float views: %u validation errors", g_vk_errors);
    g_vk_errors = 0;
    why = vk_tbuf_probe_run(dev, queue, qfam, &memp, VK_FORMAT_R32_UINT, VK_FORMAT_R32G32B32A32_UINT, got);
    CHECK(!why && !vk_tbuf_probe_judge(got, NULL), "the integer views: %s, %u words changed", why ? why : "ran", why ? 0 : vk_tbuf_probe_judge(got, NULL));
    CHECK(!g_validation || g_vk_errors, "the integer views under a float declaration: the validation layer did not report the class mismatch (%u)", g_vk_errors);
    printf("  the integer views under a float declaration: %u validation errors (the class mismatch, expected)\n", g_vk_errors);
    V.dev = dev; V.queue = queue; V.qfam = qfam; V.mp = memp;
    unsetenv("TOTK_OHOS_TBUF_FVIEW");
    g_flush = 0; g_red = 0; g_tbuf_fview = -7; vk_tbuf_probe_init();
    CHECK(g_tbuf_fview == 1 && !g_red, "vk_tbuf_probe_init on lavapipe: g_tbuf_fview %d, red %u", g_tbuf_fview, g_red);
    g_flush = 1; g_red = 0; g_tbuf_fview = -7; vk_tbuf_probe_init();
    CHECK(g_tbuf_fview == 0 && g_red >= 1, "vk_tbuf_probe_init over a flushing device: g_tbuf_fview %d (the integer view expected), red %u", g_tbuf_fview, g_red);
    setenv("TOTK_OHOS_TBUF_FVIEW", "1", 1); g_red = 0; g_tbuf_fview = -7; vk_tbuf_probe_init();
    CHECK(g_tbuf_fview == 1 && g_red >= 1, "TOTK_OHOS_TBUF_FVIEW=1 over a flushing device: g_tbuf_fview %d, red %u (the float view, which loses bits)", g_tbuf_fview, g_red);
    unsetenv("TOTK_OHOS_TBUF_FVIEW"); g_flush = 0; g_vk_errors = 0;
    item_end("T14.6", "the probe (vk_tbuf_probe.h) on lavapipe through the float and the integer views, and vk_res.c's vk_tbuf_probe_init: the float view kept here, the integer view over a flushing device");
}
static void t_gpu(char **spv) {   /* spv: float, uint, sint (one channel), then float, uint, sint (four) */
    static const char *cname[3] = {"float", "uint", "sint"};
    static const VkFormat one[3] = {VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32_UINT, VK_FORMAT_R32_SINT};
    static const VkFormat four[3] = {VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R32G32B32A32_UINT, VK_FORMAT_R32G32B32A32_SINT};
    char what[96];
    for (int decl = 0; decl < 3; decl++) {
        item_begin();
        for (int nf = 0; nf < 3; nf++) {
            snprintf(what, sizeof what, "%s declaration over %s R32", cname[decl], cname[nf]); read_case(spv[decl], one[nf], 1, what);
            snprintf(what, sizeof what, "%s declaration over %s RGBA32", cname[decl], cname[nf]); read_case(spv[3 + decl], four[nf], 4, what);
        }
        char id[16]; snprintf(id, sizeof id, "T14.3%c", "fus"[decl]);
        snprintf(what, sizeof what, "a %s declaration reads R32 / RGBA32 UINT, SINT and SFLOAT buffer textures bit for bit (lavapipe)", cname[decl]);
        item_end(id, what);
    }
}
#endif

int main(int argc, char **argv) {
    if (argc < 2) { item_skip("T14.1", "vk_spirv_texel_classes", "argv: t_tbuf_scan.spv"); return finish(); }
    t_scan(argv[1]);
    t_formats();
    t_probe_logic();
#ifndef TBUF_NO_GPU
    if (argc < 8) { item_skip("T14.3", "lavapipe", "argv: six t_tbuf_read modules"); return finish(); }
    const char *why = setup();
    if (why) { item_skip("T14.3", "lavapipe", why); return finish(); }
    t_gpu(argv + 2);
    t_probe();
#endif
    return finish();
}
