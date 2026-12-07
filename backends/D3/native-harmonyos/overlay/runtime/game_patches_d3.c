/* Diablo III: Eternal Collection 2.7.7.92380 (01001B300B9BE000, v1441792, SDK 8.2.0):
   No binary code patches required (matches nxnative profile). */
#include "game_patches.h"
#include "runtime.h"

void runtime_game_patches(Module *m) {
    (void)m;
}

int runtime_output_res(unsigned *w, unsigned *h) { (void)w; (void)h; return 0; }
uint64_t runtime_output_res_extra_bytes(void) { return 0; }
int runtime_render_res(unsigned *w, unsigned *h) { (void)w; (void)h; return 0; }
int runtime_output_mode_cycle(void) { return 0; }
void runtime_frame_step_pin(double ms) { (void)ms; }
float runtime_aspect_now(void) { return 0.f; }
int runtime_aspect_toggle(void) { return 0; }
