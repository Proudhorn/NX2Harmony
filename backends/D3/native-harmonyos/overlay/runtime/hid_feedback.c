/* Controller rumble and motion on the game's side (2026-10-17): the hid functions TOTK uses for HD rumble and for the
   six-axis sensor (motion aiming).
   Opt-in at start, because the game asks for its vibration and six-axis handles only when a controller's style is set
   up (main+0x29b45cc, from the per-frame controller update main+0x29b442c), so they cannot appear later:
     TOTK_RUMBLE=1  the controller has its two vibration devices (left, right); what the game plays goes to the Mac
                    controller's haptics (runtime/gamepad_feedback.m);
     TOTK_GYRO=1    the controller has its six-axis sensor; the game gets the Mac controller's motion.
   Off (the default) the game sees neither, exactly as before (no handles, nothing below is called).
   While the game runs, "flag rumble 0|1" / "flag gyro 0|1" mute and unmute them (muted motion = a controller lying still).
   The handles are the SDK's own: nn::hid::utility computes them without the hid service (byte 0 = style index, 3 full-key,
   4 handheld; byte 1 = controller id; byte 2 = device index: vibration 0 left / 1 right, six-axis 2). Everything under
   them (nn::hid::detail, which the SDK calls through its PLT, including the batches VibrationTarget sends through
   detail::EnqueueVibrationValue -> detail::SendVibrationValues) is answered here instead of by the hid service.
   Layouts: VibrationValue {amplitude low, frequency low, amplitude high, frequency high} (0..1 and Hz; neutral 0/160/0/320,
   sdk+0x4a2df8); VibrationDeviceInfo {type, position} (8 bytes, sdk+0x49da78); SixAxisSensorState 0x60 bytes. */
#include "runtime.h"
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { float amp_low, freq_low, amp_high, freq_high; } VibrationValue;
typedef struct { uint32_t type, position; } VibrationDeviceInfo;       /* type 1 = linear resonant actuator; position 1 left, 2 right */
typedef struct { int64_t delta_ns, sampling; float acc[3], gyro[3], angle[3], dir[9]; uint32_t attributes, reserved; } SixAxisState;
_Static_assert(sizeof(VibrationValue) == 16 && sizeof(VibrationDeviceInfo) == 8 && sizeof(SixAxisState) == 0x60, "hid ABI");
enum { STYLE_FULL_KEY = 3, STYLE_HANDHELD = 4, SIX_AXIS_CONNECTED = 1 };

/* On unless =0 (2026-10-17: default on, the user's request). An agent's test session (TOTK_SLOT_OWNER claude / codex) leaves
   them off unless set, so a test does not rumble the user's controller and tests stay as measured before. */
static bool env_on(const char *name) {
    const char *e = getenv(name); if (e) return strcmp(e, "0") != 0;
    const char *o = getenv("TOTK_SLOT_OWNER");
    return !(o && (!strcmp(o, "claude") || !strcmp(o, "codex")));
}
/* Read once each: these are queried on every rumble/motion poll from the game's threads. */
int runtime_rumble_enabled(void) { static _Atomic int on = -1; int v = atomic_load_explicit(&on, memory_order_relaxed); if (v < 0) { v = env_on("TOTK_RUMBLE"); atomic_store_explicit(&on, v, memory_order_relaxed); } return v; }
int runtime_gyro_enabled(void) { static _Atomic int on = -1; int v = atomic_load_explicit(&on, memory_order_relaxed); if (v < 0) { v = env_on("TOTK_GYRO"); atomic_store_explicit(&on, v, memory_order_relaxed); } return v; }
static _Atomic int rumble_muted, gyro_muted;
static pthread_mutex_t lastLock = PTHREAD_MUTEX_INITIALIZER;
static VibrationValue last[2] = {{0, 160, 0, 320}, {0, 160, 0, 320}};   /* lastLock */
static _Atomic uint64_t values_in, reads;

static void note_once(_Atomic int *flag, const char *text, uint32_t handle) {
    if (!atomic_exchange(flag, 1)) fprintf(stderr, "[hid] %s (handle %#x)\n", text, handle);
}
/* The device a handle names, or -1 (a style this runtime never reports, logged once). */
static int vibration_side(const uint32_t *h) {
    if (!h) runtime_fail("vibration device handle pointer");
    unsigned style = *h & 0xff, index = (*h >> 16) & 0xff;
    if ((style == STYLE_FULL_KEY || style == STYLE_HANDHELD) && index < 2) return (int)index;
    static _Atomic int warned; note_once(&warned, "vibration call with a handle this controller does not have; ignored", *h);
    return -1;
}
static void play(int side, const VibrationValue *v) {
    if (!v) runtime_fail("vibration value pointer");
    if (side < 0) return;
    VibrationValue c = *v;
    if (!isfinite(c.amp_low) || !isfinite(c.amp_high) || !isfinite(c.freq_low) || !isfinite(c.freq_high)) c = (VibrationValue){0, 160, 0, 320};
    pthread_mutex_lock(&lastLock); last[side] = c; pthread_mutex_unlock(&lastLock); atomic_fetch_add(&values_in, 1);
    static _Atomic int first; if (!atomic_exchange(&first, 1)) fprintf(stderr, "[hid] first vibration value from the game: %s %.2f@%.0f Hz %.2f@%.0f Hz\n",
                                                                         side ? "right" : "left", c.amp_low, c.freq_low, c.amp_high, c.freq_high);
    if (atomic_load(&rumble_muted)) c.amp_low = c.amp_high = 0;
    runtime_rumble_set((unsigned)side, c.amp_low, c.freq_low, c.amp_high, c.freq_high);
}
static uint32_t vib_init(const uint32_t *h) {
    int side = vibration_side(h); static _Atomic int once;
    if (side >= 0) note_once(&once, "the game initialized its vibration devices", *h);
    return 0;
}
static uint32_t vib_send(const uint32_t *h, const VibrationValue *v) { play(vibration_side(h), v); return 0; }
static uint32_t vib_send_many(const uint32_t *h, const VibrationValue *v, int n) {
    if (n < 0 || (n && (!h || !v))) runtime_fail("vibration batch");
    for (int i = 0; i < n; i++) play(vibration_side(&h[i]), &v[i]);
    return 0;
}
static uint32_t vib_actual(VibrationValue *out, const uint32_t *h) {
    if (!out) runtime_fail("vibration value output pointer");
    int side = vibration_side(h); *out = (VibrationValue){0, 160, 0, 320};
    if (side >= 0) { pthread_mutex_lock(&lastLock); *out = last[side]; pthread_mutex_unlock(&lastLock); }
    return 0;
}
static uint32_t vib_info(VibrationDeviceInfo *out, const uint32_t *h) {
    if (!out) runtime_fail("vibration device info pointer");
    int side = vibration_side(h); *out = (VibrationDeviceInfo){side >= 0 ? 1u : 0u, side >= 0 ? (uint32_t)side + 1 : 0}; return 0;
}
static uint32_t vib_mounted(bool *out, const uint32_t *h) { if (!out) runtime_fail("vibration mounted pointer"); *out = vibration_side(h) >= 0; return 0; }
static uint32_t vib_permitted(bool *out) { if (!out) runtime_fail("vibration permitted pointer"); *out = true; return 0; }

static void six_axis_check(const uint32_t *h) {
    if (!h) runtime_fail("six-axis handle pointer");
    unsigned style = *h & 0xff;
    if (style != STYLE_FULL_KEY && style != STYLE_HANDHELD) { static _Atomic int warned; note_once(&warned, "six-axis call with a handle this controller does not have", *h); }
}
static uint32_t six_start(const uint32_t *h) {
    six_axis_check(h); static _Atomic int once; note_once(&once, "the game started the six-axis sensor", *h);
    runtime_motion_start(); return 0;
}
static uint32_t six_stop(const uint32_t *h) { six_axis_check(h); return 0; }
#if defined(GAME_SDK_OLD)   /* an SDK up to 10 (docs/review/p0-gates.md:195; docs/DESIGN-SW5.md 4.3) */
/* Kirby Star Allies: a controller lying still is a connected sensor sampled at 200 Hz, as seedds/nxnative
   dm/host/hle_hid.c:569, 654-658 (MIT) answers it: attributes IsConnected, a sampling number one higher every 5 ms,
   delta = that period, acceleration (0, 0, -1) G, the direction the identity. The still states and the live sensor's
   (whose own numbers count samples since start, motion_fusion.c) share one sequence, so a number never goes back when
   motion stops, is muted or returns: a still stretch continues above the newest number handed out, and live states
   after one are shifted to continue above it (live numbers pass unchanged until the first still stretch). */
enum { KSA_SIX_PERIOD_NS = 5000000 };
static pthread_mutex_t ksaSixLock = PTHREAD_MUTEX_INITIALIZER;
static int64_t ksaSixNewest, ksaSixShift, ksaSixRaw;   /* ksaSixLock: the newest number handed out, the shift added to
                                                          live numbers, the newest live state's own number */
static uint64_t ksaSixStillNs;                        /* ksaSixLock: when the still sequence last advanced; 0 while live */
static void ksa_six_still(SixAxisState *s) {
    pthread_mutex_lock(&ksaSixLock);
    uint64_t now = runtime_now_ns();
    if (!ksaSixStillNs) { ksaSixNewest++; ksaSixStillNs = now; }   /* a still stretch begins: the next number at once */
    else if (now - ksaSixStillNs >= KSA_SIX_PERIOD_NS) {
        uint64_t k = (now - ksaSixStillNs) / KSA_SIX_PERIOD_NS; ksaSixNewest += (int64_t)k; ksaSixStillNs += k * KSA_SIX_PERIOD_NS;
    }
    int64_t n = ksaSixNewest;
    pthread_mutex_unlock(&ksaSixLock);
    *s = (SixAxisState){.delta_ns = KSA_SIX_PERIOD_NS, .sampling = n, .acc = {0, 0, -1}, .dir = {1, 0, 0, 0, 1, 0, 0, 0, 1},
                        .attributes = SIX_AXIS_CONNECTED};
}
static void ksa_six_live(SixAxisState *s, int n) {   /* s[0] newest */
    pthread_mutex_lock(&ksaSixLock);
    int64_t raw = s[0].sampling;
    if ((ksaSixStillNs || raw < ksaSixRaw) && raw + ksaSixShift <= ksaSixNewest) ksaSixShift = ksaSixNewest + 1 - raw;
    ksaSixStillNs = 0; ksaSixRaw = raw;
    for (int i = 0; i < n; i++) s[i].sampling += ksaSixShift;
    if (s[0].sampling > ksaSixNewest) ksaSixNewest = s[0].sampling;
    pthread_mutex_unlock(&ksaSixLock);
}
#endif
/* Newest first, like the hid service's ring. No motion (no controller with sensors, or muted): one state of a controller
   lying still, not marked connected (Kirby Star Allies: connected and numbered, ksa_six_still). */
static uint32_t six_states(int *out, SixAxisState *s, int max, const uint32_t *h) {
    if (!out || (max > 0 && !s)) runtime_fail("six-axis state output");
    six_axis_check(h); atomic_fetch_add(&reads, 1);
    if (max <= 0) { *out = 0; return 0; }
    RuntimeMotionState m[RUNTIME_MOTION_MAX];
    int n = atomic_load(&gyro_muted) ? 0 : runtime_motion_read(m, max < RUNTIME_MOTION_MAX ? max : RUNTIME_MOTION_MAX);
    if (n <= 0) {
#if defined(GAME_SDK_OLD)
        ksa_six_still(&s[0]);
#else
        s[0] = (SixAxisState){.acc = {0, 0, -1}, .dir = {1, 0, 0, 0, 1, 0, 0, 0, 1}};
#endif
        *out = 1; return 0;
    }
    for (int i = 0; i < n; i++) {
        SixAxisState *d = &s[i]; *d = (SixAxisState){.delta_ns = (int64_t)m[i].delta_ns, .sampling = (int64_t)m[i].sampling, .attributes = SIX_AXIS_CONNECTED};
        memcpy(d->acc, m[i].acc, sizeof d->acc); memcpy(d->gyro, m[i].gyro, sizeof d->gyro);
        memcpy(d->angle, m[i].angle, sizeof d->angle); memcpy(d->dir, m[i].dir, sizeof d->dir);
    }
#if defined(GAME_SDK_OLD)
    ksa_six_live(s, n);
#endif
    *out = n; return 0;
}
static uint32_t six_state(SixAxisState *s, const uint32_t *h) { int n; return six_states(&n, s, 1, h); }
/* SDK 20's public forms (Donkey Kong Bananza imports nn::hid::GetSixAxisSensorStates and the others without detail::): the
   count is the return value. With the feature off they answer as a controller without it, since their SDK code would open
   the hid service. */
static int six_states_public(SixAxisState *s, int max, const uint32_t *h) { int n = 0; six_states(&n, s, max, h); return n; }
static int no_six_states(SixAxisState *s, int max, const uint32_t *h) { (void)s; (void)max; (void)h; return 0; }
static void six_state_public(SixAxisState *s, const uint32_t *h) { int n = 0; if (six_states(&n, s, 1, h) || !n) memset(s, 0, sizeof *s); }
static void no_six_state(SixAxisState *s, const uint32_t *h) { (void)h; memset(s, 0, sizeof *s); }
static void no_feedback(const void *h) { (void)h; }
static void no_vibration(const void *h, const void *v) { (void)h; (void)v; }
static int no_handles(void *out, int max, const uint32_t *id, uint32_t style) { (void)out; (void)max; (void)id; (void)style; return 0; }

/* "flag rumble 0|1", "flag gyro 0|1": 1 if the name was one of these. */
int runtime_hid_feedback_flag(const char *name, int v) {
    _Atomic int *muted = !strcmp(name, "rumble") ? &rumble_muted : !strcmp(name, "gyro") ? &gyro_muted : NULL;
    if (!muted) return 0;
    if (v != 0 && v != 1) runtime_fail("flag rumble / gyro takes 0 or 1");
    int on = muted == &rumble_muted ? runtime_rumble_enabled() : runtime_gyro_enabled();
    atomic_store(muted, !v);
    if (!v && muted == &rumble_muted) { runtime_rumble_set(0, 0, 160, 0, 320); runtime_rumble_set(1, 0, 160, 0, 320); }
    fprintf(stderr, "[hid] %s %s%s\n", name, v ? "on" : "muted", on ? "" : " (no effect: the game has no such device in this run; start it with TOTK_RUMBLE=1 / TOTK_GYRO=1)");
    return 1;
}
void runtime_hid_feedback_stats(uint64_t *values, uint64_t *motion_reads) { *values = atomic_load(&values_in); *motion_reads = atomic_load(&reads); }

/* The SDKs up to 10 (docs/review/p0-gates.md:196; docs/DESIGN-SW5.md 5.3, X21): Samurai Warriors 5 takes this block as
   it is, since SDK 10.6.0's own handle getters were never checked either. The handles go out whatever TOTK_RUMBLE /
   TOTK_GYRO say, so the game queues vibration values and reads its sensor with the switches off as well: for SW5 the
   detail:: names below answer as successful no-ops then (sw5_feedback_quiet, the same commit); Kirby's are left to the
   sdk as before. */
#if defined(GAME_SDK_OLD)
/* Kirby Star Allies (SDK 4.4.1, docs/review/memory-input.md 10): the two handle getters are computed here, as
   seedds/nxnative dm/host/hle_hid.c:683-689 and :773-791 (MIT) does for this build, and hand out handles whatever
   TOTK_RUMBLE / TOTK_GYRO say. The SDK's own getters were checked only on TOTK's SDK (4.4.1 has a detail:: form of its
   own), and a game that got no handles at start never asks again. The encoding is the one this file reads above: byte 0
   the style index (3 + the NpadStyleTag bit: full-key 3, handheld 4, dual 5, left 6, right 7), byte 1 the controller id,
   byte 2 the device (vibration 0 left / 1 right; six-axis 2 for a full-key controller, 0 / 1 for each Joy-Con, so a
   handheld or dual pair has two sensor handles as in nxnative :685). With the feature off the devices are there but
   quiet: no rumble, and the motion of a controller lying still (connected, numbered states at rest, ksa_six_still, as
   "flag gyro 0" gives), never a missing sensor. */
static int ksa_style_bit(uint32_t style) { for (int b = 0; b < 5; b++) if (style >> b & 1) return b; return -1; }
static void ksa_handles_log(const char *what, uint32_t id, uint32_t style, int n, const uint32_t *h) {
    static _Atomic unsigned said; if (atomic_fetch_add(&said, 1) < 8)
        fprintf(stderr, "[hid] %s handles for controller %#x style %#x: %d, first %#x\n", what, id, style, n, n > 0 ? h[0] : 0u);
}
static int ksa_vibration_handles(uint32_t *out, int max, const uint32_t *id, uint32_t style) {
    if (!out || !id || max <= 0) return 0;
    int b = ksa_style_bit(style), n = 0; if (b < 0) return 0;
    uint32_t base = (uint32_t)(3 + b) | (*id & 0xff) << 8;
    if (b != 4) out[n++] = base;                          /* every style but a right Joy-Con alone has a left device */
    if (b != 3 && n < max) out[n++] = base | 1u << 16;    /* and every style but a left Joy-Con alone a right one */
    ksa_handles_log("vibration", *id, style, n, out); return n;
}
static int ksa_six_axis_handles(uint32_t *out, int max, const uint32_t *id, uint32_t style) {
    if (!out || !id || max <= 0) return 0;
    int b = ksa_style_bit(style), n = 0; if (b < 0) return 0;
    uint32_t base = (uint32_t)(3 + b) | (*id & 0xff) << 8;
    /* handheld and dual are a Joy-Con pair: one sensor each, two handles (nxnative hle_hid.c:685) */
    if (b == 1 || b == 2) { out[n++] = base; if (n < max) out[n++] = base | 1u << 16; }
    else out[n++] = base | (uint32_t)(b == 3 ? 0 : b == 4 ? 1 : 2) << 16;
    ksa_handles_log("six-axis", *id, style, n, out); return n;
}
static void ksa_six_stop(const uint32_t *h) { six_stop(h); }
/* At rest unless live motion turns (nxnative :881-885: the summed gyro below 0.01 rev/s). */
static bool ksa_at_rest(const uint32_t *h) {
    six_axis_check(h);
    if (!runtime_gyro_enabled() || atomic_load(&gyro_muted)) return true;
    RuntimeMotionState m; if (runtime_motion_read(&m, 1) <= 0) return true;
    return fabsf(m.gyro[0]) + fabsf(m.gyro[1]) + fabsf(m.gyro[2]) < 0.01f;
}
static unsigned ksa_six_at_rest(const uint32_t *h) { return ksa_at_rest(h); }   /* bool in w0 */
static uint32_t ksa_six_at_rest_detail(bool *out, const uint32_t *h) { if (!out) runtime_fail("six-axis at-rest output pointer"); *out = ksa_at_rest(h); return 0; }
static void ksa_six_state_still(SixAxisState *s, const uint32_t *h) {
    if (!s) runtime_fail("six-axis state output"); six_axis_check(h);
    ksa_six_still(s);
}
static void *ksa_feedback_override(const char *name, bool gyro) {
    static const struct { const char *name; void *on, *off; } entries[] = {
        {"_ZN2nn3hid25GetVibrationDeviceHandlesEPNS0_21VibrationDeviceHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE", (void *)ksa_vibration_handles, (void *)ksa_vibration_handles},
        {"_ZN2nn3hid23GetSixAxisSensorHandlesEPNS0_19SixAxisSensorHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE", (void *)ksa_six_axis_handles, (void *)ksa_six_axis_handles},
        {"_ZN2nn3hid17StopSixAxisSensorERKNS0_19SixAxisSensorHandleE", (void *)ksa_six_stop, (void *)ksa_six_stop},
        {"_ZN2nn3hid21IsSixAxisSensorAtRestERKNS0_19SixAxisSensorHandleE", (void *)ksa_six_at_rest, (void *)ksa_six_at_rest},
        {"_ZN2nn3hid6detail21IsSixAxisSensorAtRestEPbRKNS0_19SixAxisSensorHandleE", (void *)ksa_six_at_rest_detail, (void *)ksa_six_at_rest_detail},
        {"_ZN2nn3hid21GetSixAxisSensorStateEPNS0_18SixAxisSensorStateERKNS0_19SixAxisSensorHandleE", (void *)six_state_public, (void *)ksa_six_state_still}};
    for (unsigned i = 0; i < sizeof entries / sizeof *entries; i++)
        if (!strcmp(name, entries[i].name)) return gyro ? entries[i].on : entries[i].off;
    return NULL;
}
#endif

#if defined(TOTK_GAME_SW5)
/* Samurai Warriors 5 (docs/DESIGN-SW5.md 5.3, X21; P0): with TOTK_RUMBLE or TOTK_GYRO off, the detail:: names of that
   feature answer here as successful no-ops instead of falling to the sdk. The handles are out already (the GAME_SDK_OLD
   block above gives them whatever the switches say), so the game's vibration values still queue and the SDK sends them
   through its PLT to detail::SendVibrationValues, whose own version reaches svc 0x1f and the hid service (docs/DESIGN-SW5.md
   C14 e, P1a O3), which sm does not serve: runtime_fail at once (UP runtime/ipc.c:177-183). nxnative met it on Metroid
   Dread (dm/host/hle_hid.c:789-790). An agent's session (TOTK_SLOT_OWNER claude / codex) has both switches off unless set
   (env_on above), so this is the path it runs. Quiet: no motor is driven and the motion is a controller lying still,
   connected and numbered (ksa_six_still, what "flag gyro 0" gives); the queries that drive nothing answer as with the
   feature on (the device the handle names, mounted, permitted). Kirby keeps its NULL. */
static uint32_t sw5_vib_init_quiet(const uint32_t *h) { (void)h; return 0; }
static uint32_t sw5_vib_send_quiet(const uint32_t *h, const VibrationValue *v) { (void)h; (void)v; return 0; }
static uint32_t sw5_vib_send_many_quiet(const uint32_t *h, const VibrationValue *v, int n) {
    if (n < 0 || (n && (!h || !v))) runtime_fail("vibration batch");
    return 0;
}
static uint32_t sw5_vib_actual_quiet(VibrationValue *out, const uint32_t *h) {
    if (!out) runtime_fail("vibration value output pointer");
    (void)h; *out = (VibrationValue){0, 160, 0, 320}; return 0;   /* nothing played: the neutral value */
}
static uint32_t sw5_six_start_quiet(const uint32_t *h) { six_axis_check(h); return 0; }
static uint32_t sw5_six_states_quiet(int *out, SixAxisState *s, int max, const uint32_t *h) {
    if (!out || (max > 0 && !s)) runtime_fail("six-axis state output");
    six_axis_check(h); atomic_fetch_add(&reads, 1);
    if (max <= 0) { *out = 0; return 0; }
    ksa_six_still(&s[0]); *out = 1; return 0;
}
static uint32_t sw5_six_state_quiet(SixAxisState *s, const uint32_t *h) { int n; return sw5_six_states_quiet(&n, s, 1, h); }
static void *sw5_feedback_quiet(const char *name, bool rumble, bool gyro) {
    static const struct { const char *name; void *fn; bool gyro; } quiet[] = {
        {"_ZN2nn3hid6detail25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE", (void *)sw5_vib_init_quiet, false},
        {"_ZN2nn3hid6detail18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE", (void *)sw5_vib_send_quiet, false},
        {"_ZN2nn3hid6detail19SendVibrationValuesEPKNS0_21VibrationDeviceHandleEPKNS0_14VibrationValueEi", (void *)sw5_vib_send_many_quiet, false},
        {"_ZN2nn3hid6detail23GetActualVibrationValueEPNS0_14VibrationValueERKNS0_21VibrationDeviceHandleE", (void *)sw5_vib_actual_quiet, false},
        {"_ZN2nn3hid6detail22GetVibrationDeviceInfoEPNS0_19VibrationDeviceInfoERKNS0_21VibrationDeviceHandleE", (void *)vib_info, false},
        {"_ZN2nn3hid6detail24IsVibrationDeviceMountedEPbRKNS0_21VibrationDeviceHandleE", (void *)vib_mounted, false},
        {"_ZN2nn3hid6detail20IsVibrationPermittedEPb", (void *)vib_permitted, false},
        {"_ZN2nn3hid6detail18StartSixAxisSensorERKNS0_19SixAxisSensorHandleE", (void *)sw5_six_start_quiet, true},
        {"_ZN2nn3hid6detail17StopSixAxisSensorERKNS0_19SixAxisSensorHandleE", (void *)six_stop, true},
        {"_ZN2nn3hid6detail22GetSixAxisSensorStatesEPiPNS0_18SixAxisSensorStateEiRKNS0_19SixAxisSensorHandleE", (void *)sw5_six_states_quiet, true},
        {"_ZN2nn3hid6detail21GetSixAxisSensorStateEPNS0_18SixAxisSensorStateERKNS0_19SixAxisSensorHandleE", (void *)sw5_six_state_quiet, true}};
    for (unsigned i = 0; i < sizeof quiet / sizeof *quiet; i++)
        if (!strcmp(name, quiet[i].name)) return (quiet[i].gyro ? gyro : rumble) ? NULL : quiet[i].fn;
    return NULL;
}
#endif

void *runtime_hid_feedback_override(const char *name) {
    const bool rumble = runtime_rumble_enabled(), gyro = runtime_gyro_enabled();
#if defined(GAME_SDK_OLD)
    { void *ksa = ksa_feedback_override(name, gyro); if (ksa) return ksa; }
#endif
    if (!strcmp(name, "_ZN2nn3hid25GetVibrationDeviceHandlesEPNS0_21VibrationDeviceHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE"))
        return rumble ? NULL : (void *)no_handles;   /* on: the SDK's own (nn::hid::utility) */
    if (!strcmp(name, "_ZN2nn3hid23GetSixAxisSensorHandlesEPNS0_19SixAxisSensorHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE"))
        return gyro ? NULL : (void *)no_handles;
    static const struct { const char *name; void *fn; bool gyro; } entries[] = {
        {"_ZN2nn3hid6detail25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE", (void *)vib_init, false},
        {"_ZN2nn3hid6detail18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE", (void *)vib_send, false},
        {"_ZN2nn3hid6detail19SendVibrationValuesEPKNS0_21VibrationDeviceHandleEPKNS0_14VibrationValueEi", (void *)vib_send_many, false},
        {"_ZN2nn3hid6detail23GetActualVibrationValueEPNS0_14VibrationValueERKNS0_21VibrationDeviceHandleE", (void *)vib_actual, false},
        {"_ZN2nn3hid6detail22GetVibrationDeviceInfoEPNS0_19VibrationDeviceInfoERKNS0_21VibrationDeviceHandleE", (void *)vib_info, false},
        {"_ZN2nn3hid6detail24IsVibrationDeviceMountedEPbRKNS0_21VibrationDeviceHandleE", (void *)vib_mounted, false},
        {"_ZN2nn3hid6detail20IsVibrationPermittedEPb", (void *)vib_permitted, false},
        {"_ZN2nn3hid6detail18StartSixAxisSensorERKNS0_19SixAxisSensorHandleE", (void *)six_start, true},
        {"_ZN2nn3hid6detail17StopSixAxisSensorERKNS0_19SixAxisSensorHandleE", (void *)six_stop, true},
        {"_ZN2nn3hid6detail22GetSixAxisSensorStatesEPiPNS0_18SixAxisSensorStateEiRKNS0_19SixAxisSensorHandleE", (void *)six_states, true},
        {"_ZN2nn3hid6detail21GetSixAxisSensorStateEPNS0_18SixAxisSensorStateERKNS0_19SixAxisSensorHandleE", (void *)six_state, true}};
    static const struct { const char *name; void *on, *off; bool gyro; } sdk20[] = {
        {"_ZN2nn3hid25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE", (void *)vib_init, (void *)no_feedback, false},
        {"_ZN2nn3hid18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE", (void *)vib_send, (void *)no_vibration, false},
        {"_ZN2nn3hid22GetVibrationDeviceInfoEPNS0_19VibrationDeviceInfoERKNS0_21VibrationDeviceHandleE", (void *)vib_info, (void *)vib_info, false},
        {"_ZN2nn3hid18StartSixAxisSensorERKNS0_19SixAxisSensorHandleE", (void *)six_start, (void *)no_feedback, true},
        {"_ZN2nn3hid22GetSixAxisSensorStatesEPNS0_18SixAxisSensorStateEiRKNS0_19SixAxisSensorHandleE", (void *)six_states_public, (void *)no_six_states, true},
        {"_ZN2nn3hid21GetSixAxisSensorStateEPNS0_18SixAxisSensorStateERKNS0_19SixAxisSensorHandleE", (void *)six_state_public, (void *)no_six_state, true}};
    for (unsigned i = 0; i < sizeof sdk20 / sizeof *sdk20; i++)
        if (!strcmp(name, sdk20[i].name)) return (sdk20[i].gyro ? gyro : rumble) ? sdk20[i].on : sdk20[i].off;
#if defined(TOTK_GAME_SW5)
    { void *quiet = sw5_feedback_quiet(name, rumble, gyro); if (quiet) return quiet; }
#endif
    for (unsigned i = 0; i < sizeof entries / sizeof *entries; i++)
        if (!strcmp(name, entries[i].name)) return (entries[i].gyro ? gyro : rumble) ? entries[i].fn : NULL;
    return NULL;
}
