/* Stand-ins for the SetShaders control-section copy test (sw5_setshaders_test.inc). run_sw5_host.py writes
   sw5_setshaders_test.c: this header, then hle_nvn.c's SW5 block (the sw5_ctl copies and the three program entry points
   nvnProgramInitialize, nvnProgramFinalize, nvnProgramSetShaders, from "#if defined(TOTK_GAME_SW5)" before sw5_ctl to the
   end of nvnProgramSetShaders) and vk_shader.c's ctl_key_len, both cut out as they are, then the checks.
   The stand-ins log events (D drain, R table release, F free) and stand for vk_shader.c's table of prepared programs
   (g_progs): prepare() keeps a program's control pointers as prog_of does at the first prepare, every drain (a queued
   replay) and every release reads through them, so a copy freed while still in the table is ASan's heap-use-after-free
   as well as an order failure. */
#define TOTK_GAME_SW5 1
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct { uint64_t data; const void *control; } NVNshaderData;
typedef struct { uint32_t magic, nstage; NVNshaderData sd[6]; uint64_t serial; } prog_t;   /* gfx/nvn/nvn_obj.h:65 */
typedef struct NVNprogram NVNprogram; typedef struct NVNdevice NVNdevice; typedef int NVNboolean;
#define NVN(name, ret, ...) static ret name(__VA_ARGS__)
#define MAGIC(a, b, c, d) ((uint32_t)(a) | (uint32_t)(b) << 8 | (uint32_t)(c) << 16 | (uint32_t)(d) << 24)
#define NVN_BLOCKING() do { } while (0)
#define OLOG(...) do { } while (0)
#define die(...) do { fprintf(stderr, __VA_ARGS__); abort(); } while (0)
#define LOG(...) do { fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } while (0)
static char ev[4096]; static int nev;
static void ev_add(char c) { if (nev < (int)sizeof ev - 1) { ev[nev++] = c; ev[nev] = 0; } }
static void ev_reset(void) { nev = 0; ev[0] = 0; }
static int drains, releases;
static void x_drain_replay(void);
static void x_drain(void) { drains++; ev_add('D'); x_drain_replay(); }
static uint64_t g_serial = 100;
static uint64_t nvn_new_serial(void) { return ++g_serial; }
typedef struct { uint64_t serial; const uint8_t *ctl[6]; int used; } tprog;
static tprog g_tab[256];
static volatile unsigned g_sink;
static void tab_read(const tprog *t) { for (int i = 0; i < 6; i++) { const volatile uint8_t *c = t->ctl[i]; if (!c) continue; unsigned s = 0; for (int k = 0; k < 0x7cc; k++) s += c[k]; g_sink += s; } }
static void prepare(const prog_t *p) {   /* vk_shader.c prog_of at the first prepare: the table keeps the control pointers */
    tprog *t = NULL;
    for (int i = 0; i < 256 && !t; i++) if (g_tab[i].used && g_tab[i].serial == p->serial) t = &g_tab[i];
    for (int i = 0; i < 256 && !t; i++) if (!g_tab[i].used) t = &g_tab[i];
    if (!t) abort();
    memset(t, 0, sizeof *t); t->used = 1; t->serial = p->serial;
    for (uint32_t i = 0; i < p->nstage && i < 6; i++) t->ctl[i] = p->sd[i].control;
}
static int tab_has(uint64_t serial) { for (int i = 0; i < 256; i++) if (g_tab[i].used && g_tab[i].serial == serial) return 1; return 0; }
static void x_drain_replay(void) { for (int i = 0; i < 256; i++) if (g_tab[i].used) tab_read(&g_tab[i]); }
static void mtl_prog_release(prog_t *p) {   /* vk_shader.c: if (!p->serial) return; nvn_hm_del(&g_progs, &p->serial) */
    if (!p->serial) return;
    releases++; ev_add('R');
    for (int i = 0; i < 256; i++) if (g_tab[i].used && g_tab[i].serial == p->serial) { tab_read(&g_tab[i]); g_tab[i].used = 0; }
}
static void test_free(void *p) { if (p) ev_add('F'); free(p); }
#define free(p) test_free(p)
