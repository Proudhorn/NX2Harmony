/* GAME_NS2_EPD: a Switch 2 game (GAME_NS2) on Ocarina of Time's NVN2 host, this HarmonyOS stack: The Legend of Zelda:
   Ocarina of Time (TOTK_GAME_OOT) and Mario Kart World (TOTK_GAME_MKW), both Nintendo EPD titles. What OoT brought in
   under TOTK_GAME_OOT for NVN2 and for this platform (NVN's per-stage program binds and the compute program a dispatch
   runs, transform feedback, the rest of the NVN name table and recorded fences, descriptor push, the lazy pools and the
   other memory rules, the timing switches) is this macro's; what is Ocarina of Time's alone (its main addresses, its
   shader keys, its tuned values) stays TOTK_GAME_OOT. docs/review/p1-oot-conditionals.md lists every site and why.
   A header of its own, not runtime/game_version.h (that file holds the game blocks); the files that test the macro
   include it, from third_party/d2r_gfx/gfx/nvn (on every compile's include path, build_ohos.py COMMON). */
#pragma once
#if defined(TOTK_GAME_OOT) || defined(TOTK_GAME_MKW)
#ifndef GAME_NS2_EPD
#define GAME_NS2_EPD 1
#endif
#endif
/* GAME_NVN_EXT: the generic NVN 55 code Z-A brought in for a Switch 1 game on this host (the rest of the NVN name
   table, recorded fences, indirect and multi-draw indirect draws, transform-feedback capture, layered draws through a
   generated geometry shader, stencil-plane views, fragment-stage unbinds): Pokemon Legends Z-A and Kirby Star Allies.
   The sites test defined(GAME_NVN_EXT) || defined(GAME_NS2_EPD); what is Z-A's alone stays TOTK_GAME_ZA. */
#if defined(TOTK_GAME_ZA) || defined(TOTK_GAME_KSA)
#ifndef GAME_NVN_EXT
#define GAME_NVN_EXT 1
#endif
#endif
/* GAME_SDK_OLD: an SDK up to 10 (nxnative DM_SDK_OLD): Kirby Star Allies (4.4.1). Also defined in its game_version.h
   block; here for the graphics files, which include this header rather than game_version.h. */
#if defined(TOTK_GAME_KSA) && !defined(GAME_SDK_OLD)
#define GAME_SDK_OLD 1
#endif
