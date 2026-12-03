/* P8 R11a (docs/design/p8-third/R11.md 13; the walker track's proposal R11a, 2026-12-01): which slot's join the walker may
   replace by the recorder's drain. TOTK_VK_REC_JOIN=drained: at a game submission's end the walker waits until the
   recorder has recorded every chunk dispatched up to the seal (vk_record.c vk_record_drained), not for the submit thread's
   assembly (vkCmdExecuteCommands + End) and vkQueueSubmit2 (nvn_vk.c submit_join); the submit thread keeps both, in FIFO
   order. R11.md 1.3: the join gives the walker "jobs recorded + queued + lag guard known"; R11a keeps the first, and the
   gate below (R11.md 5.3, without "nopost") keeps the full join wherever one of the other two is read (D2, D3, D14, D15)
   and, by default, under A1 (D20; R11.md 13 lists why each A1 reader is safe, TOTK_VK_REC_JOIN_A1=1 lets A1 through).
   Pure logic: no Vulkan calls, no globals. Mario Kart World only (nvn_vk.c's MKW block; tools/rec_selftest t_r11_units.c). */
#pragma once
#include <stdint.h>

enum { VK_R11_FULL = 0, VK_R11_DRAINED = 1 };   /* TOTK_VK_REC_JOIN: unset / 0 / full, drained */
/* The slot being sealed, as slot_submit_inner knows it when it decides its join (nvn_vk.c, after join_required):
   async        TOTK_VK_REC_ASYNC_SUBMIT's assembly on the submit thread (submit_async_on)
   with_posts   the game submission's last slot (mtl_sub_commit: slot_submit(1, VK_PASS_END_SUBMISSION))
   in_sub       g_in_sub: inside a game submission (0: the present, the backend's own slots)
   end          reason == VK_PASS_END_SUBMISSION (not a CPU wait)
   publish      private uniforms are published after the join (ub_private_on, R11.md D2)
   lag          lag captures (vk_lag_capture_on: TOTK_FRAME_LAG's protection, refused on HarmonyOS, D3)
   native_lag   the slot's lag guard is installed on the submit thread and may fail (D3)
   external     external semaphores, frame generation, replay leases (g_external_enabled, D14)
   protect      TOTK_OHOS_PROTECT (g_pt_on: it reads the queued value g_fence, D15)
   a1           P6 A1 is configured (TOTK_OHOS_MKW_ASYNC=1 or 2: the translation thread walks, D20)
   a1_allow     TOTK_VK_REC_JOIN_A1=1 */
typedef struct {
    unsigned async : 1, with_posts : 1, in_sub : 1, end : 1, publish : 1, lag : 1, native_lag : 1, external : 1, protect : 1, a1 : 1, a1_allow : 1;
} vk_r11_in;
enum { VK_R11_REF_LAG, VK_R11_REF_PUBLISH, VK_R11_REF_NATIVE, VK_R11_REF_EXTERNAL, VK_R11_REF_PROTECT, VK_R11_REF_A1, VK_R11_REF_N };
/* 1: this game submission's last slot joins by the recorder's drain (refused[] untouched). 0: the full join as today; a
   game submission's end refused by the gate counts its first reason in refused[]. Never 1 outside a game submission's end
   (the present, CPU waits and the backend's own slots keep the full join: R11.md D7), never 1 with mode full. */
static inline int vk_r11_drained(unsigned mode, vk_r11_in in, uint64_t refused[VK_R11_REF_N]) {
    if (mode != VK_R11_DRAINED || !in.async || !in.with_posts || !in.in_sub || !in.end) return 0;
    if (in.lag) { refused[VK_R11_REF_LAG]++; return 0; }
    if (in.publish) { refused[VK_R11_REF_PUBLISH]++; return 0; }
    if (in.native_lag) { refused[VK_R11_REF_NATIVE]++; return 0; }
    if (in.external) { refused[VK_R11_REF_EXTERNAL]++; return 0; }
    if (in.protect) { refused[VK_R11_REF_PROTECT]++; return 0; }
    if (in.a1 && !in.a1_allow) { refused[VK_R11_REF_A1]++; return 0; }
    return 1;
}
