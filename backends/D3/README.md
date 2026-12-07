# Diablo III: Eternal Collection — HarmonyOS Native Backend (`D3`)

Native AOT-rewritten + HLE + NVN1→Vulkan HarmonyOS backend for **Diablo III: Eternal Collection** (Switch / NS1, Title ID `01001B300B9BE000`, Update `2.7.7.92380` / `v1441792`, optional Simplified Chinese Language Pack AOC `01001B300B9BF00B`), built on top of [NX2Harmony](https://github.com/kongmuqiu/NX2Harmony) (`backends/SW5`), [totk-android](https://github.com/seedds/totk-android), and [nxnative](https://github.com/seedds/nxnative).

> **No game assets, keys, shaders, or signing credentials are included in this repository.** You must supply your own legally dumped Nintendo Switch game files (`Base` + `2.7.7` Update + optional `zh-Hans` AOC DLC) and console keys.

## Verified On-Device Status

- **Device**: Huawei Mate 80 Pro Max (`SGT-AL10`, HarmonyOS API 26, `aarch64`, Maleoon GPU, 16 GB RAM)
- **Performance**: Locked **60.0 FPS** (`p50 16.70 ms`, `0 frames > 33 ms`, GPU `~12.7 ms`, resident `~2.9 GB`)
- **Language**: Full Simplified Chinese (`zh-Hans`) text & voice via mounted AOC `01001B300B9BF00B` (`aoc_11:` -> `game-d3/aoc_00B/ztCN_*.cpk`)
- **Audio**: 6-channel 48 kHz `audout:u` downmixed to stereo via `OHAudio`
- **Controls**: Custom Diablo III touch layout in `entry/src/main/ets/common/GameProfile.ets`

## Key Changes over `backends/SW5`

- **Target & Memory Layout (`d31441792`)**:
  - 2 guest modules (`main`, `sdk`), SDK 8.2.0 (`-DGAME_SDK_OLD=1 -DGAME_INIT_START4=1`)
  - 16 MB `SYSTEM_RESOURCE_BUDGET` (`AllocateAddressRegion`), `APP_POOL_DEFAULT = 0xcd500000ULL`, `depth_mode = zero`
  - Allowed `svcMapMemory` (`stack_move`) to accept RW module `.bss`/`.data` stacks (`overlay/runtime/services.c`)
- **Diablo III HLE (`overlay/runtime/d3_hle.c`, `account.c`, `fs_host.c`)**:
  - `nn::aoc::CountAddOnContent` / `ListAddOnContent` / `GetAddOnContentListChangedEvent` + `M_AOC` mounting for AOC index `11` (`01001B300B9BF00B`)
  - `nn::settings::operator==` matching `zh-Hans` / `zh-CN`
  - `nn::account::OpenPreselectedUser` / `OpenUser` / `ShowUserSelector` (offline local user)
  - `nn::hid::BindNpadStyleSetUpdateEvent` & `ShowControllerStrapGuide`
  - Offline stubs for `ec`, `pctl`, `nfp`, `AudioIn`, `friends`, `ldn`, `socket`, `web`, `oe`
- **NVN1 & Shader Pipeline (`overlay/third_party/d2r_gfx/gfx/nvn/hle_nvn.c`, `overlay/android/gfx/vk_*.c`)**:
  - Per-stage `BindProgram` compositing (`vk_prog_bind_stages`) for Diablo III's single-stage VS/PS programs
  - Control section host copies at `nvnProgramSetShaders`, `nvnCommandBufferSetStencilCullCriteria`, `depth_mode zero`, lazy compressible pools
  - `native-harmonyos/d3/d3_seed.py` (extracts all 1,324 unique shaders from Blizzard's 37 CPKs) + `gen_uint_attr_requests.py` (analyzes SPIR-V `OpBitcast` on `Input` variables to pre-generate all 551 `uint` vertex-attribute variants across all 5 acts)

## Build Pipeline Overview

1. Place your own dumped Base + Update 2.7.7 (and optional `01001B300B9BF00B` Simplified Chinese DLC) plus `prod.keys` / `title.keys` outside the repository.
2. Run the preparation scripts in `native-harmonyos/d3/`:
   - `inspect_d3.py` — extract ExeFS (`main`, `sdk`), control (`icon_SimplifiedChinese.dat`), and optional AOC `00B` CPKs
   - `merge_d3.py` / `merge_d3.sh` — BKTR-merge Base + 2.7.7 RomFS into `romfs.bin` + `runtime-index.bin`
   - `rewrite_d3.py` + `prepare_runtime_d3.py` — rewrite `main` and `sdk` for HarmonyOS musl (`tpidr_el0`), generate `runtime-tables.bin` and `libtotk_guest.so`
   - `d3_seed.py` + `gen_uint_attr_requests.py` + `fill_d3_shaders.sh` — extract, translate, validate (`spirv-val`), optimize (`spirv-opt`), and pack `seed.vkpack` (including all 551 `uint`-attribute 3D vertex shader variants)
3. Build `libtotk_ohos.so`:
   ```powershell
   python native-harmonyos/build_ohos.py --version d31441792 --gpu vk
   ```
4. Configure local DevEco Studio signing (never commit `build-profile.json5` or `.sign/`), then build and push:
   ```powershell
   powershell -ExecutionPolicy Bypass -File native-harmonyos/d3/build_hap_d3.ps1 -Tag d3-v1
   powershell -ExecutionPolicy Bypass -File native-harmonyos/d3/push_d3.ps1 -Hap artifacts/release/d3-v1/d3-harmony-d3-v1-signed.hap
   ```
