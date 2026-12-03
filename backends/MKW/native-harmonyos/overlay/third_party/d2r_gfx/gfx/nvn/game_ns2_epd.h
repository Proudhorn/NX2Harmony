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
