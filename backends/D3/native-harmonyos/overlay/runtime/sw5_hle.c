/* Samurai Warriors 5 1.03 (v196608, NintendoSDK 10.6.0): the SDK functions its modules reach that this runtime answers on
   the host beyond the shared tables, Kirby's SDK <= 10 answers (ksa_hle.c, GAME_SDK_OLD) and the offline chain
   (offline_host.c): docs/DESIGN-SW5.md section 5 (5.3 to 5.12), S8, S10, S12, S13, S23, 5.15 item 3; the import list and
   where each name goes in docs/review/p0-imports.md (RV-I) sections 5.1 to 5.15.
   Built for --version sw5196608 only (build_ohos.py GAMES); the whole file is TOTK_GAME_SW5, so it preprocesses to nothing
   for every other game (docs/DESIGN-SW5.md 4.5). services.c runtime_override asks runtime_sw5_override first, before
   runtime_ksa_override, services.c's own table and the offline chain: a name answered here wins (NULL cannot take a later
   answer back, services.c), and NULL leaves the name to the rest. Two of the answers here must win that way (S23, X20):
   the ngc constructor, which the offline chain answers with an empty function that leaves the object without a vtable
   (offline_host.c "_ZN2nn3ngc15ProfanityFilterC1Ev", nothing), and CheckProfanityWords, which it answers with ngc_check,
   a function without this (offline_host.c ngc_check).
   Behaviour follows seedds/nxnative (MIT, 028a263, dm/host/hle_*.c), each with its file:line below;
   the network stubs are copied from mkw_hle.c (Mario Kart World), whose own sources are the same nxnative files.
   Where a name is answered in two places of this tree with the same behaviour (LanguageCode::Make: ksa_hle.c), this file's
   copy is asked first and the other stays for Kirby; the language table is the system's fixed one.
   67 names. The loader binds a name only through a relocation that names it (loader.c relocate), and 64 of them have one
   in 1.03 (a JUMP_SLOT of main, or an ABS64 of the sdk's ngc vtable). Three have none in any of the five modules (rtld,
   main, sdk, subsdk0, subsdk1: no import, no relocation; only the sdk defines them), so they are never bound in 1.03:
   HardwareOpusMultiStreamDecoderC2Ei, oe::SetCopyrightVisibility and ngc SetMaskMode. They are kept, harmless, as
   nxnative answers them (each marked "not bound in 1.03" below); the review of this step counted the relocations
   (docs/DESIGN-SW5.md section 12, E3). */
#if defined(TOTK_GAME_SW5)   /* the whole file (docs/DESIGN-SW5.md S8, X14) */
#include "runtime.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

typedef uint32_t Result;
#define RES_OK 0u
#define RES_FAIL 0x2A2u   /* nxnative's failure for cut features (dm/host/hle.h:14), as mkw_hle.c and ksa_hle.c answer */

int runtime_module_offset(uint64_t pc, const char **name, uint64_t *off);   /* loader.c: 1 when pc is in a loaded module */

/* Diagnostics: every call site has its own budget of SW5_SAY_MAX lines, as mkw_hle.c's mkw_log. */
#define SW5_SAY_MAX 16
#define sw5_log(...) do { static _Atomic unsigned said_; if (atomic_fetch_add(&said_, 1) < SW5_SAY_MAX) { fprintf(stderr, "[sw5-hle] " __VA_ARGS__); fputc('\n', stderr); } } while (0)

/* A function of the game's own SDK, called from a host answer on the guest thread that called it, as ksa_movie.c calls
   movie:: and nn::os functions (ksa_movie.c md_syms_once, md_event). runtime_symbol finds a module's own definition, never
   a host override (loader.c module_symbol), so this is the SDK's code even for a name some table here answers. */
static void *sw5_sdk(const char *name) {
    void *p = runtime_symbol(name);
    if (!p) { fprintf(stderr, "[sw5-hle] [RED] %s is not in the game's modules\n", name); runtime_fail("sw5_hle.c: an SDK function the host answer calls is missing"); }
    return p;
}

static void sw5_noop(void) {}
static Result sw5_ok(void) { return RES_OK; }
static Result sw5_fail(void) { return RES_FAIL; }
static uint32_t sw5_zero(void) { return 0; }

/* ---------- codec: the hardware Opus multi-stream decoder (docs/DESIGN-SW5.md 5.12, S10, X9) ----------
   HardwareOpusMultiStreamDecoder talks to the hwopus service, which this runtime does not serve (sm stops at an unknown
   service, UP runtime/ipc.c:177-183). Both classes implement one interface, 12 vtable slots matched one by one (RV-I
   5.8; P1a O11), so the hardware object becomes the SDK's software decoder in place, as nxnative does for Hyrule
   Warriors: Age of Calamity on SDK 9.6.0 (dm/host/hle_codec.c:61-68): every later virtual call is the SDK's software
   Opus. P1a O11 (docs/DESIGN-SW5.md 5.12) cleared the size: the software class writes up to +0x37 and reads up to +0x30,
   the hardware object is 0x48 bytes, both of main's two constructions are on the stack in a slot of 0x48 and 0x58; the
   16 bytes [0x38, 0x48) stay as they are. The software vtable comes from the SDK's GOT word for
   _ZTVN2nn5codec22OpusMultiStreamDecoderE, a name no table here answers, so the calls stay the SDK's. The address of
   each object is logged (P5 should see two kinds: the two stack slots). */
typedef void (*sw5_obj_fn)(void *);
typedef uint64_t (*sw5_opus_size_fn)(int, int, int, int);
static void sw5_opus_ctor(void *self, int option) {   /* C1Ei, C2Ei: the same address in the SDK; main imports C1Ei only */
    sw5_log("codec: HardwareOpusMultiStreamDecoder(%d) at %p: the SDK's software OpusMultiStreamDecoder built in place", option, self);
    ((sw5_obj_fn)sw5_sdk("_ZN2nn5codec22OpusMultiStreamDecoderC1Ev"))(self);
}
/* D1Ev: the software destructor (RV-A:371). Both are 4-byte empty functions in SDK 10.6.0 (P1a O11), so this keeps the
   pairing only in case that changes. */
static void sw5_opus_dtor(void *self) { ((sw5_obj_fn)sw5_sdk("_ZN2nn5codec22OpusMultiStreamDecoderD1Ev"))(self); }
/* The 4-argument work buffer size: the software decoder's (nxnative dm/host/hle_codec.c:69-72); the hardware one asks the
   service (RV-I 5.8). */
static uint64_t sw5_opus_size(int rate, int channels, int streams, int stereo) {
    return ((sw5_opus_size_fn)sw5_sdk("_ZN2nn5codec39GetOpusMultiStreamDecoderWorkBufferSizeEiiii"))(rate, channels, streams, stereo);
}

/* ---------- oe (docs/DESIGN-SW5.md 5.6) ----------
   oe::Initialize is answered by services.c with nothing behind it, so the SDK never built its appletOE proxy and these
   SDK versions read a null proxy (RV-I 5.1; Hyrule Warriors: Age of Calamity stops in InitializeCopyrightFrameBuffer,
   NXN dm/games/01002B00111A2000/README.md "Services"). The host has no system capture and never asks the game to exit,
   so each is an empty function: InitializeCopyrightFrameBuffer, SetCopyrightImage, SetCopyrightVisibility (nxnative
   dm/host/hle_oe.c:272-274; main imports the first two; the third only the sdk defines, and no module imports it, so it
   is not bound in 1.03), Enable / DisableScreenShot
   (hle_oe.c:258-259; mkw_hle.c:451), EnableRecording (hle_oe.c:113; mkw_hle.c:452), Enter / LeaveExitRequestHandlingSection
   (hle_sdk16.c:27-28; offline_host.c answers them the same way). DisableRecording is ksa_hle.c's (DESIGN 5.6). */

/* ---------- account (docs/DESIGN-SW5.md 5.4) ----------
   No AsyncContext here ever gets the account service's interface (account.c answers the calls that would set one up; the
   constructor is the SDK's, below, and leaves it null), so the SDK versions of these three, one indirect call each, would
   call through an interface the object does not have (RV-I 5.3). No network service account exists:
   nxnative dm/host/hle_account.c:135, 137-138; mkw_hle.c:121-125. ListAllUsers, the safety net the design lists with
   these (DESIGN 5.4, X18), is account.c's under GAME_SDK_OLD. */
static Result sw5_nsa_available(uint8_t *out, const void *handle) { (void)handle; if (out) *out = 0; return RES_OK; }
static Result sw5_async_has_done(void *self, uint8_t *done) { (void)self; if (done) *done = 1; return RES_OK; }
static Result sw5_async_cancel(void *self) { (void)self; return RES_OK; }
/* AsyncContext's constructor runs the SDK's own (native-harmonyos/sw5/import_coverage_sw5.py rule 4, R16; docs/DESIGN-SW5.md
   5.4). account.c answers it for every game with async_noop, which leaves the object without its vtable pointer, and the
   class has one: _ZTVN2nn7account12AsyncContextE, two slots, D2Ev (account.c's async_noop, bound by name) and D0Ev (the
   sdk's). A delete of a heap AsyncContext calls D0Ev through it. In SDK 10.6.0 the constructor (sdk+0x13520, 24 bytes)
   only stores the vtable's address point at +0 and zeros +8..+0x1f: no call, no svc. With the interface pointer at +0x18
   zero, the sdk's D0Ev skips it and frees the object through operator delete (sdk+0x135f0). The methods main imports stay
   answered as before (account.c: GetSystemEvent, GetResult, D1Ev, D2Ev; above: HasDone, Cancel), and none of them reads
   the object. */
static void sw5_async_ctor(void *self) { ((sw5_obj_fn)sw5_sdk("_ZN2nn7account12AsyncContextC1Ev"))(self); }

/* ---------- err (docs/DESIGN-SW5.md 5.7) ----------
   The error applet would start through the null appletOE proxy (RV-I 5.2). Only logged, as a [RED] line (no applet, the
   game goes on): nxnative dm/host/hle_offline.c:168, 172; mkw_hle.c:476. ShowError(Result) is the shared applet_host.c's. */
static void sw5_show_error(const void *variant) { (void)variant; sw5_log("[RED] the game asks to show an error (ErrorResultVariant): only logged"); }
static void sw5_show_application_error(const void *arg) { (void)arg; sw5_log("[RED] the game asks to show an application error (ApplicationErrorArg): only logged"); }

/* ---------- settings: language codes (docs/DESIGN-SW5.md 5.9, S13, X12) ----------
   All three go to the set service in SDK 10.6.0 (RV-I 5.9). LanguageCode is char[8], returned by value; the table is the
   system's fixed one in nn::settings::Language order (nxnative dm/host/hle_sdk16.c:362-391; ksa_hle.c has the same Make).
   Both operator== do what SDK 10.6.0's own do (sdk+0x35ef90 and sdk+0x35f100, 0x164 bytes each): the Language made into
   its code (the set service's MakeLanguageCode), then the 8 bytes compared, equal only when all 8 are. No other spelling
   of a script counts. services.c tells the game ja for ja and zh-Hant for every other language (S13), what a console
   reports for Traditional Chinese to a title whose NACP has Japanese and TraditionalChinese, and the game compares that
   with Language 16: main+0xf7cd40, the game's initialisation, compares GetDesiredLanguage's code with ja (0) at
   main+0xf7d018, then with TraditionalChinese (16) at main+0xf7d03c (equal: its mode 6). Main's other 46 calls are three
   ladders that stop at the first equal Language: main+0xbd5700 over 0..15 (16 calls of operator==(Language,
   LanguageCode), none equal: 0), main+0xc10f60 and main+0xc9a0b0 over 0..14 (15 calls each of operator==(LanguageCode,
   Language), none equal: 1, which main+0xc9a0b0 makes into the InAppScreenName code it hands friends::AddPlayHistory).
   On the console zh-Hant equals none of them. nxnative's rule (hle_sdk16.c:364-387) also took zh-Hant as Taiwanese (11)
   and zh-TW as TraditionalChinese (16), and zh-CN / zh-Hans the same way: with it the three ladders stopped at 11 where
   the console finds nothing, so it is not taken (docs/review/track-p1rest.md, review item 2; every call and the SDK's
   compare are checked offline by native-harmonyos/sw5/lang_calls_sw5.py). A Language outside the table is unequal to
   everything here (the SDK's MakeLanguageCode fails there and the SDK aborts). */
static const char *const sw5_language_codes[] = {"ja", "en-US", "fr", "de", "it", "es", "zh-CN", "ko", "nl", "pt", "ru", "zh-TW",
                                                 "en-GB", "fr-CA", "es-419", "zh-Hans", "zh-Hant", "pt-BR"};
static uint64_t sw5_language_code_make(int32_t lang) {
    char out[8] = {0};
    if ((uint32_t)lang < sizeof sw5_language_codes / sizeof *sw5_language_codes) strncpy(out, sw5_language_codes[lang], sizeof out);
    uint64_t v; memcpy(&v, out, sizeof v); return v;
}
static unsigned sw5_language_matches(int32_t lang, const char *code) {
    if (!code || (uint32_t)lang >= sizeof sw5_language_codes / sizeof *sw5_language_codes) return 0;
    const uint64_t want = sw5_language_code_make(lang);
    return !memcmp(&want, code, sizeof want);   /* all 8 bytes, as the SDK compares them */
}
/* operator==(Language const&, LanguageCode const&) and operator==(LanguageCode const&, Language const&): bool in w0.
   P5's log check (docs/DESIGN-SW5.md 10 P5 and section 11 #28): one line for each different comparison (the operator,
   the Language, the code's 8 bytes) the first time it is made, operands in the call's order, with the call's number among
   all calls of either operator in the process:
     [sw5-lang] compare <left> <right> -> <0|1> (call <n>)
   a Language as its code and number, zh-Hant(16) (?(n) outside the table), a LanguageCode quoted, "zh-Hant" (its 8 bytes
   at most; a byte outside printable ASCII as \xNN), a null reference as (null). Unequal comparisons have SW5_LANG_MISSES
   lines and equal ones SW5_LANG_HITS lines of their own, so the comparison that decides (the initialisation's
   "zh-Hant" == zh-Hant(16) above) is printed whatever came before it; the three ladders' 31 different unequal ones fit
   in the first budget as well. The last line a budget allows says so; later new comparisons of its kind are not printed. */
#define SW5_LANG_MISSES 32
#define SW5_LANG_HITS 16
typedef struct { uint8_t code_first, has_lang, has_code, pad; int32_t lang; uint8_t code[8]; } sw5_lang_key;   /* no padding */
_Static_assert(sizeof(sw5_lang_key) == 16, "sw5_lang_key: compared with memcmp");
static sw5_lang_key sw5_lang_seen[SW5_LANG_MISSES + SW5_LANG_HITS];
static unsigned sw5_lang_misses, sw5_lang_hits;
static uint64_t sw5_lang_calls;
static pthread_mutex_t sw5_lang_lock = PTHREAD_MUTEX_INITIALIZER;
static void sw5_lang_language(char *out, size_t cap, const int32_t *lang) {
    if (!lang) { snprintf(out, cap, "(null)"); return; }
    const char *code = (uint32_t)*lang < sizeof sw5_language_codes / sizeof *sw5_language_codes ? sw5_language_codes[*lang] : "?";
    snprintf(out, cap, "%s(%d)", code, (int)*lang);
}
static void sw5_lang_code(char *out, size_t cap, const char *code) {
    if (!code) { snprintf(out, cap, "(null)"); return; }
    size_t n = 0;
    out[n++] = '"';
    for (int i = 0; i < 8 && code[i]; i++) {
        unsigned char ch = (unsigned char)code[i];
        n += (size_t)snprintf(out + n, cap - n, ch >= 0x20 && ch < 0x7f && ch != '"' && ch != '\\' ? "%c" : "\\x%02x", ch);
    }
    snprintf(out + n, cap - n, "\"");
}
/* One call of either operator: counts it, and prints its line when the comparison is new and its budget has room. */
static void sw5_lang_note(int code_first, const int32_t *lang, const char *code, unsigned r) {
    sw5_lang_key k;
    memset(&k, 0, sizeof k);
    k.code_first = (uint8_t)code_first; k.has_lang = lang != NULL; k.has_code = code != NULL;
    if (lang) k.lang = *lang;
    if (code) memcpy(k.code, code, sizeof k.code);   /* a LanguageCode is 8 bytes */
    pthread_mutex_lock(&sw5_lang_lock);
    const uint64_t call = ++sw5_lang_calls;
    const unsigned seen = sw5_lang_misses + sw5_lang_hits, budget = r ? SW5_LANG_HITS : SW5_LANG_MISSES;
    unsigned *used = r ? &sw5_lang_hits : &sw5_lang_misses;
    int say = *used < budget;
    for (unsigned i = 0; say && i < seen; i++) if (!memcmp(&sw5_lang_seen[i], &k, sizeof k)) say = 0;
    if (say) { memcpy(&sw5_lang_seen[seen], &k, sizeof k); ++*used; }
    const int last = say && *used == budget;
    pthread_mutex_unlock(&sw5_lang_lock);
    if (!say) return;
    char l[24], c[40];
    sw5_lang_language(l, sizeof l, lang); sw5_lang_code(c, sizeof c, code);
    fprintf(stderr, "[sw5-lang] compare %s %s -> %u (call %llu)%s\n", code_first ? c : l, code_first ? l : c, r, (unsigned long long)call,
            !last ? "" : r ? "; 16 different equal comparisons printed: later new ones are not"
                           : "; 32 different unequal comparisons printed: later new ones are not");
}
_Static_assert(SW5_LANG_HITS == 16 && SW5_LANG_MISSES == 32, "the budgets' last lines name them");
static unsigned sw5_language_is(const int32_t *lang, const char *code) {
    unsigned r = lang ? sw5_language_matches(*lang, code) : 0;
    sw5_lang_note(0, lang, code, r);
    return r;
}
static unsigned sw5_code_is(const char *code, const int32_t *lang) {
    unsigned r = lang ? sw5_language_matches(*lang, code) : 0;
    sw5_lang_note(1, lang, code, r);
    return r;
}

/* ---------- time (docs/DESIGN-SW5.md 5.9) ----------
   ToPosixTime without a rule goes through the time zone service object, which is null after the host's time::Initialize
   (RV-I 5.10). The device's zone through the host's mktime, as nxnative dm/host/hle_time.c:160-167 and ns2_host.c
   to_posix: one answer when the caller has room for one. It must stay the inverse of time_host.c's ToCalendarTime, which
   converts with localtime_r (time_host.c:69), or the two would differ by the zone's offset (timegm would). */
typedef struct { int16_t year; int8_t month, day, hour, minute, second, pad; } sw5_calendar_time;
_Static_assert(sizeof(sw5_calendar_time) == 8, "nn::time::CalendarTime");
static Result sw5_to_posix_time(int *count, int64_t *out, int n, const sw5_calendar_time *ct) {
    if (!ct) { if (count) *count = 0; return RES_OK; }
    struct tm tm = {.tm_year = ct->year - 1900, .tm_mon = ct->month - 1, .tm_mday = ct->day, .tm_hour = ct->hour, .tm_min = ct->minute, .tm_sec = ct->second, .tm_isdst = -1};
    time_t t = mktime(&tm);
    if (count) *count = n > 0;
    if (n > 0 && out) out[0] = (int64_t)t;
    return RES_OK;
}

/* ---------- ngc: the profanity filter (docs/DESIGN-SW5.md 5.9, X20, S23; P1a O12) ----------
   The word list is a system data save the host never mounts (the SDK's Initialize mounts it through fs, P1a O12): nothing
   is profanity, nothing is masked, the content version is 0, destruction has nothing to undo (nxnative
   dm/host/hle_misc.c:124-173). Every method takes this (the offline chain's ngc_check does not, offline_host.c:71).
   P1a O12 found the filter a member (+0x20) of a static holder in main's bss, built by init_array entry 116 before nnMain,
   with no static path to Initialize or to its virtual calls (main reaches only slot 4, MaskProfanityWordsInText(int*,
   char*, unsigned), and only from holder methods nothing reaches); the host vtable stays as the design's safety net.
   The constructor gives the object a host vtable built from the SDK's _ZTVN2nn3ngc15ProfanityFilterE (2 header words,
   9 slots, then a 1 in SDK 10.6.0, P1a O12), slot by slot as nxnative hle_misc.c:144-153 does:
   - a value that is in no loaded module is a host function the loader already put there: the loader relocates every
     slot by name and asks runtime_override first (loader.c relocate), so the slots of the names this file answers
     (D0Ev, GetContentVersion, CheckProfanityWords x3, MaskProfanityWordsInText x3: slots 1-8) hold this file's
     functions, through their host-stack wrappers. They are kept as they are. za_hle.c ngc_vtable instead compares every
     slot with runtime_symbol(name), the SDK's own address, and would put its answer-0 function into slot 4, which does
     not write *masked (P1a O12, its section 3.7 item 2);
   - a value in the vtable's own module is SDK code: matched by address with the class's methods and given this file's
     version (slot 0, relocated by the name D2Ev, has D1Ev's address); a slot no method matches answers 0;
   - a value in another module, or one below 0x10000, ends the table.
   The host functions are wrapped as the loader wraps an override (loader.c relocate, runtime_hle_wrap_named), so a call
   through the table runs on the thread's host stack like a call through any relocated slot. */
static Result sw5_ngc_zero(void) { return RES_OK; }
/* D1Ev, D0Ev, Finalize: nothing to undo. 0 in w0 for Finalize, in case its caller reads an nn::Result (offline_host.c
   answers it with ok_result, nxnative hle_misc.c:173 with void); the destructors return nothing, so it is harmless there. */
static Result sw5_ngc_none(void *self) { (void)self; return RES_OK; }
static Result sw5_ngc_initialize(void *self, void *work, uint64_t size) { (void)self; (void)work; (void)size; return RES_OK; }
static uint32_t sw5_ngc_content_version(void *self) { (void)self; return 0; }
static Result sw5_ngc_check(void *self, uint32_t *masks, uint32_t pattern, const void **words, uint64_t n) {
    (void)self; (void)pattern; (void)words;
    for (uint64_t i = 0; masks && i < n; i++) masks[i] = 0;
    return RES_OK;
}
static Result sw5_ngc_mask(void *self, int *masked, void *text, uint32_t region) { (void)self; (void)text; (void)region; if (masked) *masked = 0; return RES_OK; }
/* SetMaskMode (nxnative hle_misc.c:172): not virtual, and no module of 1.03 imports it, so it is not bound in 1.03 and
   matches no vtable slot; kept with the other methods. */
static void sw5_ngc_mask_mode(void *self, int mode) { (void)self; (void)mode; }
static const struct { const char *name; void *fn; } sw5_ngc_methods[] = {
    {"_ZN2nn3ngc15ProfanityFilterD1Ev", (void *)sw5_ngc_none}, {"_ZN2nn3ngc15ProfanityFilterD0Ev", (void *)sw5_ngc_none},
    {"_ZN2nn3ngc15ProfanityFilter8FinalizeEv", (void *)sw5_ngc_none},
    {"_ZN2nn3ngc15ProfanityFilter10InitializeEPvm", (void *)sw5_ngc_initialize},
    {"_ZN2nn3ngc15ProfanityFilter17GetContentVersionEv", (void *)sw5_ngc_content_version},
    {"_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKcm", (void *)sw5_ngc_check},
    {"_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKtm", (void *)sw5_ngc_check},
    {"_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKDsm", (void *)sw5_ngc_check},
    {"_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPcj", (void *)sw5_ngc_mask},
    {"_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPtj", (void *)sw5_ngc_mask},
    {"_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPDsj", (void *)sw5_ngc_mask},
    {"_ZN2nn3ngc15ProfanityFilter11SetMaskModeENS1_8MaskModeE", (void *)sw5_ngc_mask_mode},
};
enum { SW5_NGC_SLOTS_MAX = 40 };   /* nxnative hle_misc.c:132 */
static void *sw5_ngc_vt[SW5_NGC_SLOTS_MAX + 2];
static int sw5_ngc_slots = -1;     /* the slots built; -1 when the SDK has no table (objects keep none) */
static pthread_once_t sw5_ngc_once = PTHREAD_ONCE_INIT;
static void sw5_ngc_build(void) {
    void **sdk = runtime_symbol("_ZTVN2nn3ngc15ProfanityFilterE");
    const char *mod; uint64_t at;
    if (!sdk || !runtime_module_offset((uint64_t)(uintptr_t)sdk, &mod, &at)) {
        fprintf(stderr, "[sw5-hle] [RED] ngc: the SDK has no ProfanityFilter vtable; objects keep none\n"); return;
    }
    void *zero = runtime_hle_wrap_named((void *)sw5_ngc_zero, "ngc ProfanityFilter vtable: a slot no method matches");
    sw5_ngc_vt[0] = sdk[0]; sw5_ngc_vt[1] = sdk[1];   /* offset to top, type info */
    int n = 0, kept = 0, matched = 0;
    for (; n < SW5_NGC_SLOTS_MAX && (uintptr_t)sdk[2 + n] >= 0x10000; n++) {
        void *v = sdk[2 + n]; const char *where; uint64_t off;
        int in_module = runtime_module_offset((uint64_t)(uintptr_t)v, &where, &off);
        if (!in_module) { sw5_ngc_vt[2 + n] = v; kept++; continue; }   /* bound to the host by name: kept */
        if (strcmp(where, mod)) break;                                 /* another module's code: past this table */
        sw5_ngc_vt[2 + n] = zero;
        for (size_t k = 0; k < sizeof sw5_ngc_methods / sizeof *sw5_ngc_methods; k++)
            if (runtime_symbol(sw5_ngc_methods[k].name) == v) { sw5_ngc_vt[2 + n] = runtime_hle_wrap_named(sw5_ngc_methods[k].fn, sw5_ngc_methods[k].name); matched++; break; }
    }
    sw5_ngc_slots = n;
    fprintf(stderr, "[sw5-hle] ngc: ProfanityFilter host vtable of %d slots (%d bound to the host by name and kept, %d matched to the class's methods, %d answering 0)\n",
            n, kept, matched, n - kept - matched);
}
static void sw5_ngc_ctor(void *self) {
    pthread_once(&sw5_ngc_once, sw5_ngc_build);
    if (!self || sw5_ngc_slots < 0) return;
    void *vt = &sw5_ngc_vt[2];
    memcpy(self, &vt, sizeof vt);
    sw5_log("ngc: ProfanityFilter at %p: host vtable", self);
}

/* ---------- offline network (docs/DESIGN-SW5.md 5.8, S12, X10) ----------
   main links NEX 4.6.4, Pia 5.31 and libcurl (RV-I 5.15): the offline chain answers most of the network surface
   (services.c runtime_offline_override, offline_host.c). Copied from mkw_hle.c:508-530 (Mario Kart World, the same
   behaviour, from nxnative dm/host/hle_net.c and hle_offline.c):
   - ssl's C interface, 21 names (mkw_hle.c:509-516): nnsslInitialize / nnsslFinalize succeed (nxnative hle_net.c:33-34,
     the network library's global init needs them), the rest fail (hle_net.c:222-230), ConnectionGetConnectionId and
     ContextGetContextId included, so nothing reads a connection object that was never made (DESIGN 5.8, R27);
   - ldn, 6 names (mkw_hle.c:526-530): fail, GetDisconnectReason 0 (nxnative hle_offline.c:32-49); ldn::Initialize
     already fails (offline_host.c), so the game keeps to its offline paths;
   - socket::GAIStrError (mkw_hle.c:386, 520; nxnative hle_offline.c:86).
   And 4 names offline_host.c does not have (RV-I 5.15): SDK 10 forms of names it answers, or a sibling of one, answered as
   offline_host.c answers those, through its own entries so that its socket error number stays the one the game reads:
   - nifm::GetCurrentPrimaryIpAddress(in_addr*) (the SDK 10 overload; offline_host.c answers the socket::InAddr one):
     no address (nxnative hle_offline.c:140), offline_host.c's "network unavailable";
   - socket::Fcntl(int, int, ...) (offline_host.c answers the FcntlCommand form with socket_down): -1, ENETDOWN
     (nxnative hle_offline.c:93, hle_net.c:149);
   - nnsocketGetHostByNameWithOptions: no host entry, ENETDOWN (nxnative hle_net.c:191), the error number set by
     offline_host.c's socket_down (its "nnsocketSocket" entry);
   - ldn::GetNetworkConfig: offline_host.c's ldn failure, as its GetNetworkInfo (nxnative hle_offline.c:51). */
static const char *sw5_gai_str(int e) { (void)e; return "network unavailable"; }
static void *sw5_offline(const char *name) {
    void *p = runtime_offline_override(name);
    if (!p) { fprintf(stderr, "[sw5-hle] [RED] offline_host.c does not answer %s\n", name); runtime_fail("sw5_hle.c: an offline_host.c answer is missing"); }
    return p;
}
/* The four offline_host.c entries, looked up once for all four (pthread_once, as the ngc vtable above): the first calls can
   come from several game threads at once (NEX, Pia and curl each run their own), and a plain static pointer filled on first
   use would be a data race in C11 (5.1.2.4) even where an aligned pointer store is atomic on aarch64. */
static struct {
    Result (*ip_unavailable)(void);    /* nifm::GetCurrentPrimaryIpAddress(socket::InAddr*) */
    int (*fcntl_down)(void);           /* socket::Fcntl(int, FcntlCommand, ...): socket_down, -1 and ENETDOWN */
    int (*socket_down)(void);          /* nnsocketSocket: the same socket_down, which sets the socket error number */
    Result (*ldn_unavailable)(void);   /* ldn::GetNetworkInfo */
} sw5_net;
static pthread_once_t sw5_net_once = PTHREAD_ONCE_INIT;
static void sw5_net_resolve(void) {
    sw5_net.ip_unavailable = (Result (*)(void))sw5_offline("_ZN2nn4nifm26GetCurrentPrimaryIpAddressEPNS_6socket6InAddrE");
    sw5_net.fcntl_down = (int (*)(void))sw5_offline("_ZN2nn6socket5FcntlEiNS0_12FcntlCommandEz");
    sw5_net.socket_down = (int (*)(void))sw5_offline("nnsocketSocket");
    sw5_net.ldn_unavailable = (Result (*)(void))sw5_offline("_ZN2nn3ldn14GetNetworkInfoEPNS0_11NetworkInfoE");
}
static void sw5_net_ready(void) { pthread_once(&sw5_net_once, sw5_net_resolve); }
static Result sw5_nifm_primary_ip(uint32_t *address) {
    sw5_net_ready();
    if (address) *address = 0;
    return sw5_net.ip_unavailable();
}
static int sw5_socket_fcntl(int s, int command, ...) {
    (void)s; (void)command;
    sw5_net_ready();
    return sw5_net.fcntl_down();
}
static void *sw5_host_by_name(const char *name, const void *options, uint64_t n) {
    (void)name; (void)options; (void)n;
    sw5_net_ready();
    sw5_net.socket_down();   /* the socket error number: ENETDOWN */
    return NULL;
}
static Result sw5_ldn_network_config(void *out) {
    (void)out;
    sw5_net_ready();
    return sw5_net.ldn_unavailable();
}

void *runtime_sw5_override(const char *name) {
    static const struct { const char *name; void *fn; } entries[] = {
        /* codec (4; C2Ei not bound in 1.03) */
        {"_ZN2nn5codec30HardwareOpusMultiStreamDecoderC1Ei", (void *)sw5_opus_ctor}, {"_ZN2nn5codec30HardwareOpusMultiStreamDecoderC2Ei", (void *)sw5_opus_ctor},
        {"_ZN2nn5codec30HardwareOpusMultiStreamDecoderD1Ev", (void *)sw5_opus_dtor},
        {"_ZN2nn5codec47GetHardwareOpusMultiStreamDecoderWorkBufferSizeEiiii", (void *)sw5_opus_size},
        /* oe (8; SetCopyrightVisibility not bound in 1.03) */
        {"_ZN2nn2oe30InitializeCopyrightFrameBufferEPvm", (void *)sw5_noop}, {"_ZN2nn2oe17SetCopyrightImageEPKvmiiiiNS0_16WindowOriginModeE", (void *)sw5_noop},
        {"_ZN2nn2oe22SetCopyrightVisibilityEb", (void *)sw5_noop},
        {"_ZN2nn2oe16EnableScreenShotEv", (void *)sw5_noop}, {"_ZN2nn2oe17DisableScreenShotEv", (void *)sw5_noop},
        {"_ZN2nn2oe15EnableRecordingEv", (void *)sw5_noop},
        {"_ZN2nn2oe31EnterExitRequestHandlingSectionEv", (void *)sw5_noop}, {"_ZN2nn2oe31LeaveExitRequestHandlingSectionEv", (void *)sw5_noop},
        /* account (4) */
        {"_ZN2nn7account32IsNetworkServiceAccountAvailableEPbRKNS0_10UserHandleE", (void *)sw5_nsa_available},
        {"_ZN2nn7account12AsyncContextC1Ev", (void *)sw5_async_ctor},
        {"_ZN2nn7account12AsyncContext7HasDoneEPb", (void *)sw5_async_has_done}, {"_ZN2nn7account12AsyncContext6CancelEv", (void *)sw5_async_cancel},
        /* err (2) */
        {"_ZN2nn3err9ShowErrorERKNS0_18ErrorResultVariantE", (void *)sw5_show_error},
        {"_ZN2nn3err20ShowApplicationErrorERKNS0_19ApplicationErrorArgE", (void *)sw5_show_application_error},
        /* settings (3) */
        {"_ZN2nn8settings12LanguageCode4MakeENS0_8LanguageE", (void *)sw5_language_code_make},
        {"_ZN2nn8settingseqERKNS0_8LanguageERKNS0_12LanguageCodeE", (void *)sw5_language_is},
        {"_ZN2nn8settingseqERKNS0_12LanguageCodeERKNS0_8LanguageE", (void *)sw5_code_is},
        /* time (1) */
        {"_ZN2nn4time11ToPosixTimeEPiPNS0_9PosixTimeEiRKNS0_12CalendarTimeE", (void *)sw5_to_posix_time},
        /* ngc: the constructor and the 12 method names (13; SetMaskMode not bound in 1.03) */
        {"_ZN2nn3ngc15ProfanityFilterC1Ev", (void *)sw5_ngc_ctor},
        {"_ZN2nn3ngc15ProfanityFilter10InitializeEPvm", (void *)sw5_ngc_initialize}, {"_ZN2nn3ngc15ProfanityFilter8FinalizeEv", (void *)sw5_ngc_none},
        {"_ZN2nn3ngc15ProfanityFilterD1Ev", (void *)sw5_ngc_none}, {"_ZN2nn3ngc15ProfanityFilterD0Ev", (void *)sw5_ngc_none},
        {"_ZN2nn3ngc15ProfanityFilter17GetContentVersionEv", (void *)sw5_ngc_content_version},
        {"_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKcm", (void *)sw5_ngc_check},
        {"_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKtm", (void *)sw5_ngc_check},
        {"_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKDsm", (void *)sw5_ngc_check},
        {"_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPcj", (void *)sw5_ngc_mask},
        {"_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPtj", (void *)sw5_ngc_mask},
        {"_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPDsj", (void *)sw5_ngc_mask},
        {"_ZN2nn3ngc15ProfanityFilter11SetMaskModeENS1_8MaskModeE", (void *)sw5_ngc_mask_mode},
        /* ssl's C interface (21), copied from mkw_hle.c */
        {"nnsslInitialize", (void *)sw5_ok}, {"nnsslFinalize", (void *)sw5_ok},
        {"nnsslConnectionCreate", (void *)sw5_fail}, {"nnsslConnectionDestroy", (void *)sw5_fail}, {"nnsslConnectionDoHandshakeWithCertBuffer", (void *)sw5_fail},
        {"nnsslConnectionGetConnectionId", (void *)sw5_fail}, {"nnsslConnectionGetNextAlpnProto", (void *)sw5_fail}, {"nnsslConnectionGetVerifyCertError", (void *)sw5_fail},
        {"nnsslConnectionPeek", (void *)sw5_fail}, {"nnsslConnectionPending", (void *)sw5_fail}, {"nnsslConnectionRead", (void *)sw5_fail},
        {"nnsslConnectionSetHostName", (void *)sw5_fail}, {"nnsslConnectionSetIoMode", (void *)sw5_fail}, {"nnsslConnectionSetNextAlpnProto", (void *)sw5_fail},
        {"nnsslConnectionSetOption", (void *)sw5_fail}, {"nnsslConnectionSetSessionCacheMode", (void *)sw5_fail}, {"nnsslConnectionSetSocketDescriptor", (void *)sw5_fail},
        {"nnsslConnectionSetVerifyOption", (void *)sw5_fail}, {"nnsslConnectionWrite", (void *)sw5_fail},
        {"nnsslContextDestroy", (void *)sw5_fail}, {"nnsslContextGetContextId", (void *)sw5_fail},
        /* ldn (6), copied from mkw_hle.c */
        {"_ZN2nn3ldn20CreateNetworkPrivateERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_17SecurityParameterERKNS0_10UserConfigEiPKNS0_12AddressEntryE", (void *)sw5_fail},
        {"_ZN2nn3ldn14ConnectPrivateERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_17SecurityParameterERKNS0_10UserConfigEiNS0_13ConnectOptionE", (void *)sw5_fail},
        {"_ZN2nn3ldn14DestroyNetworkEv", (void *)sw5_fail}, {"_ZN2nn3ldn20GetSecurityParameterEPNS0_17SecurityParameterE", (void *)sw5_fail},
        {"_ZN2nn3ldn22SetStationAcceptPolicyENS0_12AcceptPolicyE", (void *)sw5_fail}, {"_ZN2nn3ldn19GetDisconnectReasonEv", (void *)sw5_zero},
        /* socket (1), copied from mkw_hle.c */
        {"_ZN2nn6socket11GAIStrErrorENS0_7AiErrnoE", (void *)sw5_gai_str},
        /* the SDK 10 forms (4), answered as offline_host.c answers the newer ones */
        {"_ZN2nn4nifm26GetCurrentPrimaryIpAddressEP7in_addr", (void *)sw5_nifm_primary_ip},
        {"_ZN2nn6socket5FcntlEiiz", (void *)sw5_socket_fcntl},
        {"nnsocketGetHostByNameWithOptions", (void *)sw5_host_by_name},
        {"_ZN2nn3ldn16GetNetworkConfigEPNS0_13NetworkConfigE", (void *)sw5_ldn_network_config},
    };
    for (size_t i = 0; i < sizeof entries / sizeof *entries; i++) if (!strcmp(name, entries[i].name)) return entries[i].fn;
    return NULL;
}
#endif /* TOTK_GAME_SW5 */
