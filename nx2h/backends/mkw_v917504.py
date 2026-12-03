"""Mario Kart World 1.8.0, Switch 2 (0400C3F00006E000, update v917504, SDK 21.4.0, NVN2): the MKW port's scripts (the MKW
backend project, its docs/DESIGN-MKW.md and native-harmonyos/mkw/README.md), in the order they were run by hand. The
port began as a copy of the Ocarina of Time one, so this module is oot_v131072's with Mario Kart World's steps.
Its status (已验证 / 优化中) is games.tsv's; either builds in one click. It was tested on the 20 GB phone (SGU-AL10) only
(DESIGN-MKW.md D2): any phone may install it, and one with less memory gets a note (phone_note) that the game may close
itself when memory runs short.

  inputs   a Switch 2 NUP whose update part is v917504 (an update-only NUP: its part record carries the base title id,
           the scanner reports it as the base title's update); prod.keys only for the shared fonts (the NUP has none).
           The port's own builds read a console dump's updates/917504 folder; the NUP's unpacked part holds the same
           ExeFS and RomFS (assets/expected-mkw-v917504.json, DESIGN-MKW.md 4.7)
  unpack   tools/nup_extract.py <nup> --out prepared/nup --parts update: the port's copy, which reads the part record's
           kind and flags as two bytes (NX2's OoT copy names this part "...-257")
  check    the four modules (main, subsdk0, subsdk1, sdk: LZ4 NSOs, no ZBIC, so no uncompressed copy), rtld and main.npdm
           against the expected file (build IDs, SHA-256)
  rewrite  native-harmonyos/mkw/rewrite_mkw.py --skip-equiv in nativegames-tools:1: steps 1-6 and 8; never --record, so
           step 2 must reproduce the recorded Darwin image hashes, and step 7 (equiv.py, hours in unicorn) is left out
           for those same bytes (the port's own run passed on them). So no unicorn in the image (tools_py stays empty)
  tables   native-harmonyos/mkw/prepare_runtime_mkw.py in nativegames-tools:1 -> prepared/mkw/game-data/runtime-tables.bin
  romfs    native-harmonyos/mkw/pack_romfs_mkw.py prepared/nup/<part> <nup> prepared/mkw/romfs: every file checked
           against the NUP's own record; the same romfs.bin as from the dump (a Python with zstandard: it reads the NUP's
           table of contents through nup_extract.py)
  fonts    the console's shared fonts (nx2h/fonts.py) -> prepared/mkw/shared-fonts
  guest    native-harmonyos/prepare_guest.py mkw917504 (nativegames-tools:1): main's text exported with
           overlay/runtime/game_patches_mkw.c (the frame step), then gen_embed_ohos.py ... mkw917504 (four modules)
  gamedata native-harmonyos/game_data_ohos.py -> romfs-config.txt, shared-fonts.txt (and runtime-index.bin)
  xlate    the Ampere translator with the shared memory spill: the port's xlate/prepare_xlate_ns2.py (its spill items
           over nxnative's Ryujinx; the patches applied by xlate/unidiff.py), published in dotnet/sdk:10.0-noble-aot ->
           artifacts/xlate-ohos-ns2-spill/totk_xlate (mkw_seed.py's MKW_XLATE; the production translator leaves the
           168 48 KB kernels over Maleoon's 32 KB and the seed's gate fails)
  seed     SPIRV-Cross first (the Z-A or OoT backend's, same pin, else built), then one
           native-harmonyos/mkw/mkw_seed.py --all --variants mkw/mkw917504-variants.tsv run: the split (nxnative's
           shader_split.py on prepared/nup/<part>: a host Python with lz4 and zstd, the zstd program), the plan, the
           translation in python:3.14 containers on the named volume mkw-seed-nx2h (removed at the end: --clean; never
           the port's own mkw-seed-* volumes), spirv-val, SSA, the barrier exit, the 291 variants filled from the phone in
           testing, the mesh kernels, the gate (no module over 32 KB) and the pack ->
           prepared/mkw/seed-build/shaders/mkw917504/{seed.vkpack, sb-align.txt}. mkw_seed.py goes on when the variants
           stage fails: variants.json is checked here and a seed without all of them fails the step
  deps     libopus / libvpx and libdav1d: another backend's when it has them (same pinned sources), else built
  libs     native-harmonyos/build_ohos.py --gpu vk --version mkw917504 --guest prepared/mkw/embed
  hap, install, push   common.py; push to files/game-mkw and files/android/shaders/mkw917504 (ohos/totk_napi.c
           GAME_DATA_DIR / GAME_DIR, GameProfile.ets), the app stopped first (it maps the seed)
Before the first step the totk-android checkout is checked (za_202.upstream_ready). Every step whose output is there is
skipped; the seed run, whose own files do not show that it finished, leaves notes in prepared/mkw/nx2h-steps (seed_split
when its split went through, seed when the whole run and the variants check did)."""
from __future__ import annotations

import json
import os
import re
import shutil
from pathlib import Path

from .. import config
from .. import scan
from . import oot_v131072 as oot
from . import za_202

PART = "0400C3F00006E000-v917504-update"   # tools/nup_extract.py: <title>-v<version>-<type> (the base id: update-only NUP)
D2R = oot.D2R
VER = "mkw917504"   # the port's name for this version: build_ohos.py --version, prepare_guest.py, gen_embed, the seed folder
MODULES = ("main", "subsdk0", "subsdk1", "sdk")   # runtime/loader.c names[NM] under TOTK_GAME_MKW, in this order
EXPECTED = "assets/expected-mkw-v917504.json"
VARIANTS = "native-harmonyos/mkw/mkw917504-variants.tsv"   # filled from the phone in testing (hashes and answers only)
VOLUME = "mkw-seed-nx2h"   # mkw_seed.py's named Docker volume for this build's loose seed (mkw-seed-* is its rule)
LZ4 = [("lz4.block", "lz4")]   # shader_split.py's NSO (main) and its LZ4 assets
TESTED_PHONE_KB = 18_000_000   # /proc/meminfo MemTotal: SGU-AL10 (20 GB) reports 20,129,076 kB; a 16 GB phone well under


class Backend(oot.Backend):
    key = "mkw_v917504"
    title_id = "0400C3F00006E000"
    name = "马力欧赛车世界"
    version = "1.8.0"
    update = "v917504"
    slug = "mkw"
    log_name = "mkw"
    disk_gb = 60   # unpacked update 21.9 GiB, RomFS image 21.9 GiB, rewrite and guest about 0.5, seed work about 3, libraries
    # rewrite_mkw.py --skip-equiv imports no unicorn and nothing else here needs a module the image lacks
    tools_py = ()

    def __init__(self, ev, hdc):
        super().__init__(ev, hdc)
        p = self.prep
        self.part_name = PART   # pick_inputs: the name the player's NUP gives its update part
        self.part = p / "nup" / PART
        self.exefs = self.part / "exefs"
        self.mkw = p / "mkw"
        self.oot = self.mkw   # what the OoT steps this class keeps call their folder (no exefs-plain: LZ4 NSOs, no ZBIC)
        self.rewritten = self.mkw / "rewrite" / "rewritten"
        self.game_data = self.mkw / "game-data"
        self.romfs = self.mkw / "romfs"
        self.fonts = self.mkw / "shared-fonts"
        self.embed = self.mkw / "embed"
        self.split = self.mkw / "shader-split"
        self.seed_build = self.mkw / "seed-build"   # mkw_seed.py's BUILD
        self.seed = self.seed_build / "shaders" / VER   # its pack: seed.vkpack and sb-align.txt
        self.spirv_cross = self.seed_build / "spirv-cross" / "spirv-cross"   # mkw_seed.py's SPIRV_CROSS
        self.mesh = self.mkw / "mesh-build"
        self.notes = self.mkw / "nx2h-steps"
        art = self.root / "artifacts"
        self.xlate_src = art / "xlate-src-ns2-spill"
        self.xlate = art / "xlate-ohos-ns2-spill" / "totk_xlate"

    # ---------- what is there ----------
    def _done(self) -> dict:
        """Each step's product, from file checks only (the library scan asks needs_inputs() every time it looks)."""
        g = self.game_data
        seed = self._seed_ok()
        return {
            "unpack": (self.part / ".part.json").is_file() and (self.exefs / "main").is_file(),   # .part.json last
            "rewrite": self._rewrite_ok(),
            "tables": (g / "runtime-tables.bin").is_file(),   # written to .partial, then renamed
            "romfs": (self.romfs / "romfs.bin").is_file() and (self.romfs / "index.json").is_file(),   # index.json last
            "fonts": (self.fonts / "manifest.json").is_file(),
            "embed": self._guest_current(),
            "gamedata": all((g / f).is_file() for f in ("romfs-config.txt", "shared-fonts.txt"))
                        and (self.romfs / "runtime-index.bin").is_file(),   # pack_romfs_mkw.py removes a stale one
            "xlate": self.xlate.is_file() and self.xlate.with_name("totk_xlate.sha256").is_file(),   # the hash last
            # the shader list made from the unpacked game: what the seed run noted, or the packed seed itself
            "seed_split": seed or (self._noted("seed_split") and (self.split / "shader_map.tsv").is_file()),
            "seed_spirvcross": seed or self.spirv_cross.is_file(),
            "seed": seed,
            "deps": self.opus.is_file() and self.vpx.is_file(),
            "dav1d": self.dav1d.is_file(),
        }

    def _seed_ok(self) -> bool:
        """The packed seed, made by this backend's seed step for today's variants list (variants.json's rows: a newer
        backend may list more variants, and then the seed is made again)."""
        if not (self._noted("seed") and (self.seed / "seed.vkpack").is_file() and (self.seed / "sb-align.txt").is_file()):
            return False
        try:
            rows = json.loads((self.seed_build / "variants.json").read_text(encoding="utf-8")).get("rows")
        except (OSError, ValueError, AttributeError):
            return False
        return rows == self._variant_rows()

    def _expected_ids(self) -> dict:
        """assets/expected-mkw-v917504.json: build_id, exefs_sha256, rewritten_sha256 (no plain_sha256: no ZBIC)."""
        if self._expected is None:
            try:
                self._expected = json.loads((self.root / EXPECTED).read_text(encoding="utf-8"))
            except (OSError, ValueError):
                self._expected = {}
        return self._expected

    def _rewrite_ok(self) -> bool:
        """rewrite_mkw.py's phase12-validation.json (written last) passed, on this game's four ExeFS modules."""
        try:
            r = json.loads((self.rewritten / "phase12-validation.json").read_text(encoding="utf-8"))
        except (OSError, ValueError):
            return False
        want = self._expected_ids().get("exefs_sha256") or {}
        got = r.get("module_file_sha256") or {}
        return r.get("status") == "pass" and bool(want) and all(got.get(f"exefs/{m}") == want.get(m) for m in MODULES)

    def _guest_current(self) -> bool:
        """The guest sources come from main's exported text (the frame step), and that from today's patches and rewrite.
        prepare_guest.py compiles game_patches_mkw.c with export_text.c (CODE_AT_BUILD 0)."""
        x0, mod = self.mkw / "x0" / "main.x0.bin", self.embed / "guest_modules.c"
        if not (x0.is_file() and mod.is_file()):
            return False
        nh = self.root / "native-harmonyos"
        sources = [nh / "overlay/runtime/game_patches_mkw.c", nh / "tools/export_text.c",
                   self.rewritten / "phase12-validation.json"]
        newest = max((p.stat().st_mtime for p in sources if p.is_file()), default=0)
        return x0.stat().st_mtime >= newest and mod.stat().st_mtime >= x0.stat().st_mtime

    def pick_inputs(self, items) -> tuple:
        """A NUP holding this game's v917504 update (its part titled with the base id, so base_of keeps it this game's)."""
        found = [(it.path, t) for it in items if it.kind == "nup" for t, v, r in it.titles
                 if r == "update" and v == self.update and scan.base_of(t) == self.title_id]
        problems = [] if found else [f"缺马力欧赛车世界的 NUP（要含 1.8.0 更新 {self.update}）"]
        if found:   # tools/nup_extract.py names the part after its record's title: the base id here, base+0x800 in others
            self.part_name = f"{found[0][1]}-{self.update}-update"
            self.part = self.prep / "nup" / self.part_name
            self.exefs = self.part / "exefs"
        return {"nup": found[0][0] if found else None}, problems

    # ---------- the phone ----------
    def phone_mem_kb(self):
        """The connected phone's MemTotal in kB (/proc/meminfo), or None (no phone this build, or no answer)."""
        h = self.hdc
        if h is None or not getattr(h, "target", ""):
            return None
        m = re.search(r"MemTotal:\s*(\d+)\s*kB", h.shell("cat /proc/meminfo", timeout=20) or "")
        return int(m.group(1)) if m else None

    def phone_note(self, kb=-1) -> str:
        """'' for a phone with the memory of the tested one (the 20 GB SGU-AL10, DESIGN-MKW.md D2), else a note for the
        player: the game installs and runs, but was never tested with less memory and may close itself (闪退) when the
        system runs short. kb: its MemTotal when already read. No phone (--no-install) or no answer: ''."""
        kb = self.phone_mem_kb() if kb == -1 else kb
        if kb is None or kb >= TESTED_PHONE_KB:
            return ""
        return (f"注意：马力欧赛车世界只在 20 GB 内存的手机（SGU-AL10）上测试过；这台手机内存约 {kb / 1024 ** 2:.0f} GB，"
                "照常构建和安装，但运行中可能因内存不足闪退")

    # ---------- the scripts' environment ----------
    def _env(self) -> dict:
        """common.py's, with this build's Python first on PATH: build_hap.ps1 runs `python -B mkw/hap_icon.py` (it stands
        aside when NX2 has swapped the icon in) and mkw_seed.py its children with the Python that runs it."""
        env = super()._env()
        if config.python():
            env["PATH"] = str(Path(config.python()).parent) + os.pathsep + env.get("PATH", "")
        return env

    def _oot_env(self) -> dict:
        """What the port's scripts read (the OoT steps this class keeps call it by this name). Without the hand runs'
        switches (every MKW_*: another seed folder, translator, split, plan, volume, the dump; OOT_SEED_BUILD / OOT_XLATE):
        the done checks and the containers' mounts use this backend's own places. Then NX2's: the dump is the NUP's
        unpacked part, the translator the spill one built here, SPIRV-Cross the one placed here, NXNATIVE, the tools
        image, the zstd program's folder on PATH when it is not there yet."""
        env = self._env()
        for k in [k for k in env if k.upper().startswith("MKW_") or k.upper() in ("OOT_SEED_BUILD", "OOT_XLATE", "OOT_MAIN",
                                                                                  "SWAP2_SRC")]:
            env.pop(k)
        env["TOTK_D2R_IMAGE"] = D2R
        env["MKW_DUMP"] = str(self.part)
        env["MKW_XLATE"] = str(self.xlate)
        env["MKW_SPIRV_CROSS"] = str(self.spirv_cross)
        nx = self.nxnative()
        if nx:
            env["NXNATIVE"] = str(nx)
        z = self.zstd()
        if z and not shutil.which("zstd", path=env.get("PATH")):
            env["PATH"] = str(Path(z).parent) + os.pathsep + env.get("PATH", "")
        return env

    # ---------- steps ----------
    def steps(self, inputs: dict, keys, library: list) -> list:
        """[(label, done, run)], the port's order (mkw/README.md, mkw_seed.py)."""
        d = self._done
        py = [config.python(), "-I"]
        made = lambda: not self.needs_inputs()   # everything made from the game files is there
        R = "/repo/prepared/mkw/rewrite/rewritten"
        X = f"/repo/prepared/nup/{self.part_name}/exefs"
        return [
            ("解开 NUP（1.8.0 更新 v917504）", lambda: d()["unpack"] or made(), lambda: self._unpack(inputs.get("nup"))),
            ("核对游戏模块", lambda: made() or self._modules_ok(), self._check_modules),
            ("改写游戏代码（main / subsdk0 / subsdk1 / sdk）", lambda: d()["rewrite"], self._rewrite),
            ("运行时表", lambda: d()["tables"], lambda: self._d2r() and self._docker("tables", D2R, [(self.root, "/repo", False)], [
                "python3", "/repo/native-harmonyos/mkw/prepare_runtime_mkw.py", "--rewritten", R, "--report",
                f"{R}/phase12-validation.json", "--out", "/repo/prepared/mkw/game-data", "--exefs", X])),
            ("打包 RomFS（约 16 分钟）", lambda: d()["romfs"], lambda: self._romfs_pack(inputs.get("nup"))),
            ("系统字体", lambda: d()["fonts"], lambda: self._fonts(keys, library)),
            ("客体库（含帧步进补丁）", lambda: d()["embed"], self._guest),
            ("游戏数据", lambda: d()["gamedata"], lambda: self._run("gamedata", py + [
                "native-harmonyos/game_data_ohos.py", "prepared/mkw/romfs", "prepared/mkw/shared-fonts", "prepared/mkw/game-data"])[0] == 0),
            ("着色器翻译器（Ampere，带共享内存溢出）", lambda: d()["xlate"], self._xlate),
            ("着色器 1/2：SPIRV-Cross", lambda: d()["seed_spirvcross"], self._spirv_cross_bin),
            ("着色器 2/2：拆分、翻译、校验、补翻变体、网格内核、打包种子（约 20 分钟）", lambda: d()["seed"], self._seed),
            ("第三方静态库 libopus / libvpx", lambda: d()["deps"], self._deps),
            ("第三方静态库 dav1d（AV1 过场动画）", lambda: d()["dav1d"], self._dav1d),
        ]

    def prepare(self, inputs: dict, keys, library: list) -> bool:
        # the phone's memory (tested on 20 GB only) is noted by cli before signing, and only when this build installs
        return self.upstream_ready() and self._steps(self.steps(inputs, keys, library))

    def _unpack(self, nup) -> bool:
        """The port's tools/nup_extract.py (every file's SHA-256 checked; zstandard): the update part only."""
        if not nup:
            self.ev.red("要解开的 NUP 没找到（需要含 1.8.0 更新 v917504 的 NUP）")
            return False
        py = self._py_with(oot.ZSTANDARD, "解 NUP ")
        return bool(py) and self._run("unpack", [py, "tools/nup_extract.py", str(nup), "--out", "prepared/nup",
                                                 "--parts", "update"])[0] == 0

    def _check_modules(self) -> bool:
        if self._modules_ok():
            return True
        e = self._expected_ids()
        if not e.get("build_id") or not e.get("exefs_sha256"):
            self.ev.red(f"后端 {self.root} 缺 {EXPECTED}（或读不出来）："
                        + ("把你手上那份完整的 NX2Harmony 重新完整解压到原处" if config.FROZEN
                           else "它是本仓库 backends/ 里的文件，用 git 恢复（git checkout -- backends）"))
        else:
            self.ev.red(f"main / subsdk0 / subsdk1 / sdk 和 {EXPECTED} 对不上，不是 1.8.0（v917504）的游戏文件："
                        f"删除 {self.part} 后换含 v917504 更新的 NUP 重新构建")
        return False

    def _rewrite(self) -> bool:
        """rewrite_mkw.py --skip-equiv, no --record: the Darwin image hashes recorded in the expected file must come out
        again (step 2), which is what lets step 7 (equiv.py) be left out. --android is accepted there but unused."""
        if not self._d2r():
            return False
        return self._docker("rewrite", D2R, [(self.root, "/repo", False)],
                            ["python3", "/repo/native-harmonyos/mkw/rewrite_mkw.py", "--exefs", f"/repo/prepared/nup/{self.part_name}/exefs",
                             "--out", "/repo/prepared/mkw/rewrite", "--skip-equiv"])

    def _romfs_pack(self, nup) -> bool:
        """pack_romfs_mkw.py over the NUP's unpacked part, each file checked against the NUP's own record (it reads the
        NUP's table of contents through nup_extract.py, which needs zstandard; not -I: the user's site-packages)."""
        if not nup:
            self.ev.red("打包 RomFS 要核对 NUP 里记的文件哈希，NUP 没找到（需要含 1.8.0 更新 v917504 的 NUP）")
            return False
        py = self._py_with(oot.ZSTANDARD, "打包 RomFS ")
        return bool(py) and self._run("romfs", [py, "native-harmonyos/mkw/pack_romfs_mkw.py", f"prepared/nup/{self.part_name}", str(nup),
                                                "prepared/mkw/romfs"])[0] == 0

    def _guest(self) -> bool:
        """prepare_guest.py mkw917504: one nativegames-tools:1 run (the export), then gen_embed_ohos.py with the version
        (four modules) with the same Python; no shell on the PC."""
        if not self._d2r():
            return False
        return self._run("guest", [config.python(), "-I", "native-harmonyos/prepare_guest.py", VER], env=self._oot_env())[0] == 0

    def _spirv_cross_bin(self) -> bool:
        """The Z-A or OoT backend's linux-x64 SPIRV-Cross (the same pin) when one has it, else built as za_202.py builds it,
        where mkw_seed.py looks for it (MKW_SPIRV_CROSS)."""
        self.spirv_cross.parent.mkdir(parents=True, exist_ok=True)
        for other, rel in (("za_202", "prepared/za/seed-build/spirv-cross/spirv-cross"),
                           ("oot_v131072", "prepared/oot/seed-build/spirv-cross/spirv-cross")):
            theirs = config.backend_root(other) / rel
            if theirs.is_file():
                shutil.copy2(theirs, self.spirv_cross)
                self.ev.say(f"    复制自 {theirs}")
                return True
        snippet = ("set -e; SC=/repo/prepared/mkw/seed-build/spirv-cross; mkdir -p $SC/obj; rm -rf $SC.src; "
                   f"git clone -q https://github.com/KhronosGroup/SPIRV-Cross.git $SC.src; git -C $SC.src checkout -q {za_202.SPIRV_CROSS}; "
                   "for f in main spirv_cfg spirv_cpp spirv_cross spirv_cross_parsed_ir spirv_cross_util spirv_glsl spirv_hlsl "
                   "spirv_msl spirv_parser spirv_reflect; do echo $f; done | xargs -P $(nproc) -I{} g++ -O3 -DNDEBUG -std=c++11 "
                   "-Wno-deprecated-declarations -c $SC.src/{}.cpp -o $SC/obj/{}.o; g++ $SC/obj/*.o -o $SC/spirv-cross")
        return self._docker("spirv-cross", "python:3.14", [(self.root, "/repo", False)], ["sh", "-c", snippet])

    def _split_ok(self) -> bool:
        """mkw_seed.py's split_ok: the map there and a log without a [RED] line (--all then reuses the split)."""
        log = self.split / "log.txt"
        try:
            return (self.split / "shader_map.tsv").is_file() and "[RED]" not in log.read_text(encoding="utf-8", errors="replace")
        except OSError:
            return False

    def _seed(self) -> bool:
        """One mkw_seed.py --all --variants run (its docstring: S1-S9). --split unless this backend's own split went through
        (a split an earlier run left behind is made again), --volume: this backend's own volume, --clean: removed at the
        end (the seed is packed into seed-build by then; mkw_seed.py makes a fresh one each run without --resume). The
        variants stage failing does not fail --all, so variants.json and seed-report.json are checked here."""
        if not self._need_nxnative():
            return False
        if not (self.root / VARIANTS).is_file():
            self.ev.red(f"缺 {self.root / VARIANTS}：马力欧赛车世界后端不完整，请用完整的 NX2Harmony 软件包")
            return False
        split = not self._noted("seed_split") or not self._split_ok()
        if split and not self.zstd():
            self.ev.red("抽出着色器要用 zstd 程序（马力欧赛车世界的 .zs 文件都不带字典），这台电脑上没有："
                        "在“环境”页一键安装（或 winget install -e --id Meta.Zstandard --source winget），然后重新构建")
            return False
        py = self._py_with(LZ4 + oot.ZSTD, "抽出着色器")
        if not py or not (self._seed_tools() and self._ensure_base("python:3.14")):
            return False
        for f in (self.notes / "seed.txt", self.seed_build / "variants.json", self.seed_build / "seed-report.json"):
            f.unlink(missing_ok=True)   # what this run must make again for the checks below
        if split:
            (self.notes / "seed_split.txt").unlink(missing_ok=True)
        # --split-jobs: mkw_seed.py would otherwise read the PC's CPU load (Win32_Processor), which some PCs leave empty
        cmd = [py, "-B", "native-harmonyos/mkw/mkw_seed.py", "--all", "--variants", VARIANTS, "--volume", VOLUME, "--clean",
               "--split-jobs", str(oot.jobs(16))]
        code, lines = self._run("seed", cmd + (["--split"] if split else []), env=self._oot_env())
        if split and any(re.search(r"\] split in \d+ s", l) for l in lines):   # split() says so only when it went through
            self._note("seed_split")
        ok = code == 0 and self._seed_checked() and self._note("seed")
        if ok:   # --all also writes the loose modules as a tar for --restore; this backend never restores (--clean)
            (self.seed_build / "loose-mkw917504.tar").unlink(missing_ok=True)
        return ok

    def _variant_rows(self) -> int:
        try:
            text = (self.root / VARIANTS).read_text(encoding="utf-8")
        except OSError:
            return 0
        return sum(1 for l in text.splitlines() if l.strip() and not l.startswith("#"))

    def _seed_checked(self) -> bool:
        """variants.json (mkw_seed.py S6, written only when its check ran): every listed variant in the seed with its .vv
        row; seed-report.json (S9): the pack it describes is the one there. A variant whose module differs from the tested
        one (another translator build) is only counted, as mkw_seed.py does."""
        try:
            v = json.loads((self.seed_build / "variants.json").read_text(encoding="utf-8"))
        except (OSError, ValueError):
            v = None
        want = self._variant_rows()
        if not v:
            self.ev.red(f"测试时补翻的 {want} 个着色器变体没有进种子（补翻这一步没完成，看日志 seed）；重新构建会再做一次")
            return False
        missing = list(v.get("missing") or []) + list(v.get("refused") or [])
        unlisted = v.get("unlisted") or []
        if v.get("rows") != want or missing or unlisted:
            self.ev.red(f"测试时补翻的 {want} 个着色器变体里有 {len(missing)} 个没进种子、{len(unlisted)} 个缺 .vv 记录"
                        f"（seed-build/variants.json）；重新构建会再做一次")
            return False
        pack = self.seed / "seed.vkpack"
        try:
            rep = json.loads((self.seed_build / "seed-report.json").read_text(encoding="utf-8"))
        except (OSError, ValueError):
            rep = {}
        seed = rep.get("seed") or {}
        if not pack.is_file() or seed.get("bytes") != pack.stat().st_size:
            self.ev.red("着色器种子的报告（seed-build/seed-report.json）和 seed.vkpack 对不上：看日志 seed，重新构建")
            return False
        other = v.get("other") or []
        self.ev.say(f"    种子 {pack.stat().st_size / 2 ** 20:.0f} MiB，{seed.get('entries', '?')} 项；测试时补翻的 {want} 个变体都在"
                    + (f"（{len(other)} 个与测试时的模块不是逐字节相同）" if other else ""))
        return True

    def _embed_here(self, out: str) -> bool:
        """common.py's (sources pointing at another PC's or folder's images made again here), with gen_embed_ohos.py's
        version argument: without it gen_embed takes Ocarina of Time's three modules and stops on the four rewritten."""
        out_dir = self.root / out
        s = out_dir / "embed" / "guest_images.S"
        if not s.is_file():
            return True   # nothing prepared yet: the guest step makes them
        paths = re.findall(r'\.incbin "([^"]+)"', s.read_text(encoding="utf-8", errors="replace"))
        if all(Path(p).is_file() for p in paths):
            return True
        rewritten = out_dir / "rewrite" / "rewritten"
        if not rewritten.is_dir() or not (out_dir / "x0").is_dir():
            self.ev.red(f"客体库源码指向别的位置，又找不到改写后的模块重新生成：{out_dir}")
            return False
        self.ev.say("    客体库源码里的路径是别的电脑 / 文件夹的，按这里的位置重新生成")
        return self._run("embed", [config.python(), "-I", "native-harmonyos/gen_embed_ohos.py", str(rewritten),
                                   str(out_dir / "x0"), str(out_dir / "embed"), VER], cwd=self.root)[0] == 0

    def libs(self) -> bool:
        if not self._embed_here("prepared/mkw"):
            return False
        return self._run("libs", [config.python(), "-I", "native-harmonyos/build_ohos.py", "--gpu", "vk", "--version", VER,
                                  "--guest", "prepared/mkw/embed"])[0] == 0

    # ---------- push ----------
    def push_list(self) -> list:
        """The game data, fonts and RomFS into files/game-mkw (totk_napi.c GAME_DATA_DIR, GameProfile.ets dataDir), the seed
        into files/android/shaders/mkw917504 (GAME_DIR, GameProfile.ets seed); game-mkw first: install() waits for it."""
        g, r = self.game_data, self.romfs
        out = [(g / f, f"game-mkw/{f}") for f in ("runtime-tables.bin", "romfs-config.txt", "shared-fonts.txt")]
        out += [(f, f"game-mkw/fonts/{f.name}") for f in sorted(self.fonts.glob("*.bfttf"))]
        out += [(r / f, f"game-mkw/{f}") for f in ("runtime-index.bin", "romfs.bin")]
        out += [(self.seed / "sb-align.txt", f"android/shaders/{VER}/sb-align.txt"),
                (self.seed / "seed.vkpack", f"android/shaders/{VER}/seed.vkpack")]
        return out
