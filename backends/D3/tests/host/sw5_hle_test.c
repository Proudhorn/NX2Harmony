/* Host test: Samurai Warriors 5's own answers (native-harmonyos/overlay/runtime/sw5_hle.c; docs/DESIGN-SW5.md section 5 and
   section 10 P1 "主机单元测试"). sw5_hle.c is included here with the SW5 build's macros; offline_host.c, account.c,
   time_host.c and ksa_hle.c are linked as their own objects (the answers sw5_hle.c takes from offline_host.c are compared
   with offline_host.c's own, account.c holds ListAllUsers, time_host.c's ToCalendarTime must invert ToPosixTime, and
   ksa_hle.c answers LanguageCode::Make too). run_sw5_host.py cuts these out of the staged sources as they are:
   services.c's desired_language (sw5_desired_language.inc) and its runtime_override, the whole chain function, with an
   empty stand-in for each function of services.c's own table (sw5_runtime_override.inc), and loader.c's
   sw5_left_on_purpose (sw5_loader_on_purpose.inc). The loader and the guest SDK are fakes: runtime_symbol gives the
   software Opus decoder's functions and AsyncContext's constructor as host functions that record their calls (the
   constructor does what SDK 10.6.0's does), and the ngc names as addresses inside a
   fake "sdk" module (fake_sdk), where the fake ProfanityFilter vtable lies; fake_relocate does what loader.c relocate does
   to its slots (each slot by name through runtime_override, a host answer through runtime_hle_wrap_named); the fake
   runtime_hle_wrap_named gives each known host function a stand-in of its own (wrap_table), so a slot that skipped the
   wrapper shows.
   Groups (a failed check prints "FAIL [group]"): race, names, chain, language, opus, network, ngc, time, small, loader.
   Build and run: python3 tests/host/run_sw5_host.py (it stages the runtime as build_ohos.py does, builds this plain and
   with ASan + UBSan, with --tsan also with ThreadSanitizer, and runs the reverse controls). Exit status 0: every check
   passed. */
#include "sw5_hle.c"
#include "sw5_desired_language.inc"
#include "host_os.h"
#include "host_wait.h"
#include <stdlib.h>
#include <unistd.h>

static int failures, checks;
static const char *group = "?";
#define CHECK(c) do { checks++; if (!(c)) { failures++; fprintf(stderr, "FAIL [%s] %s:%d: %s\n", group, __FILE__, __LINE__, #c); } } while (0)

/* ---------- runtime fakes ---------- */
_Noreturn void runtime_fail(const char *m) { fprintf(stderr, "FAIL [%s] runtime_fail: %s\n", group, m); exit(2); }
void hle_bind_system_event(void *ev, int autoclear) { (void)autoclear; if (ev) ((uint8_t *)ev)[0] = 0xbd; }
void hle_signal_system_event(void *ev) { (void)ev; }
void runtime_host_wait_begin(runtime_host_wait *w) { (void)w; }
void runtime_host_wait_acquired(runtime_host_wait *w) { (void)w; }
void runtime_host_wait_end(runtime_host_wait *w) { (void)w; }
void host_sha256_init(host_sha256_ctx *c) { memset(c, 0, sizeof *c); }
void host_sha256_update(host_sha256_ctx *c, const void *p, size_t n) { const uint8_t *b = p; for (size_t i = 0; i < n; i++) c->h[i & 7] = c->h[i & 7] * 31u + b[i]; c->bytes += n; }
void host_sha256_final(host_sha256_ctx *c, unsigned char out[32]) { memcpy(out, c->h, 32); }
void *ksa_movie_override(const char *name) { (void)name; return NULL; }   /* ksa_hle.c with GAME_MOVIE_HOST: no movie host here */
/* the rest of services.c runtime_override's chain: nothing answers here, so a name that falls through comes back NULL */
void *runtime_input_override(const char *n) { (void)n; return NULL; }
void *runtime_font_override(const char *n) { (void)n; return NULL; }
void *runtime_codec_override(const char *n) { (void)n; return NULL; }
void *runtime_movie_override(const char *n) { (void)n; return NULL; }
void *runtime_applet_override(const char *n) { (void)n; return NULL; }
void *runtime_swkbd_override(const char *n) { (void)n; return NULL; }
void *runtime_fs_override(const char *n) { (void)n; return NULL; }
void *runtime_front_override(const char *n) { (void)n; return NULL; }
void *runtime_gfx_override(const char *n) { (void)n; return NULL; }
#include "sw5_runtime_override.inc"
#include "sw5_loader_on_purpose.inc"

/* The host-stack wrapper (loader.c relocate, runtime_hle_wrap_named): a stand-in of its own for each host function the
   ngc vtable can hold, which counts its calls and calls the function, so a table slot that skipped the wrapper is the bare
   function and compares unequal. A function with no stand-in is a failure (counted, the function itself returned). */
static int g_wrapped_calls, g_wrap_unknown;
static Result w_ngc_zero(void) { g_wrapped_calls++; return sw5_ngc_zero(); }
static Result w_ngc_none(void *s) { g_wrapped_calls++; return sw5_ngc_none(s); }
static Result w_ngc_initialize(void *s, void *w, uint64_t n) { g_wrapped_calls++; return sw5_ngc_initialize(s, w, n); }
static uint32_t w_ngc_content_version(void *s) { g_wrapped_calls++; return sw5_ngc_content_version(s); }
static Result w_ngc_check(void *s, uint32_t *m, uint32_t p, const void **w, uint64_t n) { g_wrapped_calls++; return sw5_ngc_check(s, m, p, w, n); }
static Result w_ngc_mask(void *s, int *m, void *t, uint32_t r) { g_wrapped_calls++; return sw5_ngc_mask(s, m, t, r); }
static void w_ngc_mask_mode(void *s, int m) { g_wrapped_calls++; sw5_ngc_mask_mode(s, m); }
static const struct { void *fn, *wrapped; } wrap_table[] = {
    {(void *)sw5_ngc_zero, (void *)w_ngc_zero}, {(void *)sw5_ngc_none, (void *)w_ngc_none}, {(void *)sw5_ngc_initialize, (void *)w_ngc_initialize},
    {(void *)sw5_ngc_content_version, (void *)w_ngc_content_version}, {(void *)sw5_ngc_check, (void *)w_ngc_check},
    {(void *)sw5_ngc_mask, (void *)w_ngc_mask}, {(void *)sw5_ngc_mask_mode, (void *)w_ngc_mask_mode}};
void *runtime_hle_wrap_named(void *fn, const char *name) {
    if (!fn) return NULL;
    for (size_t i = 0; i < sizeof wrap_table / sizeof *wrap_table; i++) if (wrap_table[i].fn == fn) return wrap_table[i].wrapped;
    g_wrap_unknown++; fprintf(stderr, "  runtime_hle_wrap_named: no stand-in for %s's host function %p\n", name ? name : "?", fn);
    return fn;
}

/* The guest SDK's software Opus decoder: host functions that record their calls */
static int g_soft_ctor, g_soft_dtor, g_soft_size; static void *g_soft_self, *g_soft_dtor_self; static int g_size_args[4];
static void fake_soft_ctor(void *self) { g_soft_ctor++; g_soft_self = self; memset(self, 0x5a, 0x38); }   /* writes [0, 0x38) as the SDK's does (P1a O11) */
static void fake_soft_dtor(void *self) { g_soft_dtor++; g_soft_dtor_self = self; }
static uint64_t fake_soft_size(int a, int b, int c, int d) { g_soft_size++; g_size_args[0] = a; g_size_args[1] = b; g_size_args[2] = c; g_size_args[3] = d; return 0x12340u + (uint64_t)(a + b + c + d); }
/* The guest SDK's AsyncContext constructor: records its call and does what SDK 10.6.0's does (sdk+0x13520: the vtable's
   address point at +0, +8..+0x1f zero) */
static int g_async_ctor; static void *g_async_self;
static uint64_t fake_async_vtable[4];
static void fake_async_ctor(void *self) {
    g_async_ctor++; g_async_self = self;
    uint64_t *o = self; o[0] = (uint64_t)(uintptr_t)&fake_async_vtable[2]; o[1] = o[2] = o[3] = 0;
}

/* The fake sdk module: ngc method addresses and the ProfanityFilter vtable (P1a O12: 2 header words, 9 slots, then a 1) */
static uint64_t fake_sdk[0x100] __attribute__((aligned(16)));
static uint64_t fake_main[0x10];
#define SDK_AT(i) ((void *)&fake_sdk[i])
enum { VT = 0x80 };
static const struct { const char *name; int at; } ngc_sdk[] = {   /* D1Ev and D2Ev share an address, as in the SDK */
    {"_ZN2nn3ngc15ProfanityFilterD1Ev", 0x10}, {"_ZN2nn3ngc15ProfanityFilterD2Ev", 0x10}, {"_ZN2nn3ngc15ProfanityFilterD0Ev", 0x12},
    {"_ZN2nn3ngc15ProfanityFilter17GetContentVersionEv", 0x14},
    {"_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKcm", 0x16}, {"_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPcj", 0x18},
    {"_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKtm", 0x1a}, {"_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKDsm", 0x1c},
    {"_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPtj", 0x1e}, {"_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPDsj", 0x20},
    {"_ZN2nn3ngc15ProfanityFilter8FinalizeEv", 0x22}, {"_ZN2nn3ngc15ProfanityFilter10InitializeEPvm", 0x24},
    {"_ZN2nn3ngc15ProfanityFilter11SetMaskModeENS1_8MaskModeE", 0x26}, {"_ZN2nn3ngc15ProfanityFilterC1Ev", 0x28},
};
/* the names the SDK's 9 slots are relocated by, in slot order (P1a O12, p1a-opus-ngc.md 3.1) */
static const char *const vt_slot_names[9] = {
    "_ZN2nn3ngc15ProfanityFilterD2Ev", "_ZN2nn3ngc15ProfanityFilterD0Ev", "_ZN2nn3ngc15ProfanityFilter17GetContentVersionEv",
    "_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKcm", "_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPcj",
    "_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKtm", "_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKDsm",
    "_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPtj", "_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPDsj"};
void *runtime_symbol(const char *name) {   /* a module's own definition, never a host answer (loader.c module_symbol) */
    if (!strcmp(name, "_ZN2nn5codec22OpusMultiStreamDecoderC1Ev")) return (void *)fake_soft_ctor;
    if (!strcmp(name, "_ZN2nn5codec22OpusMultiStreamDecoderD1Ev")) return (void *)fake_soft_dtor;
    if (!strcmp(name, "_ZN2nn5codec39GetOpusMultiStreamDecoderWorkBufferSizeEiiii")) return (void *)fake_soft_size;
    if (!strcmp(name, "_ZN2nn7account12AsyncContextC1Ev")) return (void *)fake_async_ctor;
    if (!strcmp(name, "_ZTVN2nn3ngc15ProfanityFilterE")) return SDK_AT(VT);
    for (size_t i = 0; i < sizeof ngc_sdk / sizeof *ngc_sdk; i++) if (!strcmp(name, ngc_sdk[i].name)) return SDK_AT(ngc_sdk[i].at);
    return NULL;
}
int runtime_module_offset(uint64_t pc, const char **name, uint64_t *off) {
    uintptr_t s = (uintptr_t)fake_sdk, m = (uintptr_t)fake_main;
    if (pc >= s && pc < s + sizeof fake_sdk) { *name = "sdk"; *off = pc - s; return 1; }
    if (pc >= m && pc < m + sizeof fake_main) { *name = "main"; *off = pc - m; return 1; }
    return 0;
}
/* loader.c relocate for the vtable's 9 ABS64 slots: the name's answer through the whole runtime_override chain
   (services.c, cut out as it is), wrapped; the sdk's own definition otherwise */
static void fake_relocate(void) {
    fake_sdk[VT] = 0; fake_sdk[VT + 1] = (uint64_t)(uintptr_t)SDK_AT(0x30);   /* offset to top, type info */
    for (int k = 0; k < 9; k++) {
        void *p = runtime_override(vt_slot_names[k]);
        if (p) p = runtime_hle_wrap_named(p, vt_slot_names[k]); else p = runtime_symbol(vt_slot_names[k]);
        fake_sdk[VT + 2 + k] = (uint64_t)(uintptr_t)p;
    }
    fake_sdk[VT + 11] = 1;   /* the 10th word: not code */
}

/* stderr captured into a buffer (as mkw_hle_test.c) */
static char g_cap[16384]; static int g_cap_saved = -1; static FILE *g_cap_file;
static void cap_begin(void) { fflush(stderr); g_cap_saved = dup(2); g_cap_file = tmpfile(); dup2(fileno(g_cap_file), 2); }
static const char *cap_end(void) {
    fflush(stderr); dup2(g_cap_saved, 2); close(g_cap_saved); rewind(g_cap_file);
    size_t n = fread(g_cap, 1, sizeof g_cap - 1, g_cap_file); g_cap[n] = 0; fclose(g_cap_file); fputs(g_cap, stderr); return g_cap;
}

void *runtime_offline_override(const char *name);   /* offline_host.c */
void *runtime_account_override(const char *name);   /* account.c */
void runtime_account_uid(uint64_t out[2]);         /* account.c */
void *runtime_time_override(const char *name);      /* time_host.c */
void *runtime_ksa_override(const char *name);       /* ksa_hle.c */

/* ---------- names: what sw5_hle.c answers, and what it must leave to the rest of the chain ---------- */
/* the 3 names no relocation of 1.03 refers to (none of rtld, main, sdk, subsdk0, subsdk1 imports them; the review of the
   sw5-hle step counted the RELA and JMPREL entries): answered, never bound in 1.03 */
static const char *const unbound_in_103[3] = {
    "_ZN2nn5codec30HardwareOpusMultiStreamDecoderC2Ei", "_ZN2nn2oe22SetCopyrightVisibilityEb", "_ZN2nn3ngc15ProfanityFilter11SetMaskModeENS1_8MaskModeE"};
/* the rest of the non-network names: each has a relocation in 1.03 (a JUMP_SLOT of main, or for D0Ev an ABS64 of the
   sdk's ngc vtable) */
static const char *const answered[] = {
    "_ZN2nn5codec30HardwareOpusMultiStreamDecoderC1Ei",
    "_ZN2nn5codec30HardwareOpusMultiStreamDecoderD1Ev", "_ZN2nn5codec47GetHardwareOpusMultiStreamDecoderWorkBufferSizeEiiii",
    "_ZN2nn2oe30InitializeCopyrightFrameBufferEPvm", "_ZN2nn2oe17SetCopyrightImageEPKvmiiiiNS0_16WindowOriginModeE",
    "_ZN2nn2oe16EnableScreenShotEv", "_ZN2nn2oe17DisableScreenShotEv", "_ZN2nn2oe15EnableRecordingEv",
    "_ZN2nn2oe31EnterExitRequestHandlingSectionEv", "_ZN2nn2oe31LeaveExitRequestHandlingSectionEv",
    "_ZN2nn7account32IsNetworkServiceAccountAvailableEPbRKNS0_10UserHandleE", "_ZN2nn7account12AsyncContext7HasDoneEPb", "_ZN2nn7account12AsyncContext6CancelEv",
    "_ZN2nn7account12AsyncContextC1Ev",
    "_ZN2nn3err9ShowErrorERKNS0_18ErrorResultVariantE", "_ZN2nn3err20ShowApplicationErrorERKNS0_19ApplicationErrorArgE",
    "_ZN2nn8settings12LanguageCode4MakeENS0_8LanguageE", "_ZN2nn8settingseqERKNS0_8LanguageERKNS0_12LanguageCodeE", "_ZN2nn8settingseqERKNS0_12LanguageCodeERKNS0_8LanguageE",
    "_ZN2nn4time11ToPosixTimeEPiPNS0_9PosixTimeEiRKNS0_12CalendarTimeE",
    "_ZN2nn3ngc15ProfanityFilterC1Ev", "_ZN2nn3ngc15ProfanityFilter10InitializeEPvm", "_ZN2nn3ngc15ProfanityFilter8FinalizeEv",
    "_ZN2nn3ngc15ProfanityFilterD1Ev", "_ZN2nn3ngc15ProfanityFilterD0Ev", "_ZN2nn3ngc15ProfanityFilter17GetContentVersionEv",
    "_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKcm", "_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKtm",
    "_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKDsm", "_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPcj",
    "_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPtj", "_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPDsj",
};
static const char *const ssl21[] = {
    "nnsslInitialize", "nnsslFinalize", "nnsslConnectionCreate", "nnsslConnectionDestroy", "nnsslConnectionDoHandshakeWithCertBuffer",
    "nnsslConnectionGetConnectionId", "nnsslConnectionGetNextAlpnProto", "nnsslConnectionGetVerifyCertError", "nnsslConnectionPeek",
    "nnsslConnectionPending", "nnsslConnectionRead", "nnsslConnectionSetHostName", "nnsslConnectionSetIoMode", "nnsslConnectionSetNextAlpnProto",
    "nnsslConnectionSetOption", "nnsslConnectionSetSessionCacheMode", "nnsslConnectionSetSocketDescriptor", "nnsslConnectionSetVerifyOption",
    "nnsslConnectionWrite", "nnsslContextDestroy", "nnsslContextGetContextId"};
static const char *const ldn6[] = {
    "_ZN2nn3ldn20CreateNetworkPrivateERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_17SecurityParameterERKNS0_10UserConfigEiPKNS0_12AddressEntryE",
    "_ZN2nn3ldn14ConnectPrivateERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_17SecurityParameterERKNS0_10UserConfigEiNS0_13ConnectOptionE",
    "_ZN2nn3ldn14DestroyNetworkEv", "_ZN2nn3ldn20GetSecurityParameterEPNS0_17SecurityParameterE",
    "_ZN2nn3ldn22SetStationAcceptPolicyENS0_12AcceptPolicyE", "_ZN2nn3ldn19GetDisconnectReasonEv"};
#define GAI_STR "_ZN2nn6socket11GAIStrErrorENS0_7AiErrnoE"
#define NIFM_IP10 "_ZN2nn4nifm26GetCurrentPrimaryIpAddressEP7in_addr"
#define FCNTL10 "_ZN2nn6socket5FcntlEiiz"
#define HOST_BY_NAME "nnsocketGetHostByNameWithOptions"
#define LDN_CONFIG "_ZN2nn3ldn16GetNetworkConfigEPNS0_13NetworkConfigE"
static const char *const sdk10_forms[4] = {NIFM_IP10, FCNTL10, HOST_BY_NAME, LDN_CONFIG};
/* left to the SDK (the software decoder, D2Ev's slot is matched by address), to ksa_hle.c (DisableRecording), to the shared
   applet_host.c (ShowError(Result)), to account.c (ListAllUsers) and to offline_host.c (the newer forms, ngc's
   Initialize(EPvmb), nifm::Initialize) */
static const char *const left[] = {
    "_ZN2nn5codec22OpusMultiStreamDecoderC1Ev", "_ZN2nn5codec22OpusMultiStreamDecoderD1Ev", "_ZN2nn5codec22OpusMultiStreamDecoderD0Ev",
    "_ZN2nn5codec39GetOpusMultiStreamDecoderWorkBufferSizeEiiii", "_ZN2nn3ngc15ProfanityFilterD2Ev",
    "_ZN2nn2oe16DisableRecordingEv", "_ZN2nn3err9ShowErrorENS_6ResultE", "_ZN2nn7account12ListAllUsersEPiPNS0_3UidEi",
    "_ZN2nn4nifm26GetCurrentPrimaryIpAddressEPNS_6socket6InAddrE", "_ZN2nn6socket5FcntlEiNS0_12FcntlCommandEz",
    "_ZN2nn3ngc15ProfanityFilter10InitializeEPvmb", "_ZN2nn4nifm10InitializeEv", "nnsocketGAIStrError", "nnsocketFcntl"};

static void test_names(void) {
    group = "names";
    size_t bound = 0, unbound = 0;
    for (size_t i = 0; i < sizeof answered / sizeof *answered; i++, bound++) { int ok = runtime_sw5_override(answered[i]) != NULL; CHECK(ok); if (!ok) fprintf(stderr, "  not answered: %s\n", answered[i]); }
    for (size_t i = 0; i < 21; i++, bound++) { int ok = runtime_sw5_override(ssl21[i]) != NULL; CHECK(ok); if (!ok) fprintf(stderr, "  not answered: %s\n", ssl21[i]); }
    for (size_t i = 0; i < 6; i++, bound++) { int ok = runtime_sw5_override(ldn6[i]) != NULL; CHECK(ok); if (!ok) fprintf(stderr, "  not answered: %s\n", ldn6[i]); }
    CHECK(runtime_sw5_override(GAI_STR) != NULL); bound++;
    for (size_t i = 0; i < 4; i++, bound++) { int ok = runtime_sw5_override(sdk10_forms[i]) != NULL; CHECK(ok); if (!ok) fprintf(stderr, "  not answered: %s\n", sdk10_forms[i]); }
    for (size_t i = 0; i < 3; i++, unbound++) { int ok = runtime_sw5_override(unbound_in_103[i]) != NULL; CHECK(ok); if (!ok) fprintf(stderr, "  not answered: %s\n", unbound_in_103[i]); }
    /* 64 the loader binds in 1.03 (codec 3, oe 7, account 4, err 2, settings 3, time 1, ngc 12, ssl 21, ldn 6, GAIStrError 1,
       SDK 10 forms 4) and 3 it never binds (codec C2Ei, oe SetCopyrightVisibility, ngc SetMaskMode): 67 in the table */
    CHECK(bound == 64); CHECK(unbound == 3);
    for (size_t i = 0; i < sizeof left / sizeof *left; i++) { int ok = runtime_sw5_override(left[i]) == NULL; CHECK(ok); if (!ok) fprintf(stderr, "  taken over: %s\n", left[i]); }
    /* none of the 28 copied names and the 4 SDK 10 forms is offline_host.c's (nothing it answers is taken from it) */
    for (size_t i = 0; i < 21; i++) CHECK(runtime_offline_override(ssl21[i]) == NULL);
    for (size_t i = 0; i < 6; i++) CHECK(runtime_offline_override(ldn6[i]) == NULL);
    CHECK(runtime_offline_override(GAI_STR) == NULL);
    for (size_t i = 0; i < 4; i++) CHECK(runtime_offline_override(sdk10_forms[i]) == NULL);
    /* the names both answer: sw5_hle.c's own, which services.c asks first (X20, S23) */
    static const char *const both[] = {"_ZN2nn3ngc15ProfanityFilterC1Ev", "_ZN2nn3ngc15ProfanityFilterD1Ev", "_ZN2nn3ngc15ProfanityFilter8FinalizeEv",
        "_ZN2nn3ngc15ProfanityFilter10InitializeEPvm", "_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKcm",
        "_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKDsm", "_ZN2nn2oe31EnterExitRequestHandlingSectionEv"};
    for (size_t i = 0; i < sizeof both / sizeof *both; i++) { void *o = runtime_offline_override(both[i]), *s = runtime_sw5_override(both[i]); CHECK(o && s && o != s); }
    CHECK(runtime_sw5_override("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKcm") == (void *)sw5_ngc_check);
}

/* ---------- chain: services.c runtime_override, cut out as it is, asks sw5_hle.c first (5.2, S8, S23, X20) ----------
   The behaviour, not only the text: every name sw5_hle.c answers comes back as its answer through the whole chain, also
   where ksa_hle.c (LanguageCode::Make) or offline_host.c (the ngc constructor, CheckProfanityWords, Finalize, D1Ev,
   Initialize(EPvm), EnterExitRequestHandlingSection) answers it too; the names it leaves go on to the rest. */
static void test_chain(void) {
    group = "chain";
    static const char *const *const lists[] = {answered, ssl21, ldn6, sdk10_forms, unbound_in_103};
    static const size_t list_n[] = {sizeof answered / sizeof *answered, 21, 6, 4, 3};
    for (size_t l = 0; l < 5; l++)
        for (size_t i = 0; i < list_n[l]; i++) {
            void *s = runtime_sw5_override(lists[l][i]), *r = runtime_override(lists[l][i]);
            CHECK(s && r == s); if (!s || r != s) fprintf(stderr, "  runtime_override(%s) is not sw5_hle.c's answer\n", lists[l][i]);
        }
    CHECK(runtime_override(GAI_STR) == runtime_sw5_override(GAI_STR));
    /* the shared names, with the other answer really there */
    const char *make = "_ZN2nn8settings12LanguageCode4MakeENS0_8LanguageE";
    void *ksa_make = runtime_ksa_override(make);
    CHECK(ksa_make != NULL && ksa_make != (void *)sw5_language_code_make && runtime_override(make) == (void *)sw5_language_code_make);
    CHECK(runtime_offline_override("_ZN2nn3ngc15ProfanityFilterC1Ev") != NULL && runtime_override("_ZN2nn3ngc15ProfanityFilterC1Ev") == (void *)sw5_ngc_ctor);
    /* account.c's empty AsyncContext constructor is there, and the chain gives sw5_hle.c's (import_coverage_sw5.py rule 4) */
    const char *async_c1 = "_ZN2nn7account12AsyncContextC1Ev";
    CHECK(runtime_account_override(async_c1) != NULL && runtime_account_override(async_c1) != (void *)sw5_async_ctor
          && runtime_override(async_c1) == (void *)sw5_async_ctor);
    CHECK(runtime_override("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKDsm") == (void *)sw5_ngc_check);
    CHECK(runtime_override("_ZN2nn2oe31EnterExitRequestHandlingSectionEv") == (void *)sw5_noop);
    /* the names sw5_hle.c leaves: the next answer in the chain */
    const char *disable_rec = "_ZN2nn2oe16DisableRecordingEv";
    CHECK(runtime_ksa_override(disable_rec) != NULL && runtime_override(disable_rec) == runtime_ksa_override(disable_rec));
    const char *fcntl_new = "_ZN2nn6socket5FcntlEiNS0_12FcntlCommandEz";
    CHECK(runtime_offline_override(fcntl_new) != NULL && runtime_override(fcntl_new) == runtime_offline_override(fcntl_new));
    const char *list_users = "_ZN2nn7account12ListAllUsersEPiPNS0_3UidEi";
    CHECK(runtime_account_override(list_users) != NULL && runtime_override(list_users) == runtime_account_override(list_users));
    CHECK(runtime_override("_ZN2nn2oe18GetDesiredLanguageEv") == (void *)desired_language);
    const char *to_cal = "_ZN2nn4time14ToCalendarTimeEPNS0_12CalendarTimeEPNS0_22CalendarAdditionalInfoERKNS0_9PosixTimeE";
    CHECK(runtime_time_override(to_cal) != NULL && runtime_override(to_cal) == runtime_time_override(to_cal));
    CHECK(runtime_override("_ZN2nn5codec22OpusMultiStreamDecoderC1Ev") == NULL);   /* the software decoder stays the SDK's */
}

/* ---------- language: services.c's GetDesiredLanguage answer, Make and both operator== (S13, X12) ---------- */
static void code_of(uint64_t v, char out[9]) { memcpy(out, &v, 8); out[8] = 0; }
static void lc(char out[8], const char *s) { memset(out, 0, 8); memcpy(out, s, strnlen(s, 8)); }   /* a LanguageCode: 8 bytes */
static int lines_of(const char *s, const char *needle) { int n = 0; for (const char *p = s; (p = strstr(p, needle)); p++) n++; return n; }
static void test_language(void) {
    group = "language";
    uint64_t (*make)(int32_t) = runtime_sw5_override("_ZN2nn8settings12LanguageCode4MakeENS0_8LanguageE");
    unsigned (*is)(const int32_t *, const char *) = runtime_sw5_override("_ZN2nn8settingseqERKNS0_8LanguageERKNS0_12LanguageCodeE");
    unsigned (*code_is)(const char *, const int32_t *) = runtime_sw5_override("_ZN2nn8settingseqERKNS0_12LanguageCodeERKNS0_8LanguageE");
    if (!make || !is || !code_is) { CHECK(!"settings names answered"); return; }
    char ja[8], hant[8], tw[8], hans[8], cn[8];
    lc(ja, "ja"); lc(hant, "zh-Hant"); lc(tw, "zh-TW"); lc(hans, "zh-Hans"); lc(cn, "zh-CN");
    /* (1) Main's calls with services.c's zh-Hant, in the order a start makes them (native-harmonyos/sw5/lang_calls_sw5.py):
       the initialisation main+0xf7cd40 (ja, then TraditionalChinese), the ladder main+0xbd5700 (Language 0..15,
       operator==(Language, LanguageCode)), then main+0xc10f60 and main+0xc9a0b0 (0..14, the other operator). SDK 10.6.0
       compares all 8 bytes: only the initialisation's 16 is equal. One line per different comparison, numbered by call;
       no operator== call before these in the process (race, names and chain only look the names up). */
    {
        cap_begin();
        int32_t l = 0;
        const unsigned init_ja = code_is(hant, &l);   /* call 1 */
        l = 16;
        const unsigned init_hant = code_is(hant, &l);   /* call 2 */
        unsigned ladders = 0;
        for (l = 0; l < 16; l++) ladders += is(&l, hant);   /* calls 3..18 */
        for (int pass = 0; pass < 2; pass++) for (l = 0; l < 15; l++) ladders += code_is(hant, &l);   /* calls 19..33, 34..48 */
        const char *out = cap_end();
        CHECK(init_ja == 0 && init_hant == 1 && ladders == 0);   /* the console's answers: no ladder stops at Taiwanese (11) */
        CHECK(strstr(out, "[sw5-lang] compare \"zh-Hant\" ja(0) -> 0 (call 1)\n") == out);   /* the first line, as before */
        CHECK(strstr(out, "[sw5-lang] compare \"zh-Hant\" zh-Hant(16) -> 1 (call 2)\n") != NULL);   /* the one that decides */
        CHECK(strstr(out, "[sw5-lang] compare ja(0) \"zh-Hant\" -> 0 (call 3)\n") != NULL);
        CHECK(strstr(out, "[sw5-lang] compare zh-TW(11) \"zh-Hant\" -> 0 (call 14)\n") != NULL);
        CHECK(strstr(out, "[sw5-lang] compare zh-Hans(15) \"zh-Hant\" -> 0 (call 18)\n") != NULL);
        CHECK(strstr(out, "[sw5-lang] compare \"zh-Hant\" en-US(1) -> 0 (call 20)\n") != NULL);
        CHECK(strstr(out, "[sw5-lang] compare \"zh-Hant\" zh-TW(11) -> 0 (call 30)\n") != NULL);
        CHECK(strstr(out, "[sw5-lang] compare \"zh-Hant\" es-419(14) -> 0 (call 33)\n") != NULL);
        CHECK(!strstr(out, "(call 19)") && !strstr(out, "(call 34)") && !strstr(out, "(call 48)"));   /* made before: no line */
        CHECK(lines_of(out, "[sw5-lang]") == 32 && lines_of(out, "-> 1") == 1 && !strstr(out, "printed: later"));   /* 31 unequal, 1 equal */
    }
    /* (2) The two budgets: unequal comparisons up to SW5_LANG_MISSES lines, equal ones up to SW5_LANG_HITS of their own;
       the last line of each says so. */
    {
        cap_begin();
        int32_t l = 16;
        CHECK(code_is(ja, &l) == 0);   /* call 49: the 32nd different unequal one */
        l = 17;
        CHECK(code_is(ja, &l) == 0);   /* call 50: a 33rd, not printed */
        CHECK(code_is(NULL, &l) == 0 && is(NULL, ja) == 0 && code_is(ja, NULL) == 0);   /* calls 51..53: null references, not printed */
        l = 0;
        CHECK(is(&l, ja) == 1);   /* call 54: equal, printed: its own budget */
        CHECK(is(&l, ja) == 1);   /* call 55: made before */
        for (l = 1; l < 18; l++) { uint64_t v = make(l); char k[8]; memcpy(k, &v, 8); CHECK(is(&l, k) == 1); }   /* calls 56..72 */
        const char *out = cap_end();
        CHECK(strstr(out, "[sw5-lang] compare \"ja\" zh-Hant(16) -> 0 (call 49); 32 different unequal comparisons printed: later new ones are not\n") == out);
        CHECK(strstr(out, "[sw5-lang] compare ja(0) \"ja\" -> 1 (call 54)\n") != NULL);
        CHECK(strstr(out, "[sw5-lang] compare en-US(1) \"en-US\" -> 1 (call 56)\n") != NULL);
        CHECK(strstr(out, "[sw5-lang] compare es-419(14) \"es-419\" -> 1 (call 69); 16 different equal comparisons printed: later new ones are not\n") != NULL);
        CHECK(!strstr(out, "(call 50)") && !strstr(out, "(call 53)") && !strstr(out, "(call 55)") && !strstr(out, "(call 70)"));
        CHECK(lines_of(out, "[sw5-lang]") == 16 && lines_of(out, "-> 1") == 15);
    }
    {   /* the operands as the line spells them */
        const int32_t traditional = 16, nine = 99, minus = -1;
        char b[40];
        sw5_lang_language(b, sizeof b, &traditional); CHECK(!strcmp(b, "zh-Hant(16)"));
        sw5_lang_language(b, sizeof b, &nine); CHECK(!strcmp(b, "?(99)"));
        sw5_lang_language(b, sizeof b, NULL); CHECK(!strcmp(b, "(null)"));
        sw5_lang_language(b, sizeof b, &minus); CHECK(!strcmp(b, "?(-1)"));
        sw5_lang_code(b, sizeof b, hant); CHECK(!strcmp(b, "\"zh-Hant\""));
        const char full[12] = {'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 0, 0};   /* 8 bytes, no terminator */
        sw5_lang_code(b, sizeof b, full); CHECK(!strcmp(b, "\"abcdefgh\""));
        const char odd[8] = {'z', 1, '"', '\\', (char)0xff, 0};
        sw5_lang_code(b, sizeof b, odd); CHECK(!strcmp(b, "\"z\\x01\\x22\\x5c\\xff\""));
        const char worst[8] = {1, 2, 3, 4, 5, 6, 7, 8};
        sw5_lang_code(b, sizeof b, worst); CHECK(strlen(b) == 34 && !strncmp(b, "\"\\x01\\x02", 9));
        sw5_lang_code(b, sizeof b, NULL); CHECK(!strcmp(b, "(null)"));
    }
    cap_begin();   /* the rest of the group: both budgets are spent, so no line */
    char c[9];
    static const struct { int32_t lang; const char *code; } M[] = {{0, "ja"}, {1, "en-US"}, {6, "zh-CN"}, {11, "zh-TW"}, {15, "zh-Hans"}, {16, "zh-Hant"}, {17, "pt-BR"}, {18, ""}, {-1, ""}, {1000, ""}};
    for (size_t i = 0; i < sizeof M / sizeof *M; i++) { code_of(make(M[i].lang), c); CHECK(!strcmp(c, M[i].code)); }
    for (int32_t l = 0; l < 18; l++) {   /* Make's code compares equal to its own language, both ways, and to no other */
        uint64_t v = make(l); char k[8]; memcpy(k, &v, 8);
        CHECK(is(&l, k) == 1); CHECK(code_is(k, &l) == 1);
        for (int32_t o = 0; o < 18; o++) if (o != l) { CHECK(is(&o, k) == 0); CHECK(code_is(k, &o) == 0); }
    }
    /* the system language -> what the game is told (services.c, TOTK_LOCALE as the HarmonyOS frontend sets it) */
    static const struct { const char *locale, *want; } S[] = {{"ja-JP", "ja"}, {"zh-Hans-CN", "zh-Hant"}, {"zh-Hant-TW", "zh-Hant"}, {"en-US", "zh-Hant"}, {"zh-HK", "zh-Hant"}, {"fr-FR", "zh-Hant"}};
    unsetenv("TOTK_LANG");
    for (size_t i = 0; i < sizeof S / sizeof *S; i++) {
        setenv("TOTK_LOCALE", S[i].locale, 1);
        code_of(desired_language(), c); CHECK(!strcmp(c, S[i].want));
        if (strcmp(c, S[i].want)) fprintf(stderr, "  %s -> %s (want %s)\n", S[i].locale, c, S[i].want);
        const int32_t ja_ = 0, taiwanese = 11, traditional = 16, simplified = 15, chinese = 6, english = 1;
        int is_ja = !strcmp(S[i].want, "ja");
        CHECK(is(&ja_, c) == (unsigned)is_ja); CHECK(code_is(c, &ja_) == (unsigned)is_ja);
        CHECK(is(&traditional, c) == (unsigned)!is_ja); CHECK(code_is(c, &traditional) == (unsigned)!is_ja);
        CHECK(is(&taiwanese, c) == 0); CHECK(code_is(c, &taiwanese) == 0);   /* zh-Hant is not Taiwanese (zh-TW), as on the console */
        CHECK(is(&simplified, c) == 0 && code_is(c, &simplified) == 0 && is(&chinese, c) == 0 && is(&english, c) == 0);
    }
    unsetenv("TOTK_LOCALE");
    static const struct { const char *lang, *want; } E[] = {{"ja", "ja"}, {"zh-TW", "zh-Hant"}, {"zh-Hans", "zh-Hant"}, {"en-US", "zh-Hant"}, {"zh-Hant", "zh-Hant"}};
    for (size_t i = 0; i < sizeof E / sizeof *E; i++) { setenv("TOTK_LANG", E[i].lang, 1); code_of(desired_language(), c); CHECK(!strcmp(c, E[i].want)); }
    unsetenv("TOTK_LANG");
    {   /* one spelling per language, all 8 bytes (SDK 10.6.0: sdk+0x35ef90, sdk+0x35f100) */
        const int32_t taiwanese = 11, traditional = 16, simplified = 15, chinese = 6, bad = 99, ja_ = 0;
        CHECK(is(&traditional, tw) == 0 && code_is(tw, &traditional) == 0 && is(&taiwanese, tw) == 1);
        CHECK(is(&taiwanese, hant) == 0 && code_is(hant, &taiwanese) == 0);
        CHECK(code_is(hans, &simplified) == 1 && code_is(cn, &simplified) == 0 && is(&chinese, hans) == 0 && is(&chinese, cn) == 1);
        CHECK(is(NULL, hant) == 0); CHECK(code_is(hant, NULL) == 0); CHECK(is(&bad, hant) == 0);
        const char tail[8] = {'j', 'a', 0, 'x', 0, 0, 0, 0};   /* "ja", then a byte after the terminator: not equal */
        CHECK(is(&ja_, tail) == 0 && code_is(tail, &ja_) == 0);
    }
    const char *rest = cap_end();
    CHECK(strstr(rest, "[sw5-lang]") == NULL);
}

/* ---------- Opus: the hardware decoder becomes the SDK's software one in place (S10, 5.12) ---------- */
static void test_opus(void) {
    group = "opus";
    void (*c1)(void *, int) = runtime_sw5_override("_ZN2nn5codec30HardwareOpusMultiStreamDecoderC1Ei");
    void (*c2)(void *, int) = runtime_sw5_override("_ZN2nn5codec30HardwareOpusMultiStreamDecoderC2Ei");
    void (*d1)(void *) = runtime_sw5_override("_ZN2nn5codec30HardwareOpusMultiStreamDecoderD1Ev");
    uint64_t (*size)(int, int, int, int) = runtime_sw5_override("_ZN2nn5codec47GetHardwareOpusMultiStreamDecoderWorkBufferSizeEiiii");
    if (!c1 || !c2 || !d1 || !size) { CHECK(!"codec names answered"); return; }
    uint8_t obj[0x48] __attribute__((aligned(8))), obj2[0x58] __attribute__((aligned(8)));   /* main's two stack slots (P1a O11) */
    memset(obj, 0xcc, sizeof obj); memset(obj2, 0xcc, sizeof obj2);
    cap_begin(); c1(obj, 0); const char *out = cap_end();
    CHECK(g_soft_ctor == 1 && g_soft_self == obj);
    CHECK(obj[0] == 0x5a && obj[0x37] == 0x5a);
    int untouched = 1; for (int i = 0x38; i < 0x48; i++) untouched &= obj[i] == 0xcc; CHECK(untouched);   /* [0x38, 0x48) as it was */
    CHECK(strstr(out, "HardwareOpusMultiStreamDecoder(0) at") != NULL);   /* the object's address, for P5 */
    c2(obj2, 0); CHECK(g_soft_ctor == 2 && g_soft_self == obj2);
    d1(obj); CHECK(g_soft_dtor == 1 && g_soft_dtor_self == obj);
    CHECK(size(48000, 6, 4, 2) == 0x12340u + 48012u && g_soft_size == 1);
    CHECK(g_size_args[0] == 48000 && g_size_args[1] == 6 && g_size_args[2] == 4 && g_size_args[3] == 2);
}

/* ---------- race: the first calls of the 4 SDK 10 network forms on 8 threads at once (5.8) ----------
   Must run before anything else calls them (main runs it first). The results are checked on every build; the data race
   itself only a ThreadSanitizer build sees (run_sw5_host.py --tsan; reverse control R1). */
enum { RACE_THREADS = 8 };
static pthread_barrier_t race_gate;
static _Atomic int race_bad;
static void *race_thread(void *arg) {
    (void)arg;
    Result (*ip)(uint32_t *) = runtime_sw5_override(NIFM_IP10);
    int (*fc)(int, int, ...) = runtime_sw5_override(FCNTL10);
    void *(*hbn)(const char *, const void *, uint64_t) = runtime_sw5_override(HOST_BY_NAME);
    Result (*cfg)(void *) = runtime_sw5_override(LDN_CONFIG);
    int (*last_errno)(void) = runtime_offline_override("nnsocketGetLastErrno");
    pthread_barrier_wait(&race_gate);
    uint32_t a = 0x01020304u; uint8_t buf[0x80] = {0};
    int bad = !ip || !fc || !hbn || !cfg || !last_errno;
    if (!bad) {
        bad |= ip(&a) == 0 || a != 0;
        bad |= fc(3, 4, 0) != -1 || last_errno() != 50;   /* the error number is per thread (offline_host.c socket_errno) */
        bad |= hbn("example.com", NULL, 0) != NULL || last_errno() != 50;
        bad |= cfg(buf) == 0;
    }
    if (bad) atomic_fetch_add(&race_bad, 1);
    return NULL;
}
static void test_race(void) {
    group = "race";
    CHECK(sw5_net.ip_unavailable == NULL && sw5_net.ldn_unavailable == NULL);   /* nothing called them yet */
    pthread_t t[RACE_THREADS];
    CHECK(pthread_barrier_init(&race_gate, NULL, RACE_THREADS) == 0);
    for (int i = 0; i < RACE_THREADS; i++) CHECK(pthread_create(&t[i], NULL, race_thread, NULL) == 0);
    for (int i = 0; i < RACE_THREADS; i++) pthread_join(t[i], NULL);
    pthread_barrier_destroy(&race_gate);
    CHECK(atomic_load(&race_bad) == 0);
    CHECK(sw5_net.ip_unavailable == runtime_offline_override("_ZN2nn4nifm26GetCurrentPrimaryIpAddressEPNS_6socket6InAddrE"));
    CHECK(sw5_net.socket_down == runtime_offline_override("nnsocketSocket"));
}

/* ---------- offline network: the 28 copied from mkw_hle.c, the 4 SDK 10 forms answered as offline_host.c (S12, 5.8) ---------- */
static void test_network(void) {
    group = "network";
    for (size_t i = 0; i < 21; i++) {
        Result (*f)(void) = runtime_sw5_override(ssl21[i]); if (!f) { CHECK(!"ssl name answered"); continue; }
        Result want = i < 2 ? RES_OK : RES_FAIL; CHECK(f() == want);   /* Initialize / Finalize succeed, the rest fail */
    }
    for (size_t i = 0; i < 6; i++) {
        uint32_t (*f)(void) = runtime_sw5_override(ldn6[i]); if (!f) { CHECK(!"ldn name answered"); continue; }
        CHECK(f() == (i == 5 ? 0u : RES_FAIL));   /* GetDisconnectReason 0 */
    }
    const char *(*gai)(int) = runtime_sw5_override(GAI_STR); CHECK(gai && !strcmp(gai(4), "network unavailable"));
    void (*set_errno)(int) = runtime_offline_override("nnsocketSetLastErrno");
    int (*last_errno)(void) = runtime_offline_override("nnsocketGetLastErrno");
    if (!set_errno || !last_errno) { CHECK(!"offline_host.c's socket error number"); return; }
    /* nifm::GetCurrentPrimaryIpAddress(in_addr*): no address, offline_host.c's InAddr form's result */
    Result (*ip)(uint32_t *) = runtime_sw5_override(NIFM_IP10);
    Result (*ip_new)(uint32_t *) = runtime_offline_override("_ZN2nn4nifm26GetCurrentPrimaryIpAddressEPNS_6socket6InAddrE");
    if (ip && ip_new) { uint32_t a = 0x04030201u, b = 0; Result want = ip_new(&b); CHECK(want != 0); CHECK(ip(&a) == want); CHECK(a == 0); CHECK(ip(NULL) == want); }
    else CHECK(!"nifm::GetCurrentPrimaryIpAddress(in_addr*) answered");
    /* socket::Fcntl(int, int, ...): -1 and ENETDOWN, as offline_host.c's FcntlCommand form */
    int (*fc)(int, int, ...) = runtime_sw5_override(FCNTL10);
    int (*fc_new)(int, int, ...) = runtime_offline_override("_ZN2nn6socket5FcntlEiNS0_12FcntlCommandEz");
    if (fc && fc_new) {
        set_errno(0); int r_new = fc_new(3, 4, 0); int e_new = last_errno();
        set_errno(0); int r = fc(3, 4, 0); int e = last_errno();
        CHECK(r == -1 && r == r_new); CHECK(e == 50 && e == e_new);
    } else CHECK(!"socket::Fcntl(int, int, ...) answered");
    /* nnsocketGetHostByNameWithOptions: no entry, ENETDOWN */
    void *(*hbn)(const char *, const void *, uint64_t) = runtime_sw5_override(HOST_BY_NAME);
    if (hbn) { set_errno(0); CHECK(hbn("example.com", NULL, 0) == NULL); CHECK(last_errno() == 50); }
    else CHECK(!"nnsocketGetHostByNameWithOptions answered");
    /* ldn::GetNetworkConfig: offline_host.c's ldn failure */
    Result (*cfg)(void *) = runtime_sw5_override(LDN_CONFIG);
    Result (*info)(void *) = runtime_offline_override("_ZN2nn3ldn14GetNetworkInfoEPNS0_11NetworkInfoE");
    if (cfg && info) { uint8_t buf[0x80] = {0}; Result want = info(buf); CHECK(want != 0 && cfg(buf) == want); }
    else CHECK(!"ldn::GetNetworkConfig answered");
}

/* ---------- ngc: the host vtable (X20, S23; P1a O12, p1a-opus-ngc.md 3.7) ---------- */
static void test_ngc(void) {
    group = "ngc";
    fake_relocate();
    CHECK(g_wrap_unknown == 0);   /* every slot the chain answered is one of sw5_hle.c's ngc functions */
    for (int k = 1; k < 9; k++) CHECK((uintptr_t)fake_sdk[VT + 2 + k] < (uintptr_t)fake_sdk || (uintptr_t)fake_sdk[VT + 2 + k] >= (uintptr_t)fake_sdk + sizeof fake_sdk);   /* slots 1-8 bound to the host */
    CHECK(fake_sdk[VT + 2] == (uint64_t)(uintptr_t)SDK_AT(0x10));   /* slot 0 (D2Ev) is the SDK's */
    void (*ctor)(void *) = runtime_override("_ZN2nn3ngc15ProfanityFilterC1Ev");   /* main's import, through the whole chain */
    if (!ctor) { CHECK(!"ProfanityFilter constructor answered"); return; }
    uint64_t obj[6] = {0};   /* the filter: 0x2c bytes the SDK's methods use, 0x30 room in main's holder (P1a O12) */
    cap_begin(); ctor(obj); const char *out = cap_end();
    CHECK(obj[0] != 0);   /* +0 is a vtable now */
    CHECK(strstr(out, "ngc: ProfanityFilter host vtable of 9 slots (8 bound to the host by name and kept, 1 matched to the class's methods, 0 answering 0)") != NULL);
    void **vt = (void **)(uintptr_t)obj[0];
    if (!vt) return;
    CHECK(vt[-2] == (void *)(uintptr_t)fake_sdk[VT] && vt[-1] == (void *)(uintptr_t)fake_sdk[VT + 1]);   /* the header words */
    for (int k = 0; k < 9; k++) { const char *m; uint64_t o; CHECK(!runtime_module_offset((uint64_t)(uintptr_t)vt[k], &m, &o)); }   /* no slot is the SDK's code */
    CHECK(vt[0] == (void *)w_ngc_none);   /* D2Ev, matched by address to D1Ev, through the host-stack wrapper */
    for (int k = 1; k < 9; k++) CHECK(vt[k] == (void *)(uintptr_t)fake_sdk[VT + 2 + k]);   /* the loader's bindings, kept as they are */
    CHECK(vt[4] == (void *)w_ngc_mask);   /* the loader's (wrapped) binding: not an answer-0 function */
    /* main's one virtual call: slot 4 (+0x20), MaskProfanityWordsInText(int*, char*, unsigned) (P1a O12) */
    Result (*mask)(void *, int *, char *, uint32_t) = (Result (*)(void *, int *, char *, uint32_t))vt[4];
    int masked = 0x55; char text[] = "nobunaga"; int calls0 = g_wrapped_calls;
    CHECK(mask(obj, &masked, text, 0) == 0); CHECK(masked == 0); CHECK(!strcmp(text, "nobunaga")); CHECK(g_wrapped_calls == calls0 + 1);
    for (int k = 7; k <= 8; k++) { masked = 0x55; uint16_t t16[4] = {'a', 'b', 0, 0}; CHECK(((Result (*)(void *, int *, void *, uint32_t))vt[k])(obj, &masked, t16, 0) == 0 && masked == 0 && t16[0] == 'a'); }
    static const int check_slots[3] = {3, 5, 6};
    for (int k = 0; k < 3; k++) {
        uint32_t masks[3] = {7, 7, 7}; const void *words[3] = {"a", "b", "c"};
        CHECK(((Result (*)(void *, uint32_t *, uint32_t, const void **, uint64_t))vt[check_slots[k]])(obj, masks, 0xffffffffu, words, 3) == 0);
        CHECK(masks[0] == 0 && masks[1] == 0 && masks[2] == 0);
    }
    CHECK(((uint32_t (*)(void *))vt[2])(obj) == 0);   /* GetContentVersion */
    calls0 = g_wrapped_calls;
    ((void (*)(void *))vt[1])(obj); ((void (*)(void *))vt[0])(obj);   /* D0Ev, D2Ev: nothing to undo */
    CHECK(g_wrapped_calls == calls0 + 2);
    Result (*init)(void *, void *, uint64_t) = runtime_sw5_override("_ZN2nn3ngc15ProfanityFilter10InitializeEPvm");
    CHECK(init && init(obj, NULL, 0) == 0);
    Result (*fin)(void *) = runtime_sw5_override("_ZN2nn3ngc15ProfanityFilter8FinalizeEv"); CHECK(fin && fin(obj) == 0);
    void (*mode)(void *, int) = runtime_sw5_override("_ZN2nn3ngc15ProfanityFilter11SetMaskModeENS1_8MaskModeE"); if (mode) mode(obj, 1);
    uint64_t obj2[6] = {0}; ctor(obj2); CHECK(obj2[0] == obj[0]);   /* one table for every object */

    /* The two rules the SDK 10.6.0 table above does not reach (nxnative hle_misc.c:146-149), on a second fake table built
       with sw5_ngc_build itself: an SDK slot no method matches answers 0 through the wrapper, an SDK slot that is a
       method gets the host version through the wrapper, a slot in another module ends the table. */
    fake_sdk[VT + 2] = (uint64_t)(uintptr_t)SDK_AT(0x10);    /* D2Ev: matched (D1Ev's address) */
    /* VT + 3 keeps the loader's host binding of D0Ev: kept */
    fake_sdk[VT + 4] = (uint64_t)(uintptr_t)SDK_AT(0x40);    /* SDK code that is none of the methods: answers 0 */
    fake_sdk[VT + 5] = (uint64_t)(uintptr_t)SDK_AT(0x16);    /* CheckProfanityWords(char) left to the SDK: matched */
    fake_sdk[VT + 6] = (uint64_t)(uintptr_t)&fake_main[2];   /* another module's code: past the table */
    cap_begin(); sw5_ngc_build(); out = cap_end();
    CHECK(strstr(out, "ngc: ProfanityFilter host vtable of 4 slots (1 bound to the host by name and kept, 2 matched to the class's methods, 1 answering 0)") != NULL);
    CHECK(sw5_ngc_vt[2 + 0] == (void *)w_ngc_none && sw5_ngc_vt[2 + 2] == (void *)w_ngc_zero && sw5_ngc_vt[2 + 3] == (void *)w_ngc_check);
    CHECK(sw5_ngc_vt[2 + 1] == (void *)(uintptr_t)fake_sdk[VT + 3]);
    calls0 = g_wrapped_calls;
    CHECK(((Result (*)(void))sw5_ngc_vt[2 + 2])() == 0 && g_wrapped_calls == calls0 + 1);
    fake_relocate(); cap_begin(); sw5_ngc_build(); cap_end();   /* back to the SDK 10.6.0 table */
    CHECK(sw5_ngc_slots == 9 && g_wrap_unknown == 0);
}

/* ---------- time: ToPosixTime in the device's zone, the inverse of time_host.c's ToCalendarTime (5.9) ----------
   Not in UTC, where mktime and timegm agree: two POSIX zone strings (no tzdata needed), 9 hours east and 5 west. */
typedef struct { int32_t day_of_week, day_of_year; char name[8]; uint8_t dst, pad[3]; int32_t utc_offset; } test_calendar_info;   /* time_host.c CalendarAdditionalInfo */
_Static_assert(sizeof(test_calendar_info) == 0x18, "nn::time::CalendarAdditionalInfo");
static void test_time(void) {
    group = "time";
    Result (*posix)(int *, int64_t *, int, const sw5_calendar_time *) = runtime_sw5_override("_ZN2nn4time11ToPosixTimeEPiPNS0_9PosixTimeEiRKNS0_12CalendarTimeE");
    unsigned (*to_cal)(sw5_calendar_time *, test_calendar_info *, const int64_t *) =
        runtime_override("_ZN2nn4time14ToCalendarTimeEPNS0_12CalendarTimeEPNS0_22CalendarAdditionalInfoERKNS0_9PosixTimeE");
    unsigned (*posix_rule)(int *, int64_t *, int, const sw5_calendar_time *, const void *) =
        runtime_override("_ZN2nn4time11ToPosixTimeEPiPNS0_9PosixTimeEiRKNS0_12CalendarTimeERKNS0_12TimeZoneRuleE");
    if (!posix || !to_cal || !posix_rule) { CHECK(!"ToPosixTime, ToCalendarTime and the rule form answered"); return; }
    static const struct { const char *tz; int32_t east; } Z[] = {{"JST-9", 9 * 3600}, {"EST5", -5 * 3600}};
    for (size_t z = 0; z < sizeof Z / sizeof *Z; z++) {
        setenv("TZ", Z[z].tz, 1); tzset();
        sw5_calendar_time ct = {2026, 12, 4, 12, 34, 56, 0}; int count = -1; int64_t t[2] = {0, 0x7777};
        struct tm utc = {.tm_year = 126, .tm_mon = 11, .tm_mday = 4, .tm_hour = 12, .tm_min = 34, .tm_sec = 56};
        CHECK(posix(&count, t, 2, &ct) == 0); CHECK(count == 1 && t[1] == 0x7777);
        CHECK(t[0] == (int64_t)timegm(&utc) - Z[z].east);   /* 12:34:56 local is 03:34:56 UTC in JST, 17:34:56 in EST */
        if (t[0] != (int64_t)timegm(&utc) - Z[z].east) fprintf(stderr, "  TZ=%s: %lld, want %lld\n", Z[z].tz, (long long)t[0], (long long)timegm(&utc) - Z[z].east);
        sw5_calendar_time back; test_calendar_info info; memset(&back, 0xcc, sizeof back);
        CHECK(to_cal(&back, &info, &t[0]) == 0);   /* time_host.c's ToCalendarTime: back to the same calendar time */
        CHECK(back.year == ct.year && back.month == ct.month && back.day == ct.day && back.hour == ct.hour && back.minute == ct.minute && back.second == ct.second);
        CHECK(info.utc_offset == Z[z].east);
        int c2 = -1; int64_t t2 = 0; CHECK(posix_rule(&c2, &t2, 1, &ct, NULL) == 0 && c2 == 1 && t2 == t[0]);   /* time_host.c's rule form agrees */
        count = -1; t[0] = 5; CHECK(posix(&count, t, 0, &ct) == 0 && count == 0 && t[0] == 5);   /* no room: no answer */
    }
    unsetenv("TZ"); tzset();
}

/* ---------- small: oe, account, err, ListAllUsers (5.4, 5.6, 5.7) ---------- */
static void test_small(void) {
    group = "small";
    static const char *const oe[] = {"_ZN2nn2oe30InitializeCopyrightFrameBufferEPvm", "_ZN2nn2oe17SetCopyrightImageEPKvmiiiiNS0_16WindowOriginModeE", "_ZN2nn2oe22SetCopyrightVisibilityEb",
        "_ZN2nn2oe16EnableScreenShotEv", "_ZN2nn2oe17DisableScreenShotEv", "_ZN2nn2oe15EnableRecordingEv",
        "_ZN2nn2oe31EnterExitRequestHandlingSectionEv", "_ZN2nn2oe31LeaveExitRequestHandlingSectionEv"};
    for (size_t i = 0; i < sizeof oe / sizeof *oe; i++) { void (*f)(void) = runtime_sw5_override(oe[i]); CHECK(f == sw5_noop); if (f) f(); }
    Result (*nsa)(uint8_t *, const void *) = runtime_sw5_override("_ZN2nn7account32IsNetworkServiceAccountAvailableEPbRKNS0_10UserHandleE");
    Result (*done)(void *, uint8_t *) = runtime_sw5_override("_ZN2nn7account12AsyncContext7HasDoneEPb");
    Result (*cancel)(void *) = runtime_sw5_override("_ZN2nn7account12AsyncContext6CancelEv");
    uint8_t ctx[0x40] = {0}, a = 1, d = 0;
    CHECK(nsa && nsa(&a, ctx) == 0 && a == 0); CHECK(done && done(ctx, &d) == 0 && d == 1); CHECK(cancel && cancel(ctx) == 0);
    /* AsyncContext's constructor: the SDK's own, on the object, once (the vtable pointer, the interface pointer 0) */
    void (*async_ctor)(void *) = runtime_sw5_override("_ZN2nn7account12AsyncContextC1Ev");
    uint64_t obj[6]; memset(obj, 0xa5, sizeof obj); g_async_ctor = 0; g_async_self = NULL;
    CHECK(async_ctor != NULL);
    if (async_ctor) async_ctor(obj);
    CHECK(g_async_ctor == 1 && g_async_self == obj);
    CHECK(obj[0] == (uint64_t)(uintptr_t)&fake_async_vtable[2] && obj[1] == 0 && obj[2] == 0 && obj[3] == 0);
    CHECK(obj[4] == 0xa5a5a5a5a5a5a5a5ULL && obj[5] == 0xa5a5a5a5a5a5a5a5ULL);   /* nothing past the object's 0x20 bytes */
    void (*show)(const void *) = runtime_sw5_override("_ZN2nn3err9ShowErrorERKNS0_18ErrorResultVariantE");
    void (*show_app)(const void *) = runtime_sw5_override("_ZN2nn3err20ShowApplicationErrorERKNS0_19ApplicationErrorArgE");
    cap_begin(); if (show) show(ctx); if (show_app) show_app(ctx); const char *out = cap_end();
    CHECK(strstr(out, "[RED] the game asks to show an error (ErrorResultVariant): only logged") != NULL);
    CHECK(strstr(out, "[RED] the game asks to show an application error (ApplicationErrorArg): only logged") != NULL);
    /* ListAllUsers: account.c's safety net under GAME_SDK_OLD (X18), not sw5_hle.c's */
    Result (*list)(int *, uint64_t *, int) = runtime_account_override("_ZN2nn7account12ListAllUsersEPiPNS0_3UidEi");
    CHECK(list != NULL);
    if (list) { int n = -1; uint64_t uid[2] = {0, 0}, local[2]; CHECK(list(&n, uid, 4) == 0 && n == 1); runtime_account_uid(local); CHECK(uid[0] == local[0] && uid[1] == local[1] && (uid[0] || uid[1])); }
}

/* ---------- loader: the imports left to the SDK on purpose (loader.c sw5_left_on_purpose, cut out as it is) ---------- */
static void test_loader(void) {
    group = "loader";
    CHECK(sw5_left_on_purpose(NULL) == 13);
    /* the three software Opus names sw5_hle.c calls through runtime_symbol must be among them, and none of the 13 is
       answered by sw5_hle.c or ksa_hle.c (an answered name is never listed, so it would only hide a mistake) */
    static const char *const opus[3] = {"_ZN2nn5codec22OpusMultiStreamDecoderC1Ev", "_ZN2nn5codec22OpusMultiStreamDecoderD1Ev", "_ZN2nn5codec39GetOpusMultiStreamDecoderWorkBufferSizeEiiii"};
    for (int i = 0; i < 3; i++) CHECK(sw5_left_on_purpose(opus[i]) == 1 && runtime_override(opus[i]) == NULL);
    static const char *const hid[10] = {
        "_ZN2nn3hid15VibrationPlayerC1Ev", "_ZN2nn3hid15VibrationPlayerD1Ev", "_ZN2nn3hid15VibrationPlayer7SetLoopEb",
        "_ZN2nn3hid15VibrationTargetC1Ev", "_ZN2nn3hid15VibrationTargetD1Ev", "_ZN2nn3hid15VibrationTarget24SetVibrationDeviceHandleERKNS0_21VibrationDeviceHandleE",
        "_ZN2nn3hid23VibrationNodeConnectionC1Ev", "_ZN2nn3hid23VibrationNodeConnectionD1Ev", "_ZN2nn3hid23VibrationNodeConnection7ConnectEPNS0_13VibrationNodeES3_",
        "_ZN2nn3hid20ControllerSupportArg10SetDefaultEv"};
    for (int i = 0; i < 10; i++) CHECK(sw5_left_on_purpose(hid[i]) == 1 && runtime_sw5_override(hid[i]) == NULL && runtime_ksa_override(hid[i]) == NULL);
    CHECK(sw5_left_on_purpose("_ZN2nn5codec30HardwareOpusMultiStreamDecoderC1Ei") == 0);   /* answered: not on the list */
    CHECK(sw5_left_on_purpose("_ZN2nn3hid6detail19SendVibrationValuesEPKNS0_21VibrationDeviceHandleEPKNS0_14VibrationValueEi") == 0);
    CHECK(sw5_left_on_purpose("_ZN5movie6BufferC1Ev") == 0);   /* the movie library is not on it: still [RED] until the movie host */
}

int main(void) {
    char dir[] = "/tmp/sw5_hle_test_XXXXXX"; if (!mkdtemp(dir)) { perror("mkdtemp"); return 2; }
    setenv("TOTK_PROFILE_DIR", dir, 1);   /* account.c's local user file */
    test_race();   /* first: the first calls of the network forms */
    test_names();
    test_chain();
    test_language();
    test_opus();
    test_network();
    test_ngc();
    test_time();
    test_small();
    test_loader();
    char path[96]; snprintf(path, sizeof path, "%s/account.uid", dir); unlink(path); rmdir(dir);
    fprintf(stderr, "%s: %d checks, %d failed\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures != 0;
}
