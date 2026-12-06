/* Kirby Star Allies 4.0.0 (v327680, NintendoSDK 4.4.1): the SDK functions its modules reach that this runtime answers on
   the host, beyond what the shared tables already answer (docs/review/sdk4-hle.md findings 16, 17, 20, 21; critic.md
   finding 9). Built for --version ksa327680 only (build_ohos.py); services.c runtime_override asks runtime_ksa_override
   first, so a name answered here wins and NULL leaves it to the rest of the chain. The SDK's own versions would open
   prepo:u, lm, appletOE (the web and strap-guide library applets) or nfp:user through sm, which this runtime does not
   serve, and stop with "IPC service not implemented".
   Behaviour follows seedds/nxnative's takeovers for this build (seedds/nxnative, MIT, 028a263: dm/host/hle_*.c), each
   with its file:line below. The movie::Decoder host (ksa_movie.c) is asked first, through ksa_movie_override. */
#if defined(GAME_SDK_OLD)   /* the SDK <= 10 takeovers (docs/review/p0-gates.md:214; docs/DESIGN-SW5.md 4.3); build_ohos.py GAMES lists the file for Kirby Star Allies: empty for every other game */
#include "runtime.h"
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifdef GAME_SDK_OLD
typedef uint32_t Result;
#define RES_OK 0u
#define RES_FAIL 0x2A2u              /* nxnative's failure for cut features (dm/host/hle.h:14) */
#define RES_NFP_NO_DEVICE 0x8073u    /* nfp module 115, description 64: what applet_host.c's nfp_no_device answers */

#if defined(GAME_MOVIE_HOST)   /* the movie::Decoder host (docs/DESIGN-SW5.md 4.3) */
void *ksa_movie_override(const char *name);   /* ksa_movie.c */
#endif

static void ksa_log(const char *what) { static _Atomic unsigned n; if (atomic_fetch_add(&n, 1) < 64) fprintf(stderr, "[ksa-hle] %s\n", what); }
static void ksa_once(_Atomic int *flag, const char *what) { if (!atomic_exchange(flag, 1)) ksa_log(what); }

/* ---- prepo, err, oe ---- */
/* nxnative hle_offline.c:16: the original connects to the prepo service through sm; play reports stay local here
   (applet_host.c takes PlayReport::Save). */
static Result ksa_prepo_initialize(void) { static _Atomic int once; ksa_once(&once, "prepo::Initialize: play reports stay on the host"); return RES_OK; }
/* subsdk0's movie library reports decoder errors to the error-report service: only logged. */
static Result ksa_multimedia_error(uint32_t result, const void *report) {
    (void)report; static _Atomic unsigned n;
    if (atomic_fetch_add(&n, 1) < 8) fprintf(stderr, "[ksa-hle] err::ReportMultimediaError result %#x (not reported)\n", result);
    return RES_OK;
}
static void ksa_noop(void) {}   /* oe::DisableRecording (nxnative hle_oe.c:254): the host has no system recording */

/* ---- diag: the game's log lines go to the host log (nxnative hle_sdk16.c:336-338) ----
   Only PutImpl, the SDK's output end, is taken over. LogImpl (NN_LOG) stays the SDK's own: it formats in the game's
   memory and hands the text to PutImpl through sdk's PLT, which lands here. A variadic host LogImpl would be unsafe:
   the thunk (loader.c relocate -> hle_stack.S runtime_hle_switch) runs a replacement on the host stack and copies only
   the guest's first 8 stack slots there, so va_arg past them reads the thunk's frame and the host stack's top. */
enum { KSA_GAME_LOG_MAX = 2000 };
static _Atomic unsigned game_lines;
static void ksa_game_line(const char *s, size_t n) {
    while (n && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == '\0')) n--;
    if (!n) return;
    unsigned k = atomic_fetch_add(&game_lines, 1);
    if (k < KSA_GAME_LOG_MAX) fprintf(stderr, "[ksa-game] %.*s\n", (int)n, s);
    else if (k == KSA_GAME_LOG_MAX) fprintf(stderr, "[ksa-game] (further game log lines are not shown)\n");
}
static void ksa_diag_put(const void *meta, const char *s, size_t n) { (void)meta; if (s) ksa_game_line(s, strnlen(s, n)); }

/* nn::diag::GetBacktrace: no frames (nxnative hle_sdk16.c:348 takes it over for every game): the SDK's walk follows the
   frame-pointer chain, which leaves the guest's frames for host ones here. */
static int ksa_backtrace(uint64_t *out, int n) { (void)out; (void)n; return 0; }

/* ---- library applets that do not exist here ---- */
/* The web page applet: it does not run, as if closed at once (nxnative hle_offline.c:188, za_hle.c za_web_page): the
   failure result, the return value left as the game constructed it. */
static Result ksa_web_page(void *rv, const void *arg) { (void)rv; (void)arg; static _Atomic int once; ksa_once(&once, "web::ShowWebPage: no web applet (offline), answered as canceled"); return RES_FAIL; }
/* The controller strap guide: nothing to show, returns at once (nxnative hle_hid.c:850). */
static Result ksa_strap_guide(void) { static _Atomic int once; ksa_once(&once, "hid::ShowControllerStrapGuide: no applet, returns at once"); return RES_OK; }

/* ---- nfp: the calls that need a device handle ----
   applet_host.c's ListDevices finds no NFC device, so the game never holds a handle; should it call these anyway, they
   answer as for a device that is not there (applet_host.c's nfp_no_device, 0x8073), where nxnative (hle_sdk16.c:259-266,
   MIT) answers its one device with "no tag". The SDK 4 two-argument Mount and the application-area calls. */
static _Atomic int nfp_said;
static Result ksa_nfp_no_device(void) { ksa_once(&nfp_said, "nfp: a call that needs a device handle: no NFC device"); return RES_NFP_NO_DEVICE; }
static Result ksa_nfp_get_area(void *buf, uint64_t *size, const void *handle, uint64_t cap) {
    (void)buf; (void)handle; (void)cap; if (size) *size = 0; return ksa_nfp_no_device();
}

/* ---- settings: LanguageCode::Make ----
   In SDK 4.4.1 LanguageCode::Make(Language) is not client code: it goes through detail::MakeLanguageCode to
   CreateSettingsServerProxy and the "set" service (the first boot, ksa-boot1, ended there: main+0x28ac -> sdk
   LanguageCode::Make). The table is public and fixed, in nn::settings::Language order; a LanguageCode is char[8]
   returned by value (nxnative hle_sdk16.c:362-391, MIT). Kirby's other settings import, operator==(LanguageCode,
   LanguageCode), compares bytes. */
static uint64_t ksa_language_code_make(int32_t lang) {
    static const char *const code[] = {"ja", "en-US", "fr", "de", "it", "es", "zh-CN", "ko", "nl", "pt", "ru", "zh-TW",
                                       "en-GB", "fr-CA", "es-419", "zh-Hans", "zh-Hant", "pt-BR"};
    char out[8] = {0};
    if ((uint32_t)lang < sizeof code / sizeof *code) strncpy(out, code[lang], sizeof out);
    uint64_t v; memcpy(&v, out, sizeof v); return v;
}

void *runtime_ksa_override(const char *name) {
#if defined(GAME_MOVIE_HOST)
    { void *movie = ksa_movie_override(name); if (movie) return movie; }
#endif
    static const struct { const char *name; void *fn; } entries[] = {
        {"_ZN2nn8settings12LanguageCode4MakeENS0_8LanguageE", (void *)ksa_language_code_make},
        {"_ZN2nn5prepo10InitializeEv", (void *)ksa_prepo_initialize},
        {"_ZN2nn3err21ReportMultimediaErrorENS_6ResultERKN5movie25MultimediaTelemetryReportE", (void *)ksa_multimedia_error},
        {"_ZN2nn2oe16DisableRecordingEv", (void *)ksa_noop},
        {"_ZN2nn4diag6detail7PutImplERKNS0_11LogMetaDataEPKcm", (void *)ksa_diag_put},
        {"_ZN2nn4diag12GetBacktraceEPmi", (void *)ksa_backtrace},
        {"_ZN2nn3web11ShowWebPageEPNS0_18WebPageReturnValueERKNS0_14ShowWebPageArgE", (void *)ksa_web_page},
        {"_ZN2nn3hid24ShowControllerStrapGuideEv", (void *)ksa_strap_guide},
        {"_ZN2nn3nfp5MountERKNS0_12DeviceHandleENS0_9ModelTypeE", (void *)ksa_nfp_no_device},
        {"_ZN2nn3nfp7UnmountERKNS0_12DeviceHandleE", (void *)ksa_nfp_no_device},
        {"_ZN2nn3nfp21CreateApplicationAreaERKNS0_12DeviceHandleERKNS0_25ApplicationAreaCreateInfoE", (void *)ksa_nfp_no_device},
        {"_ZN2nn3nfp19OpenApplicationAreaERKNS0_12DeviceHandleEj", (void *)ksa_nfp_no_device},
        {"_ZN2nn3nfp18GetApplicationAreaEPvPmRKNS0_12DeviceHandleEm", (void *)ksa_nfp_get_area},
        {"_ZN2nn3nfp18SetApplicationAreaERKNS0_12DeviceHandleEPKvm", (void *)ksa_nfp_no_device},
        {"_ZN2nn3nfp5FlushERKNS0_12DeviceHandleE", (void *)ksa_nfp_no_device},
        {"_ZN2nn3nfp7RestoreERKNS0_12DeviceHandleE", (void *)ksa_nfp_no_device},
        {"_ZN2nn3nfp13GetCommonInfoEPNS0_10CommonInfoERKNS0_12DeviceHandleE", (void *)ksa_nfp_no_device},
        {"_ZN2nn3nfp15GetRegisterInfoEPNS0_12RegisterInfoERKNS0_12DeviceHandleE", (void *)ksa_nfp_no_device},
    };
    for (size_t i = 0; i < sizeof entries / sizeof *entries; i++) if (!strcmp(name, entries[i].name)) return entries[i].fn;
    return NULL;
}
#endif
#endif /* GAME_SDK_OLD */
