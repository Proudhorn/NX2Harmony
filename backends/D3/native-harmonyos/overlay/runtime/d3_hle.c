/* Diablo III: Eternal Collection 2.7.7.92380 (v1441792, NintendoSDK 8.2.0, Switch 1 NVN1):
   Host HLE overrides for Simplified Chinese AOC (index 11 = 0x00B), language matching,
   account user selector, and clean offline stubs (friends, ldn, socket, pctl, ec, audio-in). */
#if defined(TOTK_GAME_D3)
#include "runtime.h"
#include "game_data.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

typedef uint32_t Result;
#define RES_OK 0u
#define RES_FAIL 0x2A2u

#define D3_SAY_MAX 24
#define d3_log(...) do { static _Atomic unsigned said_; if (atomic_fetch_add(&said_, 1) < D3_SAY_MAX) { fprintf(stderr, "[d3-hle] " __VA_ARGS__); fputc('\n', stderr); } } while (0)

extern void hle_bind_system_event(void *ev, int autoclear);
extern void hle_signal_system_event(void *ev);

/* ---------- AOC: Simplified Chinese Language Pack (01001B300B9BF00B, index 11 = 0x00B) ---------- */
#define D3_ZHCN_AOC_INDEX 11

int runtime_d3_aoc_available(void) {
    static _Atomic int cached = -1;
    int v = atomic_load_explicit(&cached, memory_order_relaxed);
    if (v >= 0) return v;
    char p[4096];
    runtime_game_data_path("aoc_00B/ztCN_Common.cpk", p, sizeof p);
    struct stat st;
    v = (stat(p, &st) == 0 && S_ISREG(st.st_mode)) ? 1 : 0;
    fprintf(stderr, "[d3-hle] AOC 00B (Simplified Chinese) %s: %s\n", v ? "AVAILABLE" : "not found", p);
    atomic_store_explicit(&cached, v, memory_order_relaxed);
    return v;
}

static int d3_aoc_count(void) {
    int n = runtime_d3_aoc_available() ? 1 : 0;
    d3_log("aoc::CountAddOnContent() -> %d", n);
    return n;
}

static int d3_aoc_list(int *out, int offset, int count) {
    if (!runtime_d3_aoc_available() || offset > 0 || count <= 0 || !out) {
        d3_log("aoc::ListAddOnContent(offset=%d, count=%d) -> 0", offset, count);
        return 0;
    }
    out[0] = D3_ZHCN_AOC_INDEX;
    d3_log("aoc::ListAddOnContent(offset=%d, count=%d) -> 1 [index=%d]", offset, count, D3_ZHCN_AOC_INDEX);
    return 1;
}

static void d3_aoc_event(void *ev) {
    if (ev) hle_bind_system_event(ev, 1);
    d3_log("aoc::GetAddOnContentListChangedEvent() -> bound SystemEvent");
}

static void d3_bind_style_event(const uint32_t *id, void *ev, int clear) {
    hle_bind_system_event(ev, clear);
    hle_signal_system_event(ev);
    d3_log("hid::BindNpadStyleSetUpdateEvent(id=%u) -> bound & signaled", id ? *id : 0);
}

/* ---------- settings: LanguageCode == Language (treats zh-Hans and zh-CN as equivalent) ---------- */
static const char *const d3_lang_codes[] = {
    "ja", "en-US", "fr", "de", "it", "es", "zh-CN", "ko", "nl", "pt", "ru", "zh-TW",
    "en-GB", "fr-CA", "es-419", "zh-Hans", "zh-Hant", "pt-BR"
};

static uint64_t d3_lang_make(int32_t lang) {
    char out[8] = {0};
    if ((uint32_t)lang < sizeof d3_lang_codes / sizeof *d3_lang_codes)
        strncpy(out, d3_lang_codes[lang], sizeof out);
    uint64_t v;
    memcpy(&v, out, sizeof v);
    return v;
}

static int d3_is_zh_hans(const char *c) {
    return c && (!strncmp(c, "zh-Hans", 8) || !strncmp(c, "zh-CN", 8));
}

static int d3_is_zh_hant(const char *c) {
    return c && (!strncmp(c, "zh-Hant", 8) || !strncmp(c, "zh-TW", 8));
}

static unsigned d3_lang_matches(int32_t lang, const char *code) {
    if (!code || (uint32_t)lang >= sizeof d3_lang_codes / sizeof *d3_lang_codes) return 0;
    if ((lang == 6 || lang == 15) && d3_is_zh_hans(code)) return 1;
    if ((lang == 11 || lang == 16) && d3_is_zh_hant(code)) return 1;
    uint64_t want = d3_lang_make(lang);
    return !memcmp(&want, code, sizeof want);
}

static unsigned d3_lang_eq_code(const int32_t *lang, const char *code) {
    unsigned r = lang ? d3_lang_matches(*lang, code) : 0;
    if (r) d3_log("lang compare: lang=%d == \"%.7s\" -> 1", lang ? *lang : -1, code ? code : "");
    return r;
}

static unsigned d3_code_eq_lang(const char *code, const int32_t *lang) {
    unsigned r = lang ? d3_lang_matches(*lang, code) : 0;
    if (r) d3_log("lang compare: \"%.7s\" == lang=%d -> 1", code ? code : "", lang ? *lang : -1);
    return r;
}

/* ---------- account: auto-select local user, cleanly offline for NSA ---------- */
static Result d3_show_user_selector(uint64_t *out_uid, const void *settings) {
    (void)settings;
    if (out_uid) runtime_account_uid(out_uid);
    d3_log("account::ShowUserSelector -> local user selected");
    return RES_OK;
}

static Result d3_nsa_available(uint8_t *out, const void *handle) {
    (void)handle;
    if (out) *out = 0;
    return RES_OK;
}

static Result d3_nsa_ensure(const void *handle) { (void)handle; return RES_FAIL; }
static Result d3_nsa_license(const void *handle) { (void)handle; return RES_FAIL; }

/* ---------- pctl / ec / nfp / web / audio-in / friends / ldn / socket offline stubs ---------- */
static void d3_noop(void) {}
static Result d3_ok(void) { return RES_OK; }
static Result d3_fail(void) { return RES_FAIL; }
static int d3_zero(void) { return 0; }
static uint8_t d3_true(void) { return 1; }

static int d3_list_audio_ins(void *infos, int count) { (void)infos; (void)count; return 0; }
static Result d3_open_audio_in(void *a, const char *n, const void *p) { (void)a; (void)n; (void)p; return RES_FAIL; }

static void d3_friends_notif_ctor(void *self) { if (self) memset(self, 0, 0x40); }
static Result d3_friends_notif_init(void *self, const void *uid) { (void)self; (void)uid; return RES_OK; }
static Result d3_friends_notif_pop(void *self, void *out) { (void)self; (void)out; return RES_FAIL; }
static void d3_friends_notif_fin(void *self) { (void)self; }
static Result d3_friends_update(void *f, const void *uid, const void *ids, int count) {
    (void)f; (void)uid; (void)ids; (void)count; return RES_FAIL;
}
static Result d3_friends_async_cancel(void *self) { (void)self; return RES_OK; }
static Result d3_friends_async_result(const void *self) { (void)self; return RES_FAIL; }

static uint32_t d3_ldn_make_ipv4(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
    return ((uint32_t)a << 24) | ((uint32_t)b << 16) | ((uint32_t)c << 8) | (uint32_t)d;
}
static uint8_t d3_ldn_ipv4_eq(uint32_t a, uint32_t b) { return a == b; }
static Result d3_ldn_get_net_info(void *info, void *updates, int count) {
    (void)info; (void)updates; (void)count; return RES_FAIL;
}

static void *d3_gethostbyname(const char *name) { (void)name; return NULL; }
static int d3_select(int nfds, void *r, void *w, void *e, void *tv) {
    (void)nfds; (void)r; (void)w; (void)e; (void)tv; return 0;
}
static const char *d3_inet_ntoa(uint32_t in_addr_val) {
    static _Thread_local char buf[32];
    struct in_addr a;
    a.s_addr = in_addr_val;
    return inet_ntop(AF_INET, &a, buf, sizeof buf) ? buf : "0.0.0.0";
}
static int d3_inet_pton(int af, const char *src, void *dst) {
    int host_af = (af == 2) ? AF_INET : (af == 10 || af == 28) ? AF_INET6 : af;
    return inet_pton(host_af, src, dst);
}
static uint32_t d3_ntohl(uint32_t v) { return ntohl(v); }
static uint16_t d3_htons(uint16_t v) { return htons(v); }
static uint16_t d3_ntohs(uint16_t v) { return ntohs(v); }

void *runtime_d3_override(const char *name) {
    static const struct { const char *name; void *fn; } map[] = {
        /* AOC (Simplified Chinese language pack index 11) */
        {"_ZN2nn3aoc17CountAddOnContentEv", d3_aoc_count},
        {"_ZN2nn3aoc16ListAddOnContentEPiii", d3_aoc_list},
        {"_ZN2nn3aoc31GetAddOnContentListChangedEventEPNS_2os11SystemEventE", d3_aoc_event},
        /* HID extras */
        {"_ZN2nn3hid27BindNpadStyleSetUpdateEventERKjPNS_2os15SystemEventTypeENS3_14EventClearModeE", d3_bind_style_event},
        {"_ZN2nn3hid24ShowControllerStrapGuideEv", d3_ok},
        /* Language comparison */
        {"_ZN2nn8settings12LanguageCode4MakeENS0_8LanguageE", d3_lang_make},
        {"_ZN2nn8settingseqERKNS0_8LanguageERKNS0_12LanguageCodeE", d3_lang_eq_code},
        {"_ZN2nn8settingseqERKNS0_12LanguageCodeERKNS0_8LanguageE", d3_code_eq_lang},
        /* Account */
        {"_ZN2nn7account16ShowUserSelectorEPNS0_3UidERKNS0_21UserSelectionSettingsE", d3_show_user_selector},
        {"_ZN2nn7account32IsNetworkServiceAccountAvailableEPbRKNS0_10UserHandleE", d3_nsa_available},
        {"_ZN2nn7account36EnsureNetworkServiceAccountAvailableERKNS0_10UserHandleE", d3_nsa_ensure},
        {"_ZN2nn7account40ShowLicenseRequirementsForNetworkServiceERKNS0_10UserHandleE", d3_nsa_license},
        /* eShop / Parental Controls / NFP */
        {"_ZN2nn2ec24ShowShopAddOnContentListENS_13ApplicationIdERKNS_7account10UserHandleE", d3_noop},
        {"_ZN2nn4pctl32CheckFreeCommunicationPermissionEb", d3_true},
        {"_ZN2nn3nfp13StartRestorerEPNS0_12DeviceHandleERKNS0_24AmiiboSettingsStartParamERKNS0_7TagInfoE", d3_fail},
        {"_ZN2nn3nfp19StartGameDataEraserEPNS0_12DeviceHandleERKNS0_24AmiiboSettingsStartParamERKNS0_7TagInfoE", d3_fail},
        {"_ZN2nn3nfp29StartNicknameAndOwnerSettingsEPNS0_12DeviceHandleEPbPNS0_12RegisterInfoERKNS0_24AmiiboSettingsStartParamERKNS0_7TagInfoE", d3_fail},
        /* AudioIn (no mic) */
        {"_ZN2nn5audio12ListAudioInsEPNS0_11AudioInInfoEi", d3_list_audio_ins},
        {"_ZN2nn5audio11OpenAudioInEPNS0_7AudioInEPKcRKNS0_16AudioInParameterE", d3_open_audio_in},
        {"_ZN2nn5audio12StartAudioInEPNS0_7AudioInE", d3_fail},
        {"_ZN2nn5audio11StopAudioInEPNS0_7AudioInE", d3_noop},
        {"_ZN2nn5audio12CloseAudioInEPNS0_7AudioInE", d3_noop},
        /* Friends offline */
        {"_ZN2nn7friends17NotificationQueueC1Ev", d3_friends_notif_ctor},
        {"_ZN2nn7friends17NotificationQueue10InitializeERKNS_7account3UidE", d3_friends_notif_init},
        {"_ZN2nn7friends17NotificationQueue3PopEPNS0_16NotificationInfoE", d3_friends_notif_pop},
        {"_ZN2nn7friends17NotificationQueue8FinalizeEv", d3_friends_notif_fin},
        {"_ZN2nn7friends16UpdateFriendInfoEPNS0_6FriendERKNS_7account3UidEPKNS3_23NetworkServiceAccountIdEi", d3_friends_update},
        {"_ZN2nn7friends18ShowUserDetailInfoERKNS_7account3UidERKNS1_23NetworkServiceAccountIdERKNS0_15InAppScreenNameESA_", d3_fail},
        {"_ZN2nn7friends12AsyncContext6CancelEv", d3_friends_async_cancel},
        {"_ZNK2nn7friends12AsyncContext9GetResultEv", d3_friends_async_result},
        /* LDN helpers */
        {"_ZN2nn3ldn15MakeIpv4AddressEhhhh", d3_ldn_make_ipv4},
        {"_ZN2nn3ldneqENS0_11Ipv4AddressES1_", d3_ldn_ipv4_eq},
        {"_ZN2nn3ldn14GetNetworkInfoEPNS0_11NetworkInfoEPNS0_16NodeLatestUpdateEi", d3_ldn_get_net_info},
        /* Socket helpers */
        {"_ZN2nn6socket13GetHostByNameEPKc", d3_gethostbyname},
        {"_ZN2nn6socket6SelectEiP6fd_setS2_S2_P7timeval", d3_select},
        {"_ZN2nn6socket8InetNtoaE7in_addr", d3_inet_ntoa},
        {"_ZN2nn6socket8InetPtonEiPKcPv", d3_inet_pton},
        {"_ZN2nn6socket9InetNtohlEj", d3_ntohl},
        {"nnsocketInetHtons", d3_htons},
        {"nnsocketInetNtohs", d3_ntohs},
        /* Web applet */
        {"_ZN2nn3web14ShowWebPageArgC1EPKc", d3_noop},
        {"_ZN2nn3web18WebPageReturnValueC1Ev", d3_noop},
        /* OE extras */
        {"_ZN2nn2oe17FinishStartupLogoEv", d3_noop},
        {"_ZN2nn2oe25TryPopNotificationMessageEPj", d3_zero},
    };
    for (size_t i = 0; i < sizeof map / sizeof *map; i++) {
        if (!strcmp(name, map[i].name)) return map[i].fn;
    }
    return NULL;
}
#endif /* TOTK_GAME_D3 */
