/* Kirby Star Allies 4.0.0 (v327680, NintendoSDK 4.4.1, NVN1): the game-code patch file of the shared runtime
   (runtime/game_patches.h), in place of Tears of the Kingdom's game_patches_v143.c, Z-A's game_patches_za.c and Mario Kart
   World's game_patches_mkw.c. A Switch 1 game without GAME_NS2 or GAME_TOTK (game_version.h).
   nxnative runs this build unpatched (dm/games/01007E3006DDA000: no patches.py); the patches here are this host's, each
   checked against its original instructions first, as game_patches.c does. On HarmonyOS they go into the signed guest
   library when main's text is exported (native-harmonyos/prepare_guest.sh ksa327680, tools/export_text.c, built without
   TOTK_OHOS) and the device only checks them and writes the data page after main. */
#if defined(TOTK_GAME_KSA)   /* built only for Kirby Star Allies (build_ohos.py GAMES): empty for every other game */
#include "game_patches.h"
#include "aspect_patch.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Stage render size (KSA_RES: unset or "fixed" 1280x720, "dynamic" the game's own). The stage renderer's dynamic
   resolution controller (Scn.Step; update main+0x1cb8b0, called once a frame from the stage draw main+0x1c3b5c, one
   0x30-byte object per stage at [stage+0x68]) moves the scene size between the mode's minimum and maximum in 32x18 steps:
   handheld 1120x630 .. 1280x720, docked 1440x810 .. 1920x1080 (bss main+0x54d080.., written by the initializer
   main+0x1cbad8). It drops to the minimum when its "GPU time" reads above 1.95 frames of 60 Hz and climbs one step a
   frame below 1.7. That time is the difference of two TIMESTAMP reports, one of them recorded once at main+0x150c into a
   command buffer the game never submits, so it does not measure this phone's 15-17 ms: every stage sat at the 1120x630
   minimum (the overlay's G-buffer viewport, 2026-11-29/30), then scaled to the game's 1280x720 frame. The controller's
   last step sets current = maximum while its own force-max byte (+0x2c) is set (the game sets it for ColorBufferCache and
   Halftone): the load of that byte, ldrb w8, [x19, #0x2c] at main+0x1cba88, branches to a veneer that takes a word on the
   data page after main instead when it is non-zero, so every stage frame ends at the maximum, and runs the load as the
   game wrote it when the word is 0. Only w8 / x8 change (the replaced load writes w8; x8 is reloaded after the site's
   test). Found offline in update main (an analysis and a skeptic's check, 2026-11-30). */
enum { RES_SITE = 0x1cba88, RES_BACK = 0x1cba8c, RES_VENEER = 0x32cf80, RES_VENEER_END = 0x32cfa0,
       KSA_TEXT_END = 0x32c190, KSA_RODATA = 0x32d000, RES_SLOT = 64 };   /* aspect_patch.h's ratio is +56 */
#define RES_WORD 0x3940b268u   /* ldrb w8, [x19, #0x2c] */

static _Atomic(uint32_t) *g_res_slot;

static uint32_t ksa_b(uint64_t from, uint64_t to) {
    int64_t d = (int64_t)to - (int64_t)from;
    if ((d & 3) || d < -(1 << 27) || d >= (1 << 27)) runtime_fail("KSA resolution patch: branch out of range");
    return 0x14000000u | ((uint32_t)(d >> 2) & 0x3ffffff);
}
static uint32_t ksa_adrp_x8(uint64_t pc, uint64_t to) {   /* the module base is page aligned */
    int64_t pages = (int64_t)(to >> 12) - (int64_t)(pc >> 12);
    if (pages < -(1 << 20) || pages >= (1 << 20)) runtime_fail("KSA resolution patch: data page out of ADRP range");
    uint32_t imm = (uint32_t)pages & 0x1fffff;
    return 0x90000000u | (imm & 3) << 29 | (imm >> 2) << 5 | 8;
}

static void res_install(Module *m) {
    const uint64_t data_off = (m->file_size + 0x3fff) & ~0x3fffULL;   /* the page the loader maps after main */
    if (m->text_end != KSA_TEXT_END || (m->ro_off && m->ro_off != KSA_RODATA))
        runtime_fail("KSA resolution patch: main is not the 4.0.0 layout");
    if (RES_VENEER < m->text_end || RES_VENEER_END > KSA_RODATA) runtime_fail("KSA resolution patch: veneer outside main's text padding");
    if (data_off + RES_SLOT + 4 > m->size) runtime_fail("KSA resolution patch: no data page after main");
    const uint32_t veneer[5] = {
        ksa_adrp_x8(RES_VENEER, data_off),                       /* adrp x8, <data page> */
        0xb9400108u | (uint32_t)(RES_SLOT / 4) << 10,             /* ldr w8, [x8, #RES_SLOT] */
        0x35000048u,                                              /* cbnz w8, +8: the switch is on, w8 is "force max" */
        RES_WORD,                                                 /* ldrb w8, [x19, #0x2c]: the game's own flag */
        ksa_b(RES_VENEER + 16, RES_BACK)};                        /* b <after the site> */
    const uint32_t jump = ksa_b(RES_SITE, RES_VENEER);
#if !defined(TOTK_OHOS)   /* the export: the game's instruction and zero padding first */
    uint32_t w; memcpy(&w, m->base + RES_SITE, 4);
    if (w != RES_WORD) runtime_fail("KSA resolution patch: the stage resolution controller does not match 4.0.0");
    for (uint64_t o = RES_VENEER; o < RES_VENEER_END; o++) if (m->base[o]) runtime_fail("KSA resolution patch: text padding in use");
    memcpy(m->base + RES_VENEER, veneer, sizeof veneer);
    memcpy(m->base + RES_SITE, &jump, 4);
    fprintf(stderr, "[ksa] stage resolution veneer at main+%#x (site main+%#x), switch word data+%d\n", RES_VENEER, RES_SITE, RES_SLOT);
#else   /* the device: the signed library's text must hold them */
    uint32_t have; memcpy(&have, m->base + RES_SITE, 4);
    if (have != jump || memcmp(m->base + RES_VENEER, veneer, sizeof veneer)) {
        fprintf(stderr, "[ksa] main+%#x: embedded %08x, expected %08x\n", RES_SITE, have, jump);
        runtime_fail("KSA resolution patch: the embedded main text has no stage resolution veneer (prepare_guest.sh ksa327680)");
    }
#endif
    g_res_slot = (_Atomic(uint32_t) *)(void *)(m->base + data_off + RES_SLOT);
    const char *e = getenv("KSA_RES");
    if (e && *e && strcmp(e, "dynamic") && strcmp(e, "fixed")) runtime_fail("KSA_RES must be fixed or dynamic");
    int fixed = !(e && !strcmp(e, "dynamic"));
    atomic_store(g_res_slot, (uint32_t)fixed);
    fprintf(stderr, "[ksa] stage render size: %s (KSA_RES)\n", fixed ? "fixed at the mode's maximum, 1280x720 handheld" : "the game's dynamic resolution");
}

/* Wide screen (runtime/aspect_patch.h, TOTK_ASPECT from the settings page's 画面比例, the panel's ratio for 全面屏): the
   game keeps drawing into its 16:9 targets with the camera's ratio set wider, the present stretches the picture over the
   screen and the UI's quads are squeezed back to their shape (android/gfx/vk_draw.c, za_ui_side as for Z-A: Kirby's UI is
   nn::ui2d too, drawn into the window texture after the scene's copy). The ratio is replaced where it is produced, found
   offline in update main (2026-11-30; main exports no game symbols, the names are HAL's Mint script bindings):
   - main+0x18dc1c ldr s0, [x8, #0xc8c]: Scn.Step.Camera.Utility.CalcAspect returning the 16:9 constant (main+0x3b5c8c,
     its only reader). It feeds the stage projection (builder main+0x72b60, also the culling view), the view and target
     rectangles that activate objects, the camera's framing limits and TiledDeferred.calcOnDraw, so culling and spawning
     widen with the picture.
   - main+0x6b13c fdiv s1, s0, s1: Gx.Graphics.DefaultProjectionPerspective, the default frame buffer's width / height,
     the projection Scn.System sets for the title, the world map, menus and sub-games.
   - main+0x6b1b4 / main+0x26b630 fdiv s0, s0, s1: Gx.Graphics.DefaultFrameBufferAspectRatio and
     Scn.System.frameBufferAspectRatio, the script getters.
   Not patched: the orthographic builders, Ui2d's own projection and the halftone block's ratio (a stage effect's dots
   come out about 21% wider). Stubs from text_end, 4 x 32 bytes, clear of the resolution veneer above. */
static const uint64_t KSA_CAMERA_SITES[] = {0x18dc1c, 0x6b13c, 0x6b1b4, 0x26b630};
static const uint32_t KSA_CAMERA_WORDS[] = {0xbd4c8d00, 0x1e211801, 0x1e211800, 0x1e211800};
enum { KSA_ASPECT_SITES = sizeof KSA_CAMERA_SITES / sizeof *KSA_CAMERA_SITES };

void runtime_game_patches(Module *m) {
    if (strcmp(m->name, "main")) return;
    const uint64_t stubs = (m->text_end + 15) & ~15ULL;
    if (stubs + ASPECT_STUB * KSA_ASPECT_SITES > RES_VENEER) runtime_fail("KSA wide screen: the camera stubs would reach the resolution veneer");
#if !defined(TOTK_OHOS)
    for (unsigned i = 0; i < KSA_ASPECT_SITES; i++) {   /* the export: the game's own instructions first */
        uint32_t w; memcpy(&w, m->base + KSA_CAMERA_SITES[i], 4);
        if (w != KSA_CAMERA_WORDS[i]) runtime_fail("KSA wide screen: the camera code does not match 4.0.0");
    }
#endif
    aspect_install(m, "KSA 4.0.0", KSA_CAMERA_SITES, KSA_ASPECT_SITES, stubs, (m->file_size + 0x3fff) & ~0x3fffULL);
    res_install(m);
}

/* What the shared runtime asks the game-patch file (runtime/runtime.h): Tears of the Kingdom's output and scene overrides,
   its real-time frame step. Kirby Star Allies has none of them: its stage size is the veneer above (the game's own
   targets, not TOTK's scene override), no extra texture heap in the application pool (services.c app_pool), and the game's
   own frame timing (hle_nvn.c imports runtime_frame_step_update and runtime_frame_step_seconds weakly: absent here). The
   aspect ratio's runtime_aspect_now and runtime_aspect_toggle come from aspect_patch.h. */
#include "runtime.h"
int runtime_output_res(unsigned *w, unsigned *h) { (void)w; (void)h; return 0; }
uint64_t runtime_output_res_extra_bytes(void) { return 0; }
int runtime_render_res(unsigned *w, unsigned *h) { (void)w; (void)h; return 0; }
int runtime_output_mode_cycle(void) { return 0; }
void runtime_frame_step_pin(double ms) { (void)ms; }

/* The SDK functions the host answers for Kirby Star Allies are in ksa_hle.c (runtime_ksa_override). */
#endif /* TOTK_GAME_KSA */
