# SW5 offline BC pack: the builder

Samurai Warriors 5 on HarmonyOS: the phone's GPU (Maleoon 935) has no BC texture formats, so the runtime converts every BC
texture slice it uploads. This folder converts all of them once on the PC instead, into exactly the bytes the phone's
Vulkan image takes, and writes them into one file, `sw5.bcpack`. The runtime (`native-harmonyos/overlay/android/gfx/vk_bcpack.h`,
hooked into `vk_res.c`) looks every BC slice up there by content and copies it, so the phone does no live BC conversion.

- Colour BC (BC1, BC1A, BC2, BC3, BC7) becomes ETC2 RGBA8. For every 4x4 block, the pack keeps the best of three encoders:
  etcpak's full search (`hq`), the phone's own quality 0 (`q0`) and stock quality 1 (`q1`). "Best" means the least
  squared RGB + A error against the phone's BC decode. So no block is worse than what the phone makes live.
- BC4 becomes R8, BC5 becomes RG8 and BC6H_UFLOAT becomes E5B9G9R9. These are decoded by the phone's own code (bcdec,
  `e5_pack`), so they are byte-identical to the phone.

The pack is made from the player's own game files and is game data. It stays in ignored folders on the PC
(`prepared/`) and in the app's sandbox. It never goes into git or onto the network. Nothing in this folder contains
game data: the tests here use generated pictures and random blocks only.

## The one command

From the repository root:

```
python -B native-harmonyos/sw5/bcpack/bcpack.py build
```

It returns 0 only if every step and every self-check passed, and it prints each step's time and the pack's sha256.
`-B` keeps `__pycache__` out of the tree.

You need:

- **Docker** (Docker Desktop on Windows) running, with the image `nativegames-tools:1`. NX2Harmony builds it from
  NativeGames-harmonyos `tools/docker/d2r.Dockerfile`; it is Debian 13 with clang 19, gcc 14 and Python 3.14. Every heavy
  step runs in it.
- **Python 3.8 or later** on the host, standard library only (tested with Windows Python 3.12).
- **The merged RomFS**: `prepared/sw5/romfs/romfs.bin` and `index.json`, the output of the SW5 merge
  (`native-harmonyos/sw5/merge_sw5.py`).
- **The Android port checkout** that the phone build uses (`TOTK_UPSTREAM`; `python native-harmonyos/upstream.py` clones it
  at `native-harmonyos/UPSTREAM_PIN`). It provides `nvn_bcdec.c`, `nvn_bcdec.h`, `bcdec.h` and `nvn_hmap.h`. A phone
  build's staged tree (`artifacts/harmonyos-native/src/games/totk`) also works. A file of `native-harmonyos/overlay/`
  with the same path wins over both, as in `build_ohos.py`.

You do not need the phone, DevEco or the earlier tools in `prepared/sw5/bcpack/`.

## What `build` does

1. **Sync check** (host, under 1 s): `sync_check.py` checks that the converter is still the phone's code:
   - `src/phone_glue.c`'s copies of `etc_band`, `e5_half`, `e5_pack`, `bc6_to_e5` and `vk_fmt_bc_etc` equal the tree's
     `vk_res.c` / `vk_fmt.c`;
   - the lines it depends on are still there;
   - etcpak, `ohos/etc_encode.cpp`, `nvn_bcdec.c/.h` and `bcdec.h` still have the hashes they had when the libraries
     were checked byte-identical to the phone.

   On a change it stops with exit 3 (see "When the phone's code changes").
2. **Census** (Docker): `g1t_scan.py` walks every IDRK entry of the RomFS's data files, parses every G1T texture header
   and writes `census/textures.tsv.gz` (one row per texture). It runs only if that file is missing or the RomFS changed.
   The test is `romfs.bin`'s size and mtime, `index.json`'s sha256 and `g1t_scan.py`'s own hash, kept in
   `census/key.json`. `--recensus` forces it.
3. **libbcx** (Docker): `build_libbcx.sh` compiles the two encoder libraries and two static CLIs from this tree's sources
   (see "Files"). It runs only if `lib/key.json` (the sha256 of every source, plus the image id) differs. `--rebuild-lib`
   forces it.
4. **Sizing probe**: a throwaway container reports Docker's CPUs and MemAvailable. Workers =
   `min(nproc - 1, (MemAvailable - 2 GiB) / 256 MiB)`, and the container's memory is capped at
   `workers x 256 MiB + 2 GiB`. The census uses at most 16 of them.
5. **Builder** (Docker): `bcpack_build.py`.
   - Pass A hashes every slice.
   - The layout fixes the whole file before anything is encoded: header, sorted index, every payload offset. So the
     bytes do not depend on the worker count.
   - Pass B transcodes each unique key once and `pwrite`s it in place.
   - The header goes in last; then the file is renamed from `.tmp`.
6. **sha256** (host): written to `pack/sw5.bcpack.sha256`.
7. **Self-checks** (Docker): `bcpack_check.py`, as before:
   - the independent reader;
   - the manifest against the pack;
   - 500 slices re-derived from the RomFS and hashed in pure Python;
   - the phone's C reader (`vk_bcpack.h` through `src/check_pack.c`, gcc) on those slices at random pitches;
   - 100 decode-class slices equal to the static `bcx-x64-sse41` run directly;
   - 40 ETC2 slices equal to the best of the three candidate CLIs, every block a candidate's, never worse than any
     candidate or than the phone's q0.

   `--no-check` skips them.

`--expect-sha256 HEX` makes the run return 4 if the pack's sha256 differs. An automated driver should use it whenever it
knows the expected value for the player's game version.

## Inputs and outputs

| | default | override |
|---|---|---|
| prepared folder | `<repo>/prepared/sw5` | `SW5_PREP` (the same variable `sw5_env.ps1` and the other SW5 tools read) |
| RomFS | `<prep>/romfs/{romfs.bin, index.json}` | `SW5_ROMFS` |
| output folder | `<prep>/bcpack` | `SW5_BCPACK_OUT`, or `--out DIR` |
| Docker image | `nativegames-tools:1` | `SW5_BCPACK_IMAGE` |
| Android port | `TOTK_UPSTREAM` (env, `native-harmonyos/local.ohos.ps1` or `.env`), else `../totk-android` | |

The output folder holds:

| path | what |
|---|---|
| `pack/sw5.bcpack` | The pack (about 3.7 GiB). `bcpack_push.ps1` reads exactly `<prep>\bcpack\pack\sw5.bcpack`. |
| `pack/sw5.bcpack.sha256` | Its sha256. |
| `pack/manifest.tsv.gz` | One row per slice occurrence: key, source location, payload offset and size, owner. |
| `pack/build.json` | Counts and bytes per format and kind, phase seconds, sizing, encoders, `etc2_best_of`, peak RSS, sha256. Also `driver_seconds` and `driver`: repo HEAD, image id, census key, Android port HEAD against the pin, and the check result. |
| `pack/check.json` | The self-check results. |
| `census/` | `textures.tsv.gz`, `census.json` (counts, problems, RDB cross-check, peak RSS) and `key.json`. |
| `lib/` | `libbcx-sse41.so`, `libbcx-hq.so`, `bcx-x64-sse41`, `bcx-x64-hq`, `include/` (the `nvn_hmap.h` and `vk_bcpack.h` compiled in), `libbcx.json` (flags and sha256 of every source and output) and `key.json`. |
| `logs/` | One log per Docker step: `<step>-<time>.log`. |
| `selftest/`, `test-add/` | Made by those commands (see below). |

Everything in the output folder is game-derived except `lib/` and `selftest/`. If the output folder is inside this
repository, it must be ignored by git (`prepared/` is). Otherwise the driver refuses to run.

A default `build` replaces `pack/sw5.bcpack`, `manifest.tsv.gz`, `build.json` and `check.json` in `prepared/sw5/bcpack/pack/`,
the same files the earlier tools there wrote. A pack that is already there stays in place until the new one is complete,
so the build needs room for two packs. To try something, use a folder of its own (`--out prepared/sw5/bcpack-trial`).

## Commands and options

| command | what |
|---|---|
| `build` | The pipeline above. Options: `--out DIR`, `--workers N` (overrides the probe), `--per-worker-mb 256`, `--chunk-mb 32`, `--etc-candidates hq,q0,q1` (default) / `hq,q0` / `hq`, `--recensus`, `--rebuild-lib`, `--no-check`, `--expect-sha256 HEX`, `--skip-sync-check`, `--sample K` (every K-th chunk: a partial trial pack). |
| `census`, `lib` | That step alone, always run. |
| `check [--slices 500] [--decode 100] [--etc 40]` | The self-checks of `<out>/pack/sw5.bcpack`. |
| `selftest` | Everything that needs no game data (see below). |
| `add-blocks DIR --new PACK [--base PACK]` | A top-up from the phone's miss blocks (see below). |
| `test-add [--keep]` | The `--add-blocks` test against `<out>/pack/sw5.bcpack`. It writes a full copy of the pack plus the test blocks, then deletes it unless `--keep` is given. |
| `probe` | Prints the sizing decision. |
| `sync-check` | The sync check alone. |

`--etc-candidates hq` is the earlier a11 builder (full search alone, header tool 2 / quality 1). The default `hq,q0,q1`
writes tool 3 / quality 3. The runtime only prints these two fields.

## Timings on this PC

i9-13900HX, Docker Desktop 32 vCPU / 16.6 GB, 31 workers, 2026-12-06. A fresh output folder took **70.1 s** in all
(75.7 s in an earlier fresh run):

| step | seconds |
|---|---|
| sync check | 0.0 |
| census (16 workers) | 20.7 |
| libbcx | 1.7 |
| builder | 24.1 |
| sha256 | 3.0 |
| checks | 19.3 |

- **Census.** The walk of the entry headers took 10.1 s and the scan 9.5 s. Other runs took 16.6-23.4 s in all; the walk
  is bound by small reads through the Docker bind mount and depends on load. The largest worker peaked at 143 MiB.
- **libbcx.** The 23 objects compile in parallel.
- **Builder.** Plan 0.1 s, pass A 4.7 s, layout 0.1 s, pass B 17.6 s, finish 0.4 s.
  - Worker time in pass B was 348 s of transcoding: hq 184 s, q0 38 s, q1 72 s, `bcx_best_of` 51 s.
  - Peak RSS: 79 MiB for the main process, 168 MiB for the largest worker.

Other runs:

| run | seconds |
|---|---|
| `build` again on the same folder (census and libbcx up to date, `--no-check`) | 28.4 |
| `selftest` from an empty output folder (libbcx included) | 17.8 |
| `test-add` on the real pack | 22.8 |

## Proof (2026-12-06)

The command above, with `--out prepared/sw5/bcpack-vcs-test`, rebuilt the pack in a fresh folder:

- the sha256 equals the current pack, which the earlier tools built (`prepared/sw5/bcpack/pack/sw5.bcpack`);
- `manifest.tsv.gz` (decompressed), the header, the per-format counts, the best-of statistics and every check result are
  identical;
- the census's rows and columns equal the earlier census, except the BC1-transparency column, which is now opt-in
  (`--bc1-alpha`).

The four binaries are byte-identical to the earlier builds, and so are the same builds from a checkout with CRLF line ends:

| file | sha256 |
|---|---|
| `libbcx-sse41.so` | `57c44e64...` |
| `libbcx-hq.so` | `935b1dcd...` |
| `bcx-x64-sse41` | `5ca2087f...` |
| `bcx-x64-hq` | `d63d2e45...` |

The full values are in `lib/libbcx.json`.

## Self-test without game data

```
python -B native-harmonyos/sw5/bcpack/bcpack.py selftest
```

It writes to `<out>/selftest/` and needs only Docker and the Android port checkout. It runs:

1. **Unit checks** (`selftest.py unit`):
   - `bcpack_ref.py`'s XXH64 vectors and tree hash;
   - libbcx against `bcpack_ref.py` (hash, kinds, sizes) and `bcx_best_of`'s rules on random blocks;
   - a random test pack through `bcpack_read.py` and through the phone's reader (`src/check_pack.c` with `vk_bcpack.h`),
     with 9 hits and 1 miss.
2. **A synthetic RomFS** (`selftest.py romfs`), made only of `bcx gen` pictures and random blocks, in SW5's layout:
   - IDRK entries, zlib-chunked and stored, with a PDRK prefix;
   - G1T containers holding BC1, BC2, BC3, BC4, BC5, BC6H and BC7;
   - mip chains, a 2D array with two equal layers, a cube, a 3D texture and a non-power-of-two size;
   - a texture repeated in the other file, an RGBA8 texture and an entry of another type.
3. **The real pipeline on it**: census, build, the self-checks and the `--add-blocks` test, exactly as on the game.

The synthetic pack's sha256 is `d047f1806abd1e7fa7b76391b3d3c6ca38c65b0852c1bae87d1e172c622453f3` on this tree with the image
above (`SYNTH_SHA256` in `bcpack.py`). If another PC gets a different value, its encoders write other bytes (another
compiler or image, or changed sources), so its game pack would also differ from this PC's. The run prints a warning and
records `equals_reference` in `selftest/selftest.json`; it does not fail on it.

## Pushing to the phone

```
native-harmonyos\sw5\bcpack_push.ps1            sends <prep>\bcpack\pack\sw5.bcpack to files/android/bcpack/sw5.bcpack
native-harmonyos\sw5\bcpack_push.ps1 -Pack <file>   another pack (e.g. a top-up, or a pack in another output folder)
```

- **The app must have run once.** The runtime creates `files/android/bcpack/` when it starts (`ohos/totk_napi.c`, SW5
  only; `vk_bcpack.h` makes it again at the first BC texture), and hdc cannot create folders in the app's sandbox. So
  start the app once, then stop it with `aa force-stop <bundle>` (NX2Harmony's install does both).
- **The app must be stopped.** The runtime keeps the pack open for the whole process, so the script refuses to send while
  the app runs.
- **What the script checks:**
  - before sending: the local header and index checksum, the phone's free space, and whether the same pack is already
    there (`-Force` sends it anyway);
  - after sending: the size, and the MD5 of the header and index plus `-Ranges 8` 1 MiB ranges (`-FullMd5` checks the
    whole file).
- `-Offline` runs only the local checks, and `-DryRun` also checks the phone's side but sends nothing.
- Packs of 256 MiB or more wait for `ksa\heavy_gate.ps1` first.

## Top-up from the phone's misses

If the phone meets a BC slice that is not in the pack, it converts it live (with `TOTK_SW5_BCPACK=1`, the default) and
lists it once. To add such slices to the pack:

1. Run the game with `TOTK_SW5_BCPACK_MISS_BLOCKS=1`, sent with `native-harmonyos\sw5\devenv.ps1 'TOTK_SW5_BCPACK_MISS_BLOCKS=1'`
   or `boot.ps1 -Env ...`. Each missed slice's packed BC rows go to `files/android/bcpack-miss/<fmt>-<w>x<h>-<hash>.bc`.
2. `native-harmonyos\sw5\bcpack_push.ps1 -PullMiss <Tag>` copies them to `<prep>\bcpack\miss\<Tag>\bcpack-miss\`. Pull
   after `aa force-stop`, so no block file is partial.
3. Build the new pack:

   ```
   python -B native-harmonyos/sw5/bcpack/bcpack.py add-blocks prepared/sw5/bcpack/miss/<Tag>/bcpack-miss --new prepared/sw5/bcpack/pack/sw5-<Tag>.bcpack
   ```

   Each block is checked: the name pattern, a canonical BC format, the size, and the recomputed key against the name.
   Then it is converted the way the base pack was. The ETC2 candidates follow the base pack's header, which is kept. The
   base is copied and never edited. The run also writes `<new>.add.tsv` (one row per block: added, present or rejected,
   with the reason) and `<new>.add.json`, and validates the new pack with the reader.
4. Push it with `bcpack_push.ps1 -Pack <new>`, or replace `pack/sw5.bcpack` with it, with the app stopped.

`bcpack.py test-add` (on the real pack) and `selftest` (on the synthetic one) test this path. They use 10 generated
blocks to add, 1 block already in the pack and 3 that must be rejected.

## Runtime switches

The phone reads these environment variables; set them with `devenv.ps1` / `boot.ps1 -Env`. `vk_bcpack.h`'s header comment
is the authority.

| variable | effect |
|---|---|
| `TOTK_SW5_BCPACK` | `1` (default): use the pack; a miss is converted live and listed once. `0`: no pack and no lookups (the code path from before the pack). `strict`: no live conversion; a miss is filled with magenta (colour, BC6H) or zero (BC4/BC5), counted and listed. `strict0`: the same, filled with zero. `verify`: a hit is also converted live and compared. Decode kinds must be equal; ETC2 differs by design, because the pack uses other encoders. |
| `TOTK_SW5_BCPACK_PATH` | Another pack file. The default is `bcpack/sw5.bcpack` under the working folder, `files/android`. |
| `TOTK_SW5_BCPACK_MISS` | Another miss list. The default is `bcpack-miss.tsv`, appended to across runs. |
| `TOTK_SW5_BCPACK_MISS_BLOCKS=1` | Also write each missed slice's BC rows, for `add-blocks`. |
| `TOTK_SW5_BCPACK_MISS_DIR` | Another folder for those blocks (default `bcpack-miss/`). |
| `TOTK_SW5_BCPACK_MISS_MB` | The budget for the block files (default 1024). |
| `TOTK_SW5_BCPACK_READ_MT=0` | A copy's staging rows are read on the calling thread only. By default, slices of 1 MiB or more are read and hashed on the upload helpers too. |

Without a usable pack the runtime logs one line and converts everything live, as before. `vk_upload_report` prints one
`BC pack:` line every 300 presents.

## Files

| file | runs in | what |
|---|---|---|
| `bcpack.py` | host | The driver: the commands above, staleness keys, the sizing probe, the gates, logs, sha256, `build.json`'s `driver` section. |
| `sync_check.py` | host | Is the converter still the phone's code? (step 1) |
| `g1t_scan.py` | Docker | The census. Trimmed from the earlier `g1t_scan.py`: the same walk, parse and table; no `--deep`, LINKDATA, layout tests or PNG previews. The builder and the checks import its `inflate`, `g1t_parse` and `mip_bytes`. |
| `build_libbcx.sh` | Docker | Builds `lib/`. Every input file has its CR stripped. Objects compile in parallel. |
| `etcpak-full-search.patch` | (build) | The full search, against `native-harmonyos/third_party/etcpak/ProcessRGB.cpp` (etcpak 3d716e1, BSD-3; see `THIRD_PARTY_NOTICES.md`). It is applied to a copy in the container; without `-DETCPAK_FULL_SEARCH` the file is stock etcpak. |
| `src/phone_glue.c`, `src/bcx.h` | (built in) | The phone's conversion glue (`bc_to_etc`, `bc6_to_e5`, the decode path), copied from `vk_res.c` / `vk_fmt.c` and kept in sync by `sync_check.py`. |
| `src/bcx.c` | (CLIs; decoder in libbcx-hq) | The `bcx` CLI: `xcode`, `gen`, `eval`, `info`, `bench`. It also holds the ETC2 / EAC decoder. |
| `src/bcx_lib.c`, `src/libbcx.map` | (built in) | libbcx's extra exports. They `#include` the tree's `vk_bcpack.h` as is (key hash, canon, kind, sizes). Only `bcx_*` is exported, with `-Bsymbolic`. |
| `src/bcx_best.c` | (libbcx-hq) | `bcx_best_of`: the per-block choice among the candidates. Also `bcx_etc2_se`. |
| `src/check_pack.c` | Docker (gcc) | The phone's reader (`bcpk_load`, `bcpk_find`, `vk_bcpack_lookup`) on a pack. |
| `bcpack_build.py` | Docker | The builder; `--add-blocks` (the top-up); `--selftest` (the library checks). |
| `bcpack_check.py` | Docker | The self-checks. |
| `bcpack_read.py` | Docker or host | An independent reader and validator. It shares no code with the builder: `python -B bcpack_read.py PACK`. |
| `bcpack_ref.py` | anywhere | The format reference: header and entry layout, pure-Python XXH64, tree hash, canon / kind / out_bytes. Also `mkcases`, a random test pack. |
| `add_blocks_test.py` | Docker | The `--add-blocks` test: `gen`, then `verify`. |
| `selftest.py` | Docker | The unit checks and the synthetic RomFS. |

Flags:

- Both libraries: `-O3 -march=x86-64 -msse4.1 -funsigned-char -fPIC`; C++ adds `-std=c++20 -fno-exceptions -fno-rtti -DNDEBUG`.
  `-funsigned-char` matches aarch64's `char`, which bcdec's BC4/BC5 SNORM path depends on.
- `hq` adds `-DETCPAK_FULL_SEARCH`.
- The CLIs use the same flags without `-fPIC`, linked static.

## When the phone's code changes

The sync check stops a build when the phone's BC conversion may have moved away from this copy:

- **`CHANGED vk_res.c etc_band`** (or another block): copy the new function into the BEGIN/END block of
  `src/phone_glue.c`.
- **`CHANGED <source>`** (etcpak, `etc_encode.cpp`, bcdec): the decode classes may no longer equal the phone's bytes.
  Re-run the cross-check against the phone's aarch64 objects, then refresh the pins with
  `python -B native-harmonyos/sw5/bcpack/sync_check.py --pin`. The cross-check tools (`xcode/tools/crosscheck.py`,
  `build_a64.sh`) are still in `prepared/sw5/bcpack/xcode/` and not in this folder.
- **The pack format** (`vk_bcpack.h`'s header or key): `bcpack_ref.py` and `bcpack_read.py` follow it by hand.
  `check_pack.c` and libbcx compile the tree's header as is, so a key change shows in the checks.

`--skip-sync-check` builds anyway, and records nothing special. Use it only to experiment.

## The shared PC

Both rules are off unless their variable is set:

- **`SW5_BCPACK_GATE=<file>`.** At the start of each step, if the file exists, the step runs reduced: at most 8 workers,
  `--cpus 8` and under 6 GB. While it exists during a step, the builder's workers 8 and up park, with their heap trimmed.
  The file's folder is mounted read-only. Point it at the signal file of whatever else shares the PC; nothing here
  names a file.
- **`KSA_YIELD_FILE`** (env, or `native-harmonyos/local.ohos.ps1`, the convention of `ksa/heavy_gate.ps1` and
  `sw5_seed.py`). Before every heavy step the driver waits while that file exists, and looks again before the next step.

## Not verified / caveats

- **A fresh PC.** This was run on this PC only, against the tree as of 2026-12-06 (HEAD 80d51f7 plus the uncommitted
  `vk_bcpack.h` / `vk_res.c` hook). The CRLF case was simulated by converting this folder's files.
- **The phone.** It was not used here. The claim is only that the bytes equal the current pack's.
- **The Docker image.** An image built later from `d2r.Dockerfile` may carry another clang patch release. The
  self-test's synthetic sha256 is the cheap way to see whether the encoders still write the same bytes.
- **`--sample`.** With `--sample` the pack is partial, and the checks still run on it.
