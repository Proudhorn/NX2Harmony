/* Host test: Samurai Warriors 5's rumble and motion switches (native-harmonyos/overlay/runtime/hid_feedback.c;
   docs/DESIGN-SW5.md 5.3, X21; section 10 P1 "主机单元测试", hid). hid_feedback.c is included here with the SW5 build's
   macros. The SDK <= 10 block gives the vibration and six-axis handles whatever TOTK_RUMBLE / TOTK_GYRO say; with a switch
   off every detail:: name of that feature the SDK calls through its PLT must still be answered here (a NULL answer leaves
   it to the sdk, whose version reaches svc 0x1f and the hid service IPC, C14 e) and must drive nothing. With it on, the
   answers are the ones the feature uses (the motor is driven, the sensor started). Each feature follows its own switch
   only (sw5_feedback_quiet), so the mixed runs check that one switch does not change the other's answers.
   main imports the public forms too, not only the sdk the detail:: ones (1.03's main: InitializeVibrationDevice,
   SendVibrationValue, GetVibrationDeviceInfo, StartSixAxisSensor, StopSixAxisSensor, GetSixAxisSensorState and the two
   handle getters); they are checked in each state as well: off, the no-op answers (no_feedback, no_vibration, the still
   state); on, the feature's (vib_init, vib_send, six_start, six_state_public).
   The switches are read once per process, so run_sw5_host.py runs this four times: TOTK_RUMBLE / TOTK_GYRO 0 0, 1 1, 1 0
   and 0 1. A failed check prints "FAIL [hid] ...". Exit status 0: every check passed. */
#include "hid_feedback.c"
#include <time.h>

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; fprintf(stderr, "FAIL [hid] %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

_Noreturn void runtime_fail(const char *m) { fprintf(stderr, "FAIL [hid] runtime_fail: %s\n", m); exit(2); }
uint64_t runtime_now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static int g_rumble_sets, g_motion_starts, g_motion_reads;
void runtime_rumble_set(unsigned side, float al, float fl, float ah, float fh) { (void)side; (void)al; (void)fl; (void)ah; (void)fh; g_rumble_sets++; }
void runtime_motion_start(void) { g_motion_starts++; }
int runtime_motion_read(RuntimeMotionState *out, int max) { (void)out; (void)max; g_motion_reads++; return 0; }   /* no controller motion */

#define D_INIT "_ZN2nn3hid6detail25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE"
#define D_SEND "_ZN2nn3hid6detail18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE"
#define D_SENDS "_ZN2nn3hid6detail19SendVibrationValuesEPKNS0_21VibrationDeviceHandleEPKNS0_14VibrationValueEi"
#define D_ACTUAL "_ZN2nn3hid6detail23GetActualVibrationValueEPNS0_14VibrationValueERKNS0_21VibrationDeviceHandleE"
#define D_INFO "_ZN2nn3hid6detail22GetVibrationDeviceInfoEPNS0_19VibrationDeviceInfoERKNS0_21VibrationDeviceHandleE"
#define D_MOUNTED "_ZN2nn3hid6detail24IsVibrationDeviceMountedEPbRKNS0_21VibrationDeviceHandleE"
#define D_PERMITTED "_ZN2nn3hid6detail20IsVibrationPermittedEPb"
#define D_START "_ZN2nn3hid6detail18StartSixAxisSensorERKNS0_19SixAxisSensorHandleE"
#define D_STOP "_ZN2nn3hid6detail17StopSixAxisSensorERKNS0_19SixAxisSensorHandleE"
#define D_STATES "_ZN2nn3hid6detail22GetSixAxisSensorStatesEPiPNS0_18SixAxisSensorStateEiRKNS0_19SixAxisSensorHandleE"
#define D_STATE "_ZN2nn3hid6detail21GetSixAxisSensorStateEPNS0_18SixAxisSensorStateERKNS0_19SixAxisSensorHandleE"
static const char *const detail_names[11] = {D_INIT, D_SEND, D_SENDS, D_ACTUAL, D_INFO, D_MOUNTED, D_PERMITTED, D_START, D_STOP, D_STATES, D_STATE};
/* main's public forms (1.03 main's imports) */
#define P_INIT "_ZN2nn3hid25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE"
#define P_SEND "_ZN2nn3hid18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE"
#define P_INFO "_ZN2nn3hid22GetVibrationDeviceInfoEPNS0_19VibrationDeviceInfoERKNS0_21VibrationDeviceHandleE"
#define P_START "_ZN2nn3hid18StartSixAxisSensorERKNS0_19SixAxisSensorHandleE"
#define P_STOP "_ZN2nn3hid17StopSixAxisSensorERKNS0_19SixAxisSensorHandleE"
#define P_STATE "_ZN2nn3hid21GetSixAxisSensorStateEPNS0_18SixAxisSensorStateERKNS0_19SixAxisSensorHandleE"

static int switch_value(const char *name) {
    const char *v = getenv(name);
    return !v ? -1 : !strcmp(v, "0") ? 0 : !strcmp(v, "1") ? 1 : -1;
}

int main(void) {
    const int rumble = switch_value("TOTK_RUMBLE"), gyro = switch_value("TOTK_GYRO");
    if (rumble < 0 || gyro < 0) { fprintf(stderr, "run with TOTK_RUMBLE and TOTK_GYRO each 0 or 1\n"); return 2; }
    CHECK(runtime_rumble_enabled() == rumble && runtime_gyro_enabled() == gyro);
    fprintf(stderr, "[hid test] rumble %s, gyro %s\n", rumble ? "on" : "off", gyro ? "on" : "off");

    /* the handles: the SDK <= 10 block's, whatever the switches say (a full-key controller, id 0) */
    int (*vib_handles)(uint32_t *, int, const uint32_t *, uint32_t) = runtime_hid_feedback_override(
        "_ZN2nn3hid25GetVibrationDeviceHandlesEPNS0_21VibrationDeviceHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE");
    int (*six_handles)(uint32_t *, int, const uint32_t *, uint32_t) = runtime_hid_feedback_override(
        "_ZN2nn3hid23GetSixAxisSensorHandlesEPNS0_19SixAxisSensorHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE");
    CHECK(vib_handles != NULL && six_handles != NULL);
    if (!vib_handles || !six_handles) goto done;
    uint32_t id = 0, vh[2] = {0, 0}, sh[2] = {0, 0};
    CHECK(vib_handles(vh, 2, &id, 1u) == 2 && vh[0] == 3u && vh[1] == (3u | 1u << 16));
    CHECK(six_handles(sh, 2, &id, 1u) == 1 && sh[0] == (3u | 2u << 16));

    /* every detail:: name is answered here, on or off: none goes to the sdk (and its hid IPC) */
    void *fn[11];
    for (int i = 0; i < 11; i++) { fn[i] = runtime_hid_feedback_override(detail_names[i]); CHECK(fn[i] != NULL); if (!fn[i]) fprintf(stderr, "  left to the sdk: %s\n", detail_names[i]); }
    for (int i = 0; i < 11; i++) if (!fn[i]) goto done;
    /* each feature by its own switch: the feature's functions when on, the quiet ones when off; the pure queries the same */
    if (rumble) { CHECK(fn[0] == (void *)vib_init); CHECK(fn[1] == (void *)vib_send); CHECK(fn[2] == (void *)vib_send_many); CHECK(fn[3] == (void *)vib_actual); }
    else { CHECK(fn[0] == (void *)sw5_vib_init_quiet); CHECK(fn[1] == (void *)sw5_vib_send_quiet); CHECK(fn[2] == (void *)sw5_vib_send_many_quiet); CHECK(fn[3] == (void *)sw5_vib_actual_quiet); }
    CHECK(fn[4] == (void *)vib_info && fn[5] == (void *)vib_mounted && fn[6] == (void *)vib_permitted);
    if (gyro) { CHECK(fn[7] == (void *)six_start); CHECK(fn[9] == (void *)six_states); CHECK(fn[10] == (void *)six_state); }
    else { CHECK(fn[7] == (void *)sw5_six_start_quiet); CHECK(fn[9] == (void *)sw5_six_states_quiet); CHECK(fn[10] == (void *)sw5_six_state_quiet); }
    CHECK(fn[8] == (void *)six_stop);

    VibrationValue v[2] = {{0.5f, 160, 0.25f, 320}, {0.75f, 150, 0.5f, 300}};
    int sets0 = g_rumble_sets;
    CHECK(((uint32_t (*)(const uint32_t *))fn[0])(&vh[0]) == 0);
    CHECK(((uint32_t (*)(const uint32_t *, const VibrationValue *, int))fn[2])(vh, v, 2) == 0);   /* SendVibrationValues: the batch the SDK sends */
    CHECK(((uint32_t (*)(const uint32_t *, const VibrationValue *))fn[1])(&vh[1], &v[1]) == 0);
    CHECK(((uint32_t (*)(const uint32_t *, const VibrationValue *, int))fn[2])(vh, v, 0) == 0);
    CHECK(g_rumble_sets - sets0 == (rumble ? 3 : 0));   /* off: no motor driven */
    VibrationValue act; memset(&act, 0xcc, sizeof act);
    CHECK(((uint32_t (*)(VibrationValue *, const uint32_t *))fn[3])(&act, &vh[1]) == 0);
    if (rumble) CHECK(act.amp_low == 0.75f && act.freq_low == 150);
    else CHECK(act.amp_low == 0 && act.freq_low == 160 && act.amp_high == 0 && act.freq_high == 320);   /* nothing played: neutral */
    VibrationDeviceInfo info = {9, 9};
    CHECK(((uint32_t (*)(VibrationDeviceInfo *, const uint32_t *))fn[4])(&info, &vh[1]) == 0 && info.type == 1 && info.position == 2);
    bool mounted = false, permitted = false;
    CHECK(((uint32_t (*)(bool *, const uint32_t *))fn[5])(&mounted, &vh[0]) == 0 && mounted);
    CHECK(((uint32_t (*)(bool *))fn[6])(&permitted) == 0 && permitted);

    int starts0 = g_motion_starts;
    CHECK(((uint32_t (*)(const uint32_t *))fn[7])(&sh[0]) == 0);
    CHECK(g_motion_starts - starts0 == (gyro ? 1 : 0));   /* off: the fusion is not started */
    SixAxisState st[4]; memset(st, 0xcc, sizeof st); int n = -1;
    CHECK(((uint32_t (*)(int *, SixAxisState *, int, const uint32_t *))fn[9])(&n, st, 4, &sh[0]) == 0);
    CHECK(n == 1 && st[0].attributes == SIX_AXIS_CONNECTED && st[0].acc[2] == -1.0f && st[0].dir[0] == 1.0f && st[0].delta_ns == KSA_SIX_PERIOD_NS);   /* lying still, connected */
    int64_t first = st[0].sampling;
    SixAxisState one; memset(&one, 0xcc, sizeof one);
    CHECK(((uint32_t (*)(SixAxisState *, const uint32_t *))fn[10])(&one, &sh[0]) == 0 && one.attributes == SIX_AXIS_CONNECTED && one.sampling >= first);
    n = -1; CHECK(((uint32_t (*)(int *, SixAxisState *, int, const uint32_t *))fn[9])(&n, st, 0, &sh[0]) == 0 && n == 0);
    CHECK(((uint32_t (*)(const uint32_t *))fn[8])(&sh[0]) == 0);

    /* main's public forms: each feature by its own switch as well */
    void *p_init = runtime_hid_feedback_override(P_INIT), *p_send = runtime_hid_feedback_override(P_SEND), *p_info = runtime_hid_feedback_override(P_INFO);
    void *p_start = runtime_hid_feedback_override(P_START), *p_stop = runtime_hid_feedback_override(P_STOP), *p_state = runtime_hid_feedback_override(P_STATE);
    CHECK(p_init && p_send && p_info && p_start && p_stop && p_state);
    if (!p_init || !p_send || !p_info || !p_start || !p_stop || !p_state) goto done;
    CHECK(p_init == (rumble ? (void *)vib_init : (void *)no_feedback));
    CHECK(p_send == (rumble ? (void *)vib_send : (void *)no_vibration));
    CHECK(p_info == (void *)vib_info);
    CHECK(p_start == (gyro ? (void *)six_start : (void *)no_feedback));
    CHECK(p_stop == (void *)ksa_six_stop);
    CHECK(p_state == (gyro ? (void *)six_state_public : (void *)ksa_six_state_still));
    sets0 = g_rumble_sets; starts0 = g_motion_starts;
    ((void (*)(const uint32_t *))p_init)(&vh[0]);
    ((void (*)(const uint32_t *, const VibrationValue *))p_send)(&vh[0], &v[0]);
    CHECK(g_rumble_sets - sets0 == (rumble ? 1 : 0));   /* off: no motor driven */
    ((void (*)(const uint32_t *))p_start)(&sh[0]);
    CHECK(g_motion_starts - starts0 == (gyro ? 1 : 0));   /* off: the fusion is not started */
    info = (VibrationDeviceInfo){9, 9};
    ((uint32_t (*)(VibrationDeviceInfo *, const uint32_t *))p_info)(&info, &vh[0]);
    CHECK(info.type == 1 && info.position == 1);
    memset(&one, 0xcc, sizeof one); ((void (*)(SixAxisState *, const uint32_t *))p_state)(&one, &sh[0]);
    CHECK(one.attributes == SIX_AXIS_CONNECTED && one.acc[2] == -1.0f);   /* lying still, connected, on or off */
    ((void (*)(const uint32_t *))p_stop)(&sh[0]);
done:
    fprintf(stderr, "%s: %d checks, %d failed\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures != 0;
}
