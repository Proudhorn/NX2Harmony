/* Samurai Warriors 5's probe Q1: does this driver keep pipelines across starts (docs/DESIGN-SW5.md section 10 P4 Q1, 8.3
   "管线缓存", 8.4 item 1; docs/review/p0-platform.md section 7 and 12 P1; ohos/sw5_probe.h). Kirby's notes say Maleoon's
   pipeline cache data does not grow, so the stack's cache file is never saved and every start compiles cold (DESIGN-KSA
   :159); Mario Kart World's first run compiled more pipelines than later ones (OPT-PLAYBOOK:407). Which it is decides how
   the measurements of P5-P7 discount the first battle.

   An instance and device of its own (libvulkan looked up at run time, as the Z-A profile export does), not the game's:
   no game data. SW5_PROBE_Q1_N (50) graphics pipelines (dynamic rendering, RGBA8; ohos/shaders/sw5_probe_vs.vert and
   sw5_probe_fs.frag, whose specialization constants make every pipeline compile to code of its own, and whose salt, new
   for each session, makes them new to any cache the driver keeps on storage), each made alone and timed, with
   VkPipelineCreationFeedback (the driver's own "cache hit" and duration when it reports them).
   Two starts, and three sets of pipelines that share nothing (each its own salt): S1 is built without data, S2 with the
   data of its own cold build, S3 only once in the second start, so a cache the driver keeps in the process for one set
   cannot make a run of another set fast. Each start first builds SW5_PROBE_Q1_WARM (5) pipelines of a salt of its own
   (the compiler's first load, not counted). The first start (no q1-state.txt in the results folder) is phase a, q1a.json:
     cold                   S1 on a device with an empty VkPipelineCache: the data size after every 10 pipelines;
     cold_s2                S2 the same way; its cache data saved to q1-cache.bin (the data size after every 10 too);
     no_data_same_process   S1 again, a new device, an empty cache: fast here means a cache the driver keeps in the
                            process or on storage (phase b tells which);
     with_data_same_process S2 again, a new device, the cache made from q1-cache.bin;
   then q1-state.txt (the salts of S1 and S2). The next start is phase b, q1b.json, in a new process:
     no_data_new_process    S1, an empty cache: fast here means the driver keeps pipelines on storage itself;
     with_data_new_process  S2, the cache from q1-cache.bin: the driver's "cache hit" in its creation feedback, or fast
                            when the driver reports none, means the data is used (S1 above cannot have warmed S2; a
                            driver that keeps pipelines on storage would make it fast too, which the run before tells);
     cold_new_process       S3, new: the cold baseline of this process;
   and q1-state.txt becomes q1-state.done.txt. native-harmonyos/sw5/probe_sw5.ps1 deletes both files before phase a and
   starts the app twice; native-harmonyos/sw5/probe_sum_sw5.py reads the two files together. */
#if defined(TOTK_GAME_SW5)
#include "sw5_probe.h"
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "sw5_probe_vs_spv.h"
#include "sw5_probe_fs_spv.h"

typedef struct {
    PFN_vkGetInstanceProcAddr gipa;
    VkInstance inst; VkPhysicalDevice pd; VkDevice dev; uint32_t qfam;
    VkPhysicalDeviceProperties props; char driver_name[VK_MAX_DRIVER_NAME_SIZE], driver_info[VK_MAX_DRIVER_INFO_SIZE];
    int cache_control;
    PFN_vkDestroyInstance DestroyInstance; PFN_vkCreateDevice CreateDevice; PFN_vkGetDeviceProcAddr GetDeviceProcAddr;
    PFN_vkDestroyDevice DestroyDevice;
    PFN_vkCreateShaderModule CreateShaderModule; PFN_vkDestroyShaderModule DestroyShaderModule;
    PFN_vkCreatePipelineLayout CreatePipelineLayout; PFN_vkDestroyPipelineLayout DestroyPipelineLayout;
    PFN_vkCreatePipelineCache CreatePipelineCache; PFN_vkDestroyPipelineCache DestroyPipelineCache;
    PFN_vkGetPipelineCacheData GetPipelineCacheData;
    PFN_vkCreateGraphicsPipelines CreateGraphicsPipelines; PFN_vkDestroyPipeline DestroyPipeline;
    VkShaderModule vs, fs; VkPipelineLayout layout;
    char why[256];
} q1_vk;

enum { Q1_SIZES = 128 };
enum { Q1_S1, Q1_S2, Q1_S3, Q1_WARM, Q1_SETS };   /* the sets of pipelines, each its own salt */
typedef struct {
    const char *label, *set; uint32_t salt; size_t initial_bytes; int n, made; VkResult first_error;
    uint64_t *ns, *fb_ns; int fb_valid, fb_hits, fb_n;
    int size_at[Q1_SIZES]; uint64_t size_bytes[Q1_SIZES]; int nsizes;
    double total_ms; uint64_t end_bytes;
} q1_run;

static int q1_instance(q1_vk *v) {
    static const char *libs[] = {"libvulkan.so", "libvulkan.so.1"};
    for (unsigned i = 0; i < 2 && !v->gipa; i++) {
        void *h = dlopen(libs[i], RTLD_NOW | RTLD_LOCAL);
        if (h) v->gipa = (PFN_vkGetInstanceProcAddr)dlsym(h, "vkGetInstanceProcAddr");
    }
    if (!v->gipa) { snprintf(v->why, sizeof v->why, "no libvulkan / vkGetInstanceProcAddr"); return -1; }
    PFN_vkCreateInstance CreateInstance = (PFN_vkCreateInstance)v->gipa(NULL, "vkCreateInstance");
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "sw5-probe-q1", .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    VkResult r = CreateInstance ? CreateInstance(&ici, NULL, &v->inst) : VK_ERROR_INITIALIZATION_FAILED;
    if (r) { snprintf(v->why, sizeof v->why, "vkCreateInstance %d", (int)r); return -1; }
#define IL(n) PFN_vk##n n = (PFN_vk##n)v->gipa(v->inst, "vk" #n)
    IL(EnumeratePhysicalDevices); IL(GetPhysicalDeviceProperties2); IL(GetPhysicalDeviceQueueFamilyProperties); IL(GetPhysicalDeviceFeatures2);
#undef IL
    v->DestroyInstance = (PFN_vkDestroyInstance)v->gipa(v->inst, "vkDestroyInstance");
    v->CreateDevice = (PFN_vkCreateDevice)v->gipa(v->inst, "vkCreateDevice");
    v->GetDeviceProcAddr = (PFN_vkGetDeviceProcAddr)v->gipa(v->inst, "vkGetDeviceProcAddr");
    uint32_t n = 1; r = EnumeratePhysicalDevices(v->inst, &n, &v->pd);   /* the first device, as nvn_vk.c */
    if ((r && r != VK_INCOMPLETE) || !n) { snprintf(v->why, sizeof v->why, "no Vulkan device (%d)", (int)r); return -1; }
    VkPhysicalDeviceDriverProperties drv = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &drv};
    GetPhysicalDeviceProperties2(v->pd, &p2);
    v->props = p2.properties;
    memcpy(v->driver_name, drv.driverName, sizeof v->driver_name); memcpy(v->driver_info, drv.driverInfo, sizeof v->driver_info);
    v->driver_name[sizeof v->driver_name - 1] = v->driver_info[sizeof v->driver_info - 1] = 0;
    if (v->props.apiVersion < VK_API_VERSION_1_3) { snprintf(v->why, sizeof v->why, "Vulkan %u.%u: 1.3 needed (dynamic rendering, creation feedback)", VK_API_VERSION_MAJOR(v->props.apiVersion), VK_API_VERSION_MINOR(v->props.apiVersion)); return -1; }
    uint32_t nq = 0; GetPhysicalDeviceQueueFamilyProperties(v->pd, &nq, NULL);
    VkQueueFamilyProperties qf[16]; if (nq > 16) nq = 16; GetPhysicalDeviceQueueFamilyProperties(v->pd, &nq, qf);
    v->qfam = UINT32_MAX; for (uint32_t i = 0; i < nq; i++) if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { v->qfam = i; break; }
    if (v->qfam == UINT32_MAX) { snprintf(v->why, sizeof v->why, "no graphics queue"); return -1; }
    VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f13};
    GetPhysicalDeviceFeatures2(v->pd, &f2);
    if (!f13.dynamicRendering) { snprintf(v->why, sizeof v->why, "no dynamicRendering"); return -1; }
    v->cache_control = f13.pipelineCreationCacheControl;
    return 0;
}
static int q1_device_up(q1_vk *v) {
    float prio = 1;
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = v->qfam, .queueCount = 1, .pQueuePriorities = &prio};
    VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, .dynamicRendering = VK_TRUE, .pipelineCreationCacheControl = (VkBool32)v->cache_control};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f13, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci};
    VkResult r = v->CreateDevice(v->pd, &dci, NULL, &v->dev);
    if (r) { snprintf(v->why, sizeof v->why, "vkCreateDevice %d", (int)r); v->dev = VK_NULL_HANDLE; return -1; }
#define DL(n) v->n = (PFN_vk##n)v->GetDeviceProcAddr(v->dev, "vk" #n)
    DL(DestroyDevice); DL(CreateShaderModule); DL(DestroyShaderModule); DL(CreatePipelineLayout); DL(DestroyPipelineLayout);
    DL(CreatePipelineCache); DL(DestroyPipelineCache); DL(GetPipelineCacheData); DL(CreateGraphicsPipelines); DL(DestroyPipeline);
#undef DL
    VkShaderModuleCreateInfo m = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof sw5_probe_vs_spv, .pCode = sw5_probe_vs_spv};
    if ((r = v->CreateShaderModule(v->dev, &m, NULL, &v->vs))) { snprintf(v->why, sizeof v->why, "vertex module %d", (int)r); return -1; }
    m.codeSize = sizeof sw5_probe_fs_spv; m.pCode = sw5_probe_fs_spv;
    if ((r = v->CreateShaderModule(v->dev, &m, NULL, &v->fs))) { snprintf(v->why, sizeof v->why, "fragment module %d", (int)r); return -1; }
    VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    if ((r = v->CreatePipelineLayout(v->dev, &pl, NULL, &v->layout))) { snprintf(v->why, sizeof v->why, "pipeline layout %d", (int)r); return -1; }
    return 0;
}
static void q1_device_down(q1_vk *v) {
    if (!v->dev) return;
    if (v->layout) v->DestroyPipelineLayout(v->dev, v->layout, NULL);
    if (v->vs) v->DestroyShaderModule(v->dev, v->vs, NULL);
    if (v->fs) v->DestroyShaderModule(v->dev, v->fs, NULL);
    v->DestroyDevice(v->dev, NULL);
    v->dev = VK_NULL_HANDLE; v->vs = v->fs = VK_NULL_HANDLE; v->layout = VK_NULL_HANDLE;
}
static uint64_t q1_cache_bytes(q1_vk *v, VkPipelineCache c) { size_t n = 0; return v->GetPipelineCacheData(v->dev, c, &n, NULL) ? 0 : n; }
/* n pipelines (variant 0..n-1 of the session's salt) into cache, each made alone and timed; the cache's data size after
   every 10 */
static void q1_build(q1_vk *v, VkPipelineCache cache, uint32_t salt, q1_run *run) {
    VkPipeline *made = calloc((size_t)run->n, sizeof *made);
    run->nsizes = 0;
    run->size_at[run->nsizes] = 0; run->size_bytes[run->nsizes++] = q1_cache_bytes(v, cache);
    uint64_t t_all = sw5p_now_ns();
    for (int i = 0; i < run->n; i++) {
        uint32_t spec[2] = {salt, (uint32_t)i};
        VkSpecializationMapEntry me[2] = {{0, 0, 4}, {1, 4, 4}};
        VkSpecializationInfo si = {2, me, sizeof spec, spec};
        VkPipelineShaderStageCreateInfo st[2] = {
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = v->vs, .pName = "main"},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = v->fs, .pName = "main", .pSpecializationInfo = &si}};
        VkPipelineVertexInputStateCreateInfo vis = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
        VkPipelineViewportStateCreateInfo vps = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
        VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL,
            .cullMode = VK_CULL_MODE_NONE, .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1};
        VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
        VkPipelineDepthStencilStateCreateInfo dss = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        VkPipelineColorBlendAttachmentState cba = {.blendEnable = (VkBool32)(i & 1), .srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA,
            .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, .colorBlendOp = VK_BLEND_OP_ADD, .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
            .dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO, .alphaBlendOp = VK_BLEND_OP_ADD, .colorWriteMask = 15};
        VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &cba};
        VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dyn};
        VkFormat fmt = VK_FORMAT_R8G8B8A8_UNORM;
        VkPipelineCreationFeedback fb = {0}, sfb[2] = {{0}};
        VkPipelineCreationFeedbackCreateInfo fci = {VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO, NULL, &fb, 2, sfb};
        VkPipelineRenderingCreateInfo prci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, &fci, 0, 1, &fmt};
        VkGraphicsPipelineCreateInfo gp = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &prci, .stageCount = 2, .pStages = st,
            .pVertexInputState = &vis, .pInputAssemblyState = &ia, .pViewportState = &vps, .pRasterizationState = &rs, .pMultisampleState = &ms,
            .pDepthStencilState = &dss, .pColorBlendState = &cb, .pDynamicState = &ds, .layout = v->layout};
        uint64_t t0 = sw5p_now_ns();
        VkPipeline p = VK_NULL_HANDLE;
        VkResult r = v->CreateGraphicsPipelines(v->dev, cache, 1, &gp, NULL, &p);
        run->ns[i] = sw5p_now_ns() - t0;
        if (r || !p) { if (!run->first_error) run->first_error = r ? r : VK_ERROR_UNKNOWN; }
        else made[run->made++] = p;
        if (fb.flags & VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT) {
            run->fb_ns[run->fb_n++] = fb.duration; run->fb_valid++;
            if (fb.flags & VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT) run->fb_hits++;
        }
        if ((i + 1) % 10 == 0 && run->nsizes < Q1_SIZES) { run->size_at[run->nsizes] = i + 1; run->size_bytes[run->nsizes++] = q1_cache_bytes(v, cache); }
    }
    run->total_ms = (sw5p_now_ns() - t_all) / 1e6;
    run->end_bytes = q1_cache_bytes(v, cache);
    for (int i = 0; i < run->made; i++) v->DestroyPipeline(v->dev, made[i], NULL);
    free(made);
}
/* one run on a new device: an empty cache, or one made from data; *out gets the cache's data at the end (cold run) */
static int q1_run_on_device(q1_vk *v, q1_run *run, uint32_t salt, const void *data, size_t len, void **out, size_t *out_len) {
    if (q1_device_up(v)) { q1_device_down(v); return -1; }
    VkPipelineCacheCreateInfo pcc = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, .initialDataSize = data ? len : 0, .pInitialData = data};
    VkPipelineCache cache; VkResult r = v->CreatePipelineCache(v->dev, &pcc, NULL, &cache);
    if (r) { snprintf(v->why, sizeof v->why, "vkCreatePipelineCache %d", (int)r); q1_device_down(v); return -1; }
    run->initial_bytes = data ? len : 0;
    q1_build(v, cache, salt, run);
    if (out) {
        size_t n = 0; *out = NULL; *out_len = 0;
        if (!v->GetPipelineCacheData(v->dev, cache, &n, NULL) && n && (*out = malloc(n)) && !v->GetPipelineCacheData(v->dev, cache, &n, *out)) *out_len = n;
    }
    v->DestroyPipelineCache(v->dev, cache, NULL);
    q1_device_down(v);
    uint64_t *s = malloc((size_t)run->n * sizeof *s);
    if (s) { memcpy(s, run->ns, (size_t)run->n * sizeof *s);
             for (int i = 1; i < run->n; i++) for (int k = i; k && s[k - 1] > s[k]; k--) { uint64_t t = s[k]; s[k] = s[k - 1]; s[k - 1] = t; }
             sw5p_log("q1 %s: %d of %d pipelines, median %.2f ms, total %.0f ms; cache data %llu -> %llu bytes; feedback %d valid, %d cache hits",
                      run->label, run->made, run->n, sw5p_pct(s, (size_t)run->n, 50) / 1e6, run->total_ms,
                      (unsigned long long)run->size_bytes[0], (unsigned long long)run->end_bytes, run->fb_valid, run->fb_hits);
             free(s); }
    return 0;
}
static void q1_write_run(sw5p_js *j, q1_run *run) {
    sw5p_obj(j);
    sw5p_kstr(j, "label", run->label); sw5p_kstr(j, "set", run->set); sw5p_ku64(j, "salt", run->salt);
    sw5p_ku64(j, "initial_data_bytes", run->initial_bytes);
    sw5p_ki64(j, "pipelines", run->n); sw5p_ki64(j, "made", run->made); sw5p_ki64(j, "first_error", run->first_error);
    sw5p_kf64(j, "total_ms", run->total_ms);
    sw5p_karr(j, "create_ms_each");
    for (int i = 0; i < run->n; i++) sw5p_f64(j, run->ns[i] / 1e6);
    sw5p_end_arr(j);
    sw5p_kstats(j, "create_ms", run->ns, (size_t)run->n, 1e6);
    sw5p_kobj(j, "feedback");
    sw5p_ki64(j, "valid", run->fb_valid); sw5p_ki64(j, "cache_hits", run->fb_hits);
    sw5p_kstats(j, "driver_ms", run->fb_ns, (size_t)run->fb_n, 1e6);
    sw5p_end_obj(j);
    sw5p_karr(j, "cache_bytes_after");   /* [pipelines made so far, data bytes] */
    for (int i = 0; i < run->nsizes; i++) { sw5p_arr(j); sw5p_i64(j, run->size_at[i]); sw5p_u64(j, run->size_bytes[i]); sw5p_end_arr(j); }
    sw5p_end_arr(j);
    sw5p_ku64(j, "cache_bytes_end", run->end_bytes);
    sw5p_end_obj(j);
}
static void q1_hex(char *o, const uint8_t *b, size_t n) { for (size_t i = 0; i < n; i++) sprintf(o + 2 * i, "%02x", b[i]); o[2 * n] = 0; }
static void q1_write_header(sw5p_js *j, q1_vk *v, const uint32_t *salt, int n, int phase_b, const char *why) {
    sw5p_khead(j, "q1", 2); sw5p_kstr(j, "phase", phase_b ? "b" : "a");
    sw5p_kobj(j, "vulkan");
    sw5p_kstr(j, "device_name", v->props.deviceName); sw5p_kstr(j, "driver_name", v->driver_name); sw5p_kstr(j, "driver_info", v->driver_info);
    { char ver[48]; snprintf(ver, sizeof ver, "%u.%u.%u", VK_API_VERSION_MAJOR(v->props.apiVersion), VK_API_VERSION_MINOR(v->props.apiVersion), VK_API_VERSION_PATCH(v->props.apiVersion)); sw5p_kstr(j, "api", ver); }
    { char d[16]; snprintf(d, sizeof d, "%#x", v->props.driverVersion); sw5p_kstr(j, "driver_version", d); }
    { char u[40]; q1_hex(u, v->props.pipelineCacheUUID, VK_UUID_SIZE); sw5p_kstr(j, "pipeline_cache_uuid", u); }
    sw5p_kbool(j, "pipeline_creation_cache_control", v->cache_control);
    sw5p_end_obj(j);
    sw5p_ku64(j, "salt", salt[Q1_S1]); sw5p_ku64(j, "salt_s2", salt[Q1_S2]);   /* "salt": S1, as version 1 called it */
    if (phase_b) sw5p_ku64(j, "salt_s3", salt[Q1_S3]);
    sw5p_ku64(j, "salt_warm", salt[Q1_WARM]);
    sw5p_ki64(j, "pipelines", n);
    sw5p_kstr(j, "error", why && *why ? why : NULL);
}
static void q1_write_cache_header(sw5p_js *j, const uint8_t *d, size_t len) {
    sw5p_kobj(j, "cache_header");   /* VkPipelineCacheHeaderVersionOne */
    sw5p_ku64(j, "data_bytes", len);
    if (len >= 32) {
        uint32_t w[4]; memcpy(w, d, 16);
        char u[40]; q1_hex(u, d + 16, 16);
        sw5p_ku64(j, "header_size", w[0]); sw5p_ku64(j, "header_version", w[1]);
        char x[16]; snprintf(x, sizeof x, "%#x", w[2]); sw5p_kstr(j, "vendor_id", x); snprintf(x, sizeof x, "%#x", w[3]); sw5p_kstr(j, "device_id", x);
        sw5p_kstr(j, "uuid", u);
    }
    sw5p_end_obj(j);
}
static int q1_read_file(const char *path, void **data, size_t *len) {
    *data = NULL; *len = 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC); if (fd < 0) return -1;
    struct stat st; if (fstat(fd, &st) || st.st_size <= 0 || st.st_size > (256 << 20)) { close(fd); return -1; }
    uint8_t *b = malloc((size_t)st.st_size); size_t got = 0;
    while (b && got < (size_t)st.st_size) { ssize_t r = read(fd, b + got, (size_t)st.st_size - got); if (r <= 0) break; got += (size_t)r; }
    close(fd);
    if (!b || got != (size_t)st.st_size) { free(b); return -1; }
    *data = b; *len = got; return 0;
}
static int q1_write_file(const char *path, const void *data, size_t len) {
    char tmp[1300]; snprintf(tmp, sizeof tmp, "%s.tmp", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600); if (fd < 0) return -1;
    size_t done = 0; while (done < len) { ssize_t w = write(fd, (const uint8_t *)data + done, len - done); if (w <= 0) break; done += (size_t)w; }
    int bad = done != len || fsync(fd); close(fd);
    return bad || rename(tmp, path) ? -1 : 0;
}
static uint32_t q1_new_salt(const uint32_t *taken, int ntaken) {   /* not 0 and none of taken[] */
    for (int tries = 0;; tries++) {
        uint32_t s = 0; int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
        if (fd >= 0) { if (read(fd, &s, sizeof s) != sizeof s) s = 0; close(fd); }
        if (!s) { uint64_t t = sw5p_now_ns() ^ ((uint64_t)getpid() << 32) ^ ((uint64_t)tries << 48); s = (uint32_t)(t ^ (t >> 32)); }
        int clash = !s;
        for (int i = 0; i < ntaken; i++) clash |= s == taken[i];
        if (!clash) return s;
    }
}
int sw5p_q1(const char *dir) {
    int n = (int)sw5p_env_long("SW5_PROBE_Q1_N", 50, 1, 1000), nw = (int)sw5p_env_long("SW5_PROBE_Q1_WARM", 5, 0, 100);
    char state[1200], done[1200], cpath[1200];
    snprintf(state, sizeof state, "%s/q1-state.txt", dir); snprintf(done, sizeof done, "%s/q1-state.done.txt", dir);
    snprintf(cpath, sizeof cpath, "%s/q1-cache.bin", dir);
    uint32_t salt[Q1_SETS] = {0}; int phase_b = 0;
    { FILE *f = fopen(state, "r"); unsigned long s1 = 0, s2 = 0; int sn = 0;
      if (f) { if (fscanf(f, "salt1=%lu salt2=%lu n=%d", &s1, &s2, &sn) == 3 && s1 && s2 && s1 != s2 && sn > 0) { phase_b = 1; salt[Q1_S1] = (uint32_t)s1; salt[Q1_S2] = (uint32_t)s2; n = sn; }
               else sw5p_log("q1: %s is not this version's (salt1= salt2= n=): phase a", state);
               fclose(f); } }
    if (!phase_b) { salt[Q1_S1] = q1_new_salt(salt, 0); salt[Q1_S2] = q1_new_salt(salt, 1); }
    if (phase_b) salt[Q1_S3] = q1_new_salt(salt, 2);
    salt[Q1_WARM] = q1_new_salt(salt, 3);
    q1_vk v; memset(&v, 0, sizeof v);
    /* the runs of each phase: label, set, data (1: the cache from q1-cache.bin), save (1: its data becomes q1-cache.bin) */
    static const struct { const char *label; int set, data, save; } ra[] = {
        {"warmup", Q1_WARM, 0, 0}, {"cold", Q1_S1, 0, 0}, {"cold_s2", Q1_S2, 0, 1}, {"no_data_same_process", Q1_S1, 0, 0}, {"with_data_same_process", Q1_S2, 1, 0}},
      rb[] = {{"warmup", Q1_WARM, 0, 0}, {"no_data_new_process", Q1_S1, 0, 0}, {"with_data_new_process", Q1_S2, 1, 0}, {"cold_new_process", Q1_S3, 0, 0}};
    static const char *const setname[Q1_SETS] = {"s1", "s2", "s3", "warm"};
    int nruns = phase_b ? (int)(sizeof rb / sizeof *rb) : (int)(sizeof ra / sizeof *ra), ok = 0;
    q1_run runs[5]; memset(runs, 0, sizeof runs);
    for (int i = 0; i < nruns; i++) {
        int set = phase_b ? rb[i].set : ra[i].set;
        runs[i].label = phase_b ? rb[i].label : ra[i].label; runs[i].set = setname[set]; runs[i].salt = salt[set];
        runs[i].n = set == Q1_WARM ? nw : n;
        runs[i].ns = calloc((size_t)runs[i].n + 1, sizeof(uint64_t)); runs[i].fb_ns = calloc((size_t)runs[i].n + 1, sizeof(uint64_t));
        if (!runs[i].ns || !runs[i].fb_ns) return -1;
    }
    void *data = NULL; size_t len = 0;
    int rc = q1_instance(&v);
    if (!rc && phase_b && q1_read_file(cpath, &data, &len)) sw5p_log("q1: no %s: the run with data starts empty", cpath);
    for (int i = 0; !rc && i < nruns; i++) {
        int with = phase_b ? rb[i].data : ra[i].data, save = phase_b ? 0 : ra[i].save;
        if (!runs[i].n) continue;   /* SW5_PROBE_Q1_WARM=0 */
        void *got = NULL; size_t got_len = 0;
        rc = q1_run_on_device(&v, &runs[i], runs[i].salt, with ? data : NULL, with ? len : 0, save ? &got : NULL, save ? &got_len : NULL);
        if (!rc && save) {
            free(data); data = got; len = got_len;
            if (data && len && q1_write_file(cpath, data, len)) sw5p_log("【红】q1: cannot write %s", cpath);
        }
    }
    if (!rc && !phase_b) {
        FILE *f = fopen(state, "w");
        if (f) { fprintf(f, "salt1=%lu salt2=%lu n=%d q1_cache_bytes=%zu\n", (unsigned long)salt[Q1_S1], (unsigned long)salt[Q1_S2], n, len); fclose(f); }
    }
    if (phase_b) rename(state, done);   /* the next phase a starts afresh */
    ok = !rc;
    if (rc) sw5p_log("【红】q1: %s", v.why);
    sw5p_js j; int bad = sw5p_js_open(&j, dir, phase_b ? "q1b" : "q1a");
    if (!bad) {
        sw5p_obj(&j);
        q1_write_header(&j, &v, salt, n, phase_b, rc ? v.why : NULL);
        q1_write_cache_header(&j, data, len);
        sw5p_karr(&j, "runs");
        for (int i = 0; i < nruns; i++) if (runs[i].nsizes) q1_write_run(&j, &runs[i]);
        sw5p_end_arr(&j);
        sw5p_end_obj(&j);
        bad = sw5p_js_close(&j);
    }
    if (v.inst && v.DestroyInstance) v.DestroyInstance(v.inst, NULL);
    for (int i = 0; i < nruns; i++) { free(runs[i].ns); free(runs[i].fb_ns); }
    free(data);
    return bad || !ok;
}
#endif
