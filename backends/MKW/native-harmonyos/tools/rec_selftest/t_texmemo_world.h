/* P8 R3 host test (texmemo_gen.py): the texture objects and images the lifted code reads, with the fields it reads under the
   names vk_res.c gives them (vk_img, struct vk_tex), plus the walk's own (t_*). g_tex_mu and g_by_serial as in vk_res.c. */
typedef struct vk_img {
    tex_stamp identity; uint64_t use_sub; void *sp; int evicted;   /* sp: a native sparse image (any non-NULL) */
    uint64_t native_storage, native_size; struct vk_img *native_next;
    /* the walk's */
    uint64_t incarnation;   /* its Vulkan image: views are made from it (t_view_of) */
    int refs, shared; uint64_t mem;   /* shared by storage (GPU-only textures at one address) */
    uint64_t t_after; struct vk_img *t_next;   /* retired: freed once the walker's submission is past t_after */
    int t_index;            /* in g_t_imgs, -1 when retired */
} vk_img;
struct vk_tex {
    uint64_t serial; tex_t t; vk_img *im;
    tex_stamp identity;
    int mirrored; uint64_t csub;
    _Atomic uint64_t memo_sub;
    int cpu_pool;
    uint64_t sp_sub; uint8_t sp_routed, sp_whole; uint64_t sp_retry;
    /* the walk's */
    uint64_t t_id;          /* object number (the trace's, stable from run to run) */
    uint64_t t_done_sub;    /* last submission tex_get_inner did this object's per-submission work in */
    uint32_t t_late_gen;    /* routed late (WHOLE) in this memo generation of the walker (0: not) */
    int t_index;            /* in g_t_texs, -1 when dropped */
    uint64_t t_after; struct vk_tex *t_next;
};
typedef struct vk_tex vk_tex;
static pthread_mutex_t g_tex_mu = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
static nvn_hmap g_by_serial = {.klen = 8};
static vk_tex *tex_get_inner(const tex_t *t);
static VkImageView view_get(vk_tex *x, const view_t *v, int attach, int want_target);
