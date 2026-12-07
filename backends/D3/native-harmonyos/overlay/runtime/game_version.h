/* Version-specific main offsets matched against original NSO code.
   Instruction guards remain mandatory; 1.4.3 also has new SDK modules.
   A new version's block: scripts/map_version_sites.py --from v112 --to <version> --header. */
#pragma once
#define GAME_ADDR_JOIN(x) GAME_ADDR_##x
#define GAME_ADDR(x) GAME_ADDR_JOIN(x)
/* Samurai Warriors 5 (TOTK_GAME_SW5, SDK 10.6.0) takes loader.c's 5-argument nn::init::Start branch: its sdk exports only
   _ZN2nn4init5StartEmmPFvvES2_S2_ (sdk+0x2a4420; docs/DESIGN-SW5.md section 1 and S5). GAME_INIT_START4 would pick the
   4-argument branch, whose required("_ZN2nn4init5StartEmmPFvvES2_") stops the boot (loader.c:886, :264). It does need
   the other two umbrella macros from the build's command line, GAME_SDK_OLD (SDK <= 10) and GAME_MOVIE_HOST (ksa_movie.c's
   movie::Decoder host; docs/DESIGN-SW5.md 4.2, the SW5 vdef, and 6 step 7, its DEFS): a build that lacks one would
   compile the newer SDK's forms or no movie host and only fail on the phone. The same checks are in nvn/game_ns2_epd.h
   for the files that include that header instead of this one. */
#if defined(TOTK_GAME_SW5) && defined(GAME_INIT_START4)
#error "TOTK_GAME_SW5 must not define GAME_INIT_START4: the SW5 sdk exports only the 5-argument nn::init::Start"
#endif
#if defined(TOTK_GAME_SW5) && !(defined(GAME_SDK_OLD) && defined(GAME_MOVIE_HOST))
#error "TOTK_GAME_SW5 needs -DGAME_SDK_OLD=1 -DGAME_MOVIE_HOST=1 from the build (build_ohos.py vdef, prepare_guest.sh DEFS)"
#endif
#if defined(TOTK_GAME_ZA)
/* Pokémon Legends: Z-A 2.0.2 (v393216; the HarmonyOS project LZA): none of Tears of the Kingdom's main
   addresses apply. They are 0 so the shared sources compile; every use is a TOTK-only probe, survey, crash helper or patch
   that the Z-A build does not run (loader.c returns early where a signal handler would read them). */
#define TOTK_GAME_VERSION "2.0.2"
#define TOTK_GAME_DIR "za202"
#define GAME_NAME "Pokémon Legends: Z-A"
#define GAME_FOLDER "LZA"
#define GAME_LOG "lza"
#define GAME_ACTOR_NAME 0
#define GAME_ACTOR_POS 0
#define GAME_ACTOR_ROT 0
#define GAME_ADDR_0x15ecb0c 0
#define GAME_ADDR_0x2aa4fa0 0
#define GAME_ADDR_0x453f648 0
#define GAME_ADDR_0x4663f08 0
#define GAME_ADDR_0x69a18c 0
#define GAME_ADDR_0x7a83f4 0
#define GAME_ADDR_0x7a83f8 0
#define GAME_ADDR_0x7a83fc 0
#define GAME_ADDR_0x7a8400 0
#define GAME_ADDR_0x7a840c 0
#define GAME_ADDR_0x7a8410 0
#define GAME_ADDR_0x8f68b8 0
#define GAME_ADDR_0x8f68bc 0
#define GAME_ADDR_0x8f68cc 0
#define GAME_ADDR_0x8f68d0 0
#define GAME_ADDR_0x8f6c60 0
#define GAME_ADDR_0x8f6c64 0
#define GAME_ADDR_0x8f6c88 0
#define GAME_ADDR_0x8f6cbc 0
#define GAME_ADDR_0x8f6d18 0
#define GAME_ADDR_0x8f6d28 0
#define GAME_ADDR_0x8f6d7c 0
#define GAME_ADDR_0x8f6d98 0
#define GAME_ADDR_0xc630a4 0
#define GAME_ADDR_0xc630a8 0
#define GAME_ADDR_0xc630ac 0
#define GAME_ADDR_0xc630bc 0
#define GAME_ADDR_0xc630c4 0
#define GAME_ADDR_0xc630c8 0
#define GAME_ADDR_0xce3fec 0
#define GAME_ADDR_0xe995c4 0
#define GAME_ADDR_0xe996ac 0
#define GAME_ADDR_0xe996b0 0
#elif defined(TOTK_GAME_KSA)
/* Kirby Star Allies 4.0.0 (01007E3006DDA000, v327680; NintendoSDK 4.4.1, NVN1; the HarmonyOS project KSA,
   docs/DESIGN-KSA.md): three modules main, subsdk0 (NintendoSDK_movie 4.4.1), sdk, the default load order. A Switch 1
   game without GAME_NS2. The code is the build nxnative verified on the Mac as 4.0.0a (same build IDs). None of Tears
   of the Kingdom's main addresses apply: 0, as in the Z-A block; GAME_TOTK is not defined for this game, so the TOTK
   probes, crash fixups and survey are compiled out. Three umbrella macros, all from the build's command line
   (build_ohos.py GAMES["ksa327680"].vdef, prepare_guest.sh's ksa327680 DEFS): GAME_SDK_OLD, the behaviour of SDKs up
   to 10 (nxnative DM_SDK_OLD): NVN API 53.313, the older nvdrv/system-resource answers, the SDK <= 10 forms of the HLE
   takeovers; GAME_INIT_START4, the sdk exports only the 4-argument nn::init::Start (SDK 4.4.1 here; SDK 10.6 already
   has only the 5-argument form, docs/review/p0-gates.md:102,305-310), with TOTK_MAIN_HOST_STACK (loader.c boot);
   GAME_MOVIE_HOST, the movie::Decoder host of ksa_movie.c. None is defined here: eleven gated files include no game
   header (docs/review/p0-gates.md:110-116; docs/DESIGN-SW5.md 4.2), so a definition here would reach only some of the
   files of a build that lacks a flag. Such a build stops at the #error below instead (nvn/game_ns2_epd.h has the same
   check). */
#define TOTK_GAME_VERSION "4.0.0"
#define TOTK_GAME_DIR "ksa327680"
#define GAME_NAME "Kirby Star Allies"
#define GAME_FOLDER "KSA"
#define GAME_LOG "ksa"
#define GAME_TITLE_ID 0x01007e3006dda000ULL
#if defined(TOTK_GAME_KSA) && !(defined(GAME_SDK_OLD) && defined(GAME_INIT_START4) && defined(GAME_MOVIE_HOST))
#error "TOTK_GAME_KSA needs -DGAME_SDK_OLD=1 -DGAME_INIT_START4=1 -DGAME_MOVIE_HOST=1 from the build (build_ohos.py vdef, prepare_guest.sh DEFS)"
#endif
#define GAME_ACTOR_NAME 0
#define GAME_ACTOR_POS 0
#define GAME_ACTOR_ROT 0
#define GAME_ADDR_0x15ecb0c 0
#define GAME_ADDR_0x2aa4fa0 0
#define GAME_ADDR_0x453f648 0
#define GAME_ADDR_0x4663f08 0
#define GAME_ADDR_0x69a18c 0
#define GAME_ADDR_0x7a83f4 0
#define GAME_ADDR_0x7a83f8 0
#define GAME_ADDR_0x7a83fc 0
#define GAME_ADDR_0x7a8400 0
#define GAME_ADDR_0x7a840c 0
#define GAME_ADDR_0x7a8410 0
#define GAME_ADDR_0x8f68b8 0
#define GAME_ADDR_0x8f68bc 0
#define GAME_ADDR_0x8f68cc 0
#define GAME_ADDR_0x8f68d0 0
#define GAME_ADDR_0x8f6c60 0
#define GAME_ADDR_0x8f6c64 0
#define GAME_ADDR_0x8f6c88 0
#define GAME_ADDR_0x8f6cbc 0
#define GAME_ADDR_0x8f6d18 0
#define GAME_ADDR_0x8f6d28 0
#define GAME_ADDR_0x8f6d7c 0
#define GAME_ADDR_0x8f6d98 0
#define GAME_ADDR_0xc630a4 0
#define GAME_ADDR_0xc630a8 0
#define GAME_ADDR_0xc630ac 0
#define GAME_ADDR_0xc630bc 0
#define GAME_ADDR_0xc630c4 0
#define GAME_ADDR_0xc630c8 0
#define GAME_ADDR_0xce3fec 0
#define GAME_ADDR_0xe995c4 0
#define GAME_ADDR_0xe996ac 0
#define GAME_ADDR_0xe996b0 0
#elif defined(TOTK_GAME_SW5)
/* Samurai Warriors 5 1.03 (010089A0117D4000, update v196608; NintendoSDK 10.6.0, NVN1, KTGL; the HarmonyOS project
   SW5, docs/DESIGN-SW5.md 4.4): four modules main, subsdk0 (libglslc, which nothing imports), subsdk1
   (NintendoSDK_movie 10.6.0), sdk, in that load order (runtime/loader.c NM 4, sw5/prepare_runtime_sw5.py). A Switch 1
   game without GAME_NS2 or GAME_TOTK, on Kirby Star Allies' host: GAME_SDK_OLD and GAME_MOVIE_HOST come from the build's
   command line (the checks at the top of this file), GAME_INIT_START4 must not (the sdk exports only the 5-argument
   nn::init::Start). None of Tears of the Kingdom's main addresses apply: 0, as in the Kirby block (docs/review/
   p0-gates.md:144); every use is a TOTK-only probe, survey, crash helper or patch this build compiles out. */
#define TOTK_GAME_VERSION "1.03"   /* the NACP display version (docs/DESIGN-SW5.md section 1) */
#define TOTK_GAME_DIR "sw5196608"   /* runtime-tables.bin marks 8 bytes of it ("sw519660"; loader.c compares 8) */
#define GAME_NAME "Samurai Warriors 5"
#define GAME_FOLDER "SW5"
#define GAME_LOG "sw5"
#define GAME_TITLE_ID 0x010089a0117d4000ULL
#define GAME_ACTOR_NAME 0
#define GAME_ACTOR_POS 0
#define GAME_ACTOR_ROT 0
#define GAME_ADDR_0x15ecb0c 0
#define GAME_ADDR_0x2aa4fa0 0
#define GAME_ADDR_0x453f648 0
#define GAME_ADDR_0x4663f08 0
#define GAME_ADDR_0x69a18c 0
#define GAME_ADDR_0x7a83f4 0
#define GAME_ADDR_0x7a83f8 0
#define GAME_ADDR_0x7a83fc 0
#define GAME_ADDR_0x7a8400 0
#define GAME_ADDR_0x7a840c 0
#define GAME_ADDR_0x7a8410 0
#define GAME_ADDR_0x8f68b8 0
#define GAME_ADDR_0x8f68bc 0
#define GAME_ADDR_0x8f68cc 0
#define GAME_ADDR_0x8f68d0 0
#define GAME_ADDR_0x8f6c60 0
#define GAME_ADDR_0x8f6c64 0
#define GAME_ADDR_0x8f6c88 0
#define GAME_ADDR_0x8f6cbc 0
#define GAME_ADDR_0x8f6d18 0
#define GAME_ADDR_0x8f6d28 0
#define GAME_ADDR_0x8f6d7c 0
#define GAME_ADDR_0x8f6d98 0
#define GAME_ADDR_0xc630a4 0
#define GAME_ADDR_0xc630a8 0
#define GAME_ADDR_0xc630ac 0
#define GAME_ADDR_0xc630bc 0
#define GAME_ADDR_0xc630c4 0
#define GAME_ADDR_0xc630c8 0
#define GAME_ADDR_0xce3fec 0
#define GAME_ADDR_0xe995c4 0
#define GAME_ADDR_0xe996ac 0
#define GAME_ADDR_0xe996b0 0
#elif defined(TOTK_GAME_D3)
/* Diablo III: Eternal Collection 2.7.7.92380 (01001B300B9BE000, update v1441792, NintendoSDK 8.2.0, Switch 1 NVN1):
   Two modules (main, sdk), 4-argument nn::init::Start (-DGAME_SDK_OLD=1 -DGAME_INIT_START4=1), no nn::movie. */
#define TOTK_GAME_VERSION "2.7.7.92380"
#define TOTK_GAME_DIR "d31441792"
#define GAME_NAME "Diablo III: Eternal Collection"
#define GAME_FOLDER "D3"
#define GAME_LOG "d3"
#define GAME_TITLE_ID 0x01001b300b9be000ULL
#define GAME_ACTOR_NAME 0
#define GAME_ACTOR_POS 0
#define GAME_ACTOR_ROT 0
#define GAME_ADDR_0x15ecb0c 0
#define GAME_ADDR_0x2aa4fa0 0
#define GAME_ADDR_0x453f648 0
#define GAME_ADDR_0x4663f08 0
#define GAME_ADDR_0x69a18c 0
#define GAME_ADDR_0x7a83f4 0
#define GAME_ADDR_0x7a83f8 0
#define GAME_ADDR_0x7a83fc 0
#define GAME_ADDR_0x7a8400 0
#define GAME_ADDR_0x7a840c 0
#define GAME_ADDR_0x7a8410 0
#define GAME_ADDR_0x8f68b8 0
#define GAME_ADDR_0x8f68bc 0
#define GAME_ADDR_0x8f68cc 0
#define GAME_ADDR_0x8f68d0 0
#define GAME_ADDR_0x8f6c60 0
#define GAME_ADDR_0x8f6c64 0
#define GAME_ADDR_0x8f6c88 0
#define GAME_ADDR_0x8f6cbc 0
#define GAME_ADDR_0x8f6d18 0
#define GAME_ADDR_0x8f6d28 0
#define GAME_ADDR_0x8f6d7c 0
#define GAME_ADDR_0x8f6d98 0
#define GAME_ADDR_0xc630a4 0
#define GAME_ADDR_0xc630a8 0
#define GAME_ADDR_0xc630ac 0
#define GAME_ADDR_0xc630bc 0
#define GAME_ADDR_0xc630c4 0
#define GAME_ADDR_0xc630c8 0
#define GAME_ADDR_0xce3fec 0
#define GAME_ADDR_0xe995c4 0
#define GAME_ADDR_0xe996ac 0
#define GAME_ADDR_0xe996b0 0
#elif defined(TOTK_GAME_MKW)
/* Mario Kart World (0400C3F00006E000) 1.8.0, v917504 (SDK 21.4.0 for the Switch 2, NVN2; the HarmonyOS project
   MKW, docs/DESIGN-MKW.md 4.2): four modules main, subsdk0 (NintendoSDK movie 21.4.0), subsdk1 (nn::ecli, the
   Mono runtime: linked, never started, docs/review/sdk21-and-mono.md 4), sdk, in that load order (runtime/loader.c NM 4;
   assets/expected-mkw-v917504.json). A Switch 2 game (GAME_NS2) on Ocarina of Time's host. Checked before the OoT block,
   so this block wins should a build ever define both. None of Tears of the Kingdom's main addresses apply: 0, as in the
   OoT block; every use is a TOTK-only probe, survey, crash helper or patch this build does not run (loader.c compiles
   the startup checkpoint and the frame-end pair out for this game). */
#ifndef GAME_NS2
#define GAME_NS2 1
#endif
#define GAME_TITLE_ID 0x0400c3f00006e000ULL
#define TOTK_GAME_VERSION "917504"
#define TOTK_GAME_DIR "mkw917504"   /* runtime-tables.bin marks 8 bytes of it ("mkw91750"; loader.c compares 8) */
#define GAME_NAME "Mario Kart World"
#define GAME_FOLDER "MKW"
#define GAME_LOG "mkw"
#define GAME_ACTOR_NAME 0
#define GAME_ACTOR_POS 0
#define GAME_ACTOR_ROT 0
#define GAME_ADDR_0x15ecb0c 0
#define GAME_ADDR_0xe995c4 0
#define GAME_ADDR_0xe996ac 0
#define GAME_ADDR_0xe996b0 0
#define GAME_ADDR_0x2aa4fa0 0
#define GAME_ADDR_0x453f648 0
#define GAME_ADDR_0x4663f08 0
#define GAME_ADDR_0x69a18c 0
#define GAME_ADDR_0x7a83f4 0
#define GAME_ADDR_0x7a83f8 0
#define GAME_ADDR_0x7a83fc 0
#define GAME_ADDR_0x7a8400 0
#define GAME_ADDR_0x7a840c 0
#define GAME_ADDR_0x7a8410 0
#define GAME_ADDR_0x8f68b8 0
#define GAME_ADDR_0x8f68bc 0
#define GAME_ADDR_0x8f68cc 0
#define GAME_ADDR_0x8f68d0 0
#define GAME_ADDR_0x8f6c60 0
#define GAME_ADDR_0x8f6c64 0
#define GAME_ADDR_0x8f6c88 0
#define GAME_ADDR_0x8f6cbc 0
#define GAME_ADDR_0x8f6d18 0
#define GAME_ADDR_0x8f6d28 0
#define GAME_ADDR_0x8f6d7c 0
#define GAME_ADDR_0x8f6d98 0
#define GAME_ADDR_0xc630a4 0
#define GAME_ADDR_0xc630a8 0
#define GAME_ADDR_0xc630ac 0
#define GAME_ADDR_0xc630bc 0
#define GAME_ADDR_0xc630c4 0
#define GAME_ADDR_0xc630c8 0
#define GAME_ADDR_0xce3fec 0
#elif defined(TOTK_GAME_OOT)
/* The Legend of Zelda: Ocarina of Time (0400486024DEC000), update v131072 (SDK 22.2.8 for the Switch 2, NVN2; modules main,
   subsdk0 (NintendoSDK_movie), sdk; the HarmonyOS project OOT, docs/DESIGN-OOT.md): a Switch 2 game (GAME_NS2)
   on this host, as MacNativeGames' Donkey Kong Bananza and Pokopia blocks (docs/ns2-port.md there). Tears of the Kingdom's
   engine, not its binary: none of TOTK's main addresses apply. They are 0 so the shared sources compile; every use is a
   TOTK-only probe, survey, crash helper or patch that this build does not run (as the Z-A block above). */
#ifndef GAME_NS2
#define GAME_NS2 1
#endif
#define GAME_TITLE_ID 0x0400486024dec000ULL
#define TOTK_GAME_VERSION "131072"
#define TOTK_GAME_DIR "oot131072"
#define GAME_NAME "The Legend of Zelda: Ocarina of Time"
#define GAME_FOLDER "OOT"
#define GAME_LOG "oot"
#define GAME_ACTOR_NAME 0
#define GAME_ACTOR_POS 0
#define GAME_ACTOR_ROT 0
#define GAME_ADDR_0x15ecb0c 0
#define GAME_ADDR_0xe995c4 0
#define GAME_ADDR_0xe996ac 0
#define GAME_ADDR_0xe996b0 0
#define GAME_ADDR_0x2aa4fa0 0
#define GAME_ADDR_0x453f648 0
#define GAME_ADDR_0x4663f08 0
#define GAME_ADDR_0x69a18c 0
#define GAME_ADDR_0x7a83f4 0
#define GAME_ADDR_0x7a83f8 0
#define GAME_ADDR_0x7a83fc 0
#define GAME_ADDR_0x7a8400 0
#define GAME_ADDR_0x7a840c 0
#define GAME_ADDR_0x7a8410 0
#define GAME_ADDR_0x8f68b8 0
#define GAME_ADDR_0x8f68bc 0
#define GAME_ADDR_0x8f68cc 0
#define GAME_ADDR_0x8f68d0 0
#define GAME_ADDR_0x8f6c60 0
#define GAME_ADDR_0x8f6c64 0
#define GAME_ADDR_0x8f6c88 0
#define GAME_ADDR_0x8f6cbc 0
#define GAME_ADDR_0x8f6d18 0
#define GAME_ADDR_0x8f6d28 0
#define GAME_ADDR_0x8f6d7c 0
#define GAME_ADDR_0x8f6d98 0
#define GAME_ADDR_0xc630a4 0
#define GAME_ADDR_0xc630a8 0
#define GAME_ADDR_0xc630ac 0
#define GAME_ADDR_0xc630bc 0
#define GAME_ADDR_0xc630c4 0
#define GAME_ADDR_0xc630c8 0
#define GAME_ADDR_0xce3fec 0
#elif defined(TOTK_GAME_V143)
#define TOTK_GAME_VERSION "1.4.3"
#define TOTK_GAME_DIR "v143"
/* Survey only (world_survey.c): forceSetMatrix found through three 1.2.1 callers that match, the scene slot through its
   singleton getter (same 0x490-byte object); setTransform writes +0x2b4 / +0x2c0 as in 1.2.1. */
#define GAME_ACTOR_NAME 0x218
#define GAME_ACTOR_POS 0x2b4
#define GAME_ACTOR_ROT 0x2c0
#define GAME_ADDR_0x69a18c 0x45ce70
#define GAME_ADDR_0x4663f08 0x3add238
#define GAME_ADDR_0x15ecb0c 0x1bd01c4
#define GAME_ADDR_0x8f6cbc 0x2db2ec
#define GAME_ADDR_0xe995c4 0xbdb48c
#define GAME_ADDR_0x2aa4fa0 0x2bb79f0
#define GAME_ADDR_0x453f648 0x398b348
#elif defined(TOTK_GAME_V112)
#define TOTK_GAME_VERSION "1.1.2"
#define TOTK_GAME_DIR "v112"
#define GAME_ACTOR_NAME 0x218
#define GAME_ACTOR_POS 0x2b4
#define GAME_ACTOR_ROT 0x2c0
#define GAME_ADDR_0x8f6c60 0x8f66e4
#define GAME_ADDR_0x8f6c64 0x8f66e8
#define GAME_ADDR_0x8f6c88 0x8f670c
#define GAME_ADDR_0x8f6d18 0x8f679c
#define GAME_ADDR_0x8f6d28 0x8f67ac
#define GAME_ADDR_0x8f6d7c 0x8f6800
#define GAME_ADDR_0x8f6d98 0x8f681c
#define GAME_ADDR_0x7a83f4 0x7f7a38
#define GAME_ADDR_0x7a83f8 0x7f7a3c
#define GAME_ADDR_0x7a83fc 0x7f7a40
#define GAME_ADDR_0x7a8400 0x7f7a44
#define GAME_ADDR_0x7a840c 0x7f7a50
#define GAME_ADDR_0x7a8410 0x7f7a54
#define GAME_ADDR_0x8f68b8 0x8f633c
#define GAME_ADDR_0x8f68bc 0x8f6340
#define GAME_ADDR_0x8f68cc 0x8f6350
#define GAME_ADDR_0x8f68d0 0x8f6354
#define GAME_ADDR_0xc630bc 0xcdd3e8
#define GAME_ADDR_0xc630c4 0xcdd3f0
#define GAME_ADDR_0xc630c8 0xcdd3f4
#define GAME_ADDR_0xe996ac 0xea7efc
#define GAME_ADDR_0xe996b0 0xea7f00
#define GAME_ADDR_0xc630a4 0xcdd3d0
#define GAME_ADDR_0xc630a8 0xcdd3d4
#define GAME_ADDR_0xc630ac 0xcdd3d8
#define GAME_ADDR_0x69a18c 0x70376c
#define GAME_ADDR_0x15ecb0c 0x1627f10
#define GAME_ADDR_0xe995c4 0xea7e14
#define GAME_ADDR_0x4663f08 0x4725058
#define GAME_ADDR_0x2aa4fa0 0x2b16100
#define GAME_ADDR_0x453f648 0x46129e0
#define GAME_ADDR_0x8f6cbc 0x8f6740
#define GAME_ADDR_0xce3fec 0xbbb4c0   /* trampoline slow-motion check (game_patches.c patch_slowmo_bounce) */
#define GAME_OUTPUT_SHA256 "9a462d32af195b686b39408f451384d36f3571736e6832af4a507dfeb742b173"   /* game_patches.c output sites */
#elif defined(TOTK_GAME_V121)
/* Found from 1.1.2 by scripts/map_version_sites.py --from v112 --to v121 (every original word unchanged). */
#define TOTK_GAME_VERSION "1.2.1"
#define TOTK_GAME_DIR "v121"
#define GAME_ACTOR_NAME 0x218
#define GAME_ACTOR_POS 0x2b4
#define GAME_ACTOR_ROT 0x2c0
#define GAME_ADDR_0x8f6c60 0x8f273c
#define GAME_ADDR_0x8f6c64 0x8f2740
#define GAME_ADDR_0x8f6c88 0x8f2764
#define GAME_ADDR_0x8f6d18 0x8f27f4
#define GAME_ADDR_0x8f6d28 0x8f2804
#define GAME_ADDR_0x8f6d7c 0x8f2858
#define GAME_ADDR_0x8f6d98 0x8f2874
#define GAME_ADDR_0x7a83f4 0x7ede7c
#define GAME_ADDR_0x7a83f8 0x7ede80
#define GAME_ADDR_0x7a83fc 0x7ede84
#define GAME_ADDR_0x7a8400 0x7ede88
#define GAME_ADDR_0x7a840c 0x7ede94
#define GAME_ADDR_0x7a8410 0x7ede98
#define GAME_ADDR_0x8f68b8 0x8f2394
#define GAME_ADDR_0x8f68bc 0x8f2398
#define GAME_ADDR_0x8f68cc 0x8f23a8
#define GAME_ADDR_0x8f68d0 0x8f23ac
#define GAME_ADDR_0xc630bc 0xcc3f68
#define GAME_ADDR_0xc630c4 0xcc3f70
#define GAME_ADDR_0xc630c8 0xcc3f74
#define GAME_ADDR_0xe996ac 0xe7aa3c
#define GAME_ADDR_0xe996b0 0xe7aa40
#define GAME_ADDR_0xc630a4 0xcc3f50
#define GAME_ADDR_0xc630a8 0xcc3f54
#define GAME_ADDR_0xc630ac 0xcc3f58
#define GAME_ADDR_0x69a18c 0x6ba86c
#define GAME_ADDR_0x15ecb0c 0x1622bf0
#define GAME_ADDR_0xe995c4 0xe7a954
#define GAME_ADDR_0x4663f08 0x4728538
#define GAME_ADDR_0x2aa4fa0 0x2b18000
#define GAME_ADDR_0x453f648 0x4615d78
#define GAME_ADDR_0x8f6cbc 0x8f2798
#define GAME_ADDR_0xce3fec 0xbda798
#define GAME_OUTPUT_SHA256 "9a462d32af195b686b39408f451384d36f3571736e6832af4a507dfeb742b173"
#else
#define TOTK_GAME_VERSION "1.0.0"
#define TOTK_GAME_DIR "v0"
#define GAME_ACTOR_NAME 0x210
#define GAME_ACTOR_POS 0x2ac
#define GAME_ACTOR_ROT 0x2b8
#define GAME_ADDR_0x8f6c60 0x8f6c60
#define GAME_ADDR_0x8f6c64 0x8f6c64
#define GAME_ADDR_0x8f6c88 0x8f6c88
#define GAME_ADDR_0x8f6d18 0x8f6d18
#define GAME_ADDR_0x8f6d28 0x8f6d28
#define GAME_ADDR_0x8f6d7c 0x8f6d7c
#define GAME_ADDR_0x8f6d98 0x8f6d98
#define GAME_ADDR_0x7a83f4 0x7a83f4
#define GAME_ADDR_0x7a83f8 0x7a83f8
#define GAME_ADDR_0x7a83fc 0x7a83fc
#define GAME_ADDR_0x7a8400 0x7a8400
#define GAME_ADDR_0x7a840c 0x7a840c
#define GAME_ADDR_0x7a8410 0x7a8410
#define GAME_ADDR_0x8f68b8 0x8f68b8
#define GAME_ADDR_0x8f68bc 0x8f68bc
#define GAME_ADDR_0x8f68cc 0x8f68cc
#define GAME_ADDR_0x8f68d0 0x8f68d0
#define GAME_ADDR_0xc630bc 0xc630bc
#define GAME_ADDR_0xc630c4 0xc630c4
#define GAME_ADDR_0xc630c8 0xc630c8
#define GAME_ADDR_0xe996ac 0xe996ac
#define GAME_ADDR_0xe996b0 0xe996b0
#define GAME_ADDR_0xc630a4 0xc630a4
#define GAME_ADDR_0xc630a8 0xc630a8
#define GAME_ADDR_0xc630ac 0xc630ac
#define GAME_ADDR_0x69a18c 0x69a18c
#define GAME_ADDR_0x15ecb0c 0x15ecb0c
#define GAME_ADDR_0xe995c4 0xe995c4
#define GAME_ADDR_0x4663f08 0x4663f08
#define GAME_ADDR_0x2aa4fa0 0x2aa4fa0
#define GAME_ADDR_0x453f648 0x453f648
#define GAME_ADDR_0x8f6cbc 0x8f6cbc
#define GAME_ADDR_0xce3fec 0xce3fec
#define GAME_OUTPUT_SHA256 "744e6e20f8eeb7b4eec9df6c7297620297b9902ad9c1ee27c47db495c60da472"
#endif
/* Tears of the Kingdom itself (any version): its patch sites, crash fixups and survey. */
#if !defined(GAME_BOTW) && !defined(GAME_NS2) && !defined(TOTK_GAME_KSA) && !defined(TOTK_GAME_SW5) && !defined(TOTK_GAME_D3)   /* SW5: docs/review/p0-gates.md:146 */
#define GAME_TOTK 1
#endif
#ifndef GAME_NAME
#define GAME_NAME "Tears of the Kingdom"   /* window title and menu (game_version.h is per binary) */
#endif
#ifndef GAME_FOLDER
#define GAME_FOLDER "TOTK"   /* the player's data folder under ~/Library/Application Support/MacNativeGames (app/launcher.m) */
#define GAME_LOG "totk"
#endif
