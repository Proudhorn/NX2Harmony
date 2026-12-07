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
   The sites test defined(GAME_NVN_EXT) || defined(GAME_NS2_EPD); what is Z-A's alone stays TOTK_GAME_ZA. Samurai
   Warriors 5 too: KTGL interleaves dispatches and draws, and without the compute program's own bind the draws after a
   dispatch are dropped (docs/review/p0-nxnative-ktgl.md:334; docs/review/p0-gates.md:147; docs/DESIGN-SW5.md S4, S16). */
#if defined(TOTK_GAME_ZA) || defined(TOTK_GAME_KSA) || defined(TOTK_GAME_SW5) || defined(TOTK_GAME_D3)
#ifndef GAME_NVN_EXT
#define GAME_NVN_EXT 1
#endif
#endif
/* GAME_SDK_OLD (an SDK up to 10, nxnative DM_SDK_OLD), GAME_INIT_START4 (the sdk exports only the 4-argument
   nn::init::Start) and GAME_MOVIE_HOST (the movie::Decoder host of ksa_movie.c) come only from the build's command line
   (build_ohos.py GAMES vdef, prepare_guest.sh DEFS; docs/DESIGN-SW5.md 4.2), not from a header: eleven gated files
   include no game header (docs/review/p0-gates.md:110-116), so a definition here would reach only some of the files of
   a build that lacks a flag. The graphics files include this header rather than runtime/game_version.h, so the checks
   of game_version.h are repeated here: Kirby Star Allies (SDK 4.4.1) needs all three, Samurai Warriors 5 (SDK 10.6.0,
   only the 5-argument Start: docs/DESIGN-SW5.md section 1 and S5) must not have GAME_INIT_START4 and needs the other
   two (docs/DESIGN-SW5.md 4.2). */
#if defined(TOTK_GAME_KSA) && !(defined(GAME_SDK_OLD) && defined(GAME_INIT_START4) && defined(GAME_MOVIE_HOST))
#error "TOTK_GAME_KSA needs -DGAME_SDK_OLD=1 -DGAME_INIT_START4=1 -DGAME_MOVIE_HOST=1 from the build (build_ohos.py vdef, prepare_guest.sh DEFS)"
#endif
#if defined(TOTK_GAME_SW5) && defined(GAME_INIT_START4)
#error "TOTK_GAME_SW5 must not define GAME_INIT_START4: the SW5 sdk exports only the 5-argument nn::init::Start"
#endif
#if defined(TOTK_GAME_SW5) && !(defined(GAME_SDK_OLD) && defined(GAME_MOVIE_HOST))
#error "TOTK_GAME_SW5 needs -DGAME_SDK_OLD=1 -DGAME_MOVIE_HOST=1 from the build (build_ohos.py vdef, prepare_guest.sh DEFS)"
#endif
