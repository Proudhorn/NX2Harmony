"""Kirby Star Allies 4.0.0 (01007E3006DDA000, update v327680, NintendoSDK 4.4.1, NVN1): the KSA port's scripts (the KSA
backend project, its docs/DESIGN-KSA.md), in the order they were run by hand. A Switch 1 game on the host of the
Ocarina of Time and Mario Kart World ports; its shader translator is Z-A's NVN1 one. Its status is games.tsv's.

  inputs   the game's card image (.xci) holding the base game and the 4.0.0 update ("1G+1U"), and prod.keys. The scanner
           knows a card only by its file name's [01007E3006DDA000] tag; the [v327680] tag is not needed (the hashes decide
           below). The card has no system fonts (its update partition is empty)
  fonts    first, as the check before the long steps: nx2h/fonts.py's shared fonts (a firmware dump beside the keys or
           nx2h.local.json "firmware", another of the player's own card images, or the ones made for another game)
           -> prepared/ksa/shared-fonts
  inspect  native-harmonyos/ksa/inspect_xci_ksa.py <card> --keys --out prepared/ksa --reference <totk-android>, on a PC
           Python with cryptography: prepared/ksa/{base,update}/exefs, control/, control.json (last); then update/exefs
           against the port's assets/expected-ksa-v327680.json (build IDs, every file's SHA-256)
  merge    native-harmonyos/ksa/merge_ksa.sh in python:3.14 with the mounts its header names: the totk-android checkout
           (/android, read-only), the keys' folder (/keys, read-only), a folder whose only .xci is the card (/base,
           read-only: the card's own folder, else a hard link or a copy in prepared/nx2h-stage/card), prepared/ksa (/work:
           the pinned hactool's source and build, the merge's temporary files and the RomFS, on the backend's drive), the
           project (/repo, read-only: the expected file is only read), and two Docker volumes: its Python environment
           (/venv) and the card's copy hactool reads in 4 KiB pieces (/xci, 4.2 GB; merge_ksa.sh removes the copy after a
           verified merge, the volume goes too). hactool comes from GitHub and pip from the fastest package index
           (PIP_INDEX_URL; PyPI's own on a second try) -> prepared/ksa/romfs/{romfs.bin, index.json} with the recorded
           size, SHA-256 and 5,961 files
  rewrite  native-harmonyos/ksa/rewrite_ksa.py --skip-equiv in nativegames-tools:1 (main, subsdk0, sdk; never --record):
           the Darwin images must reproduce the hashes the expected file records, and the emulator equivalence check
           (equiv) is not run again for those very images, which passed it when they were recorded
  guest    native-harmonyos/prepare_guest.py ksa327680 (prepare_guest.sh's Kirby branch, no shell on the PC): one
           nativegames-tools:1 run exports main with game_patches_ksa.c (TOTK_EXPORT_KSA=1) and writes the runtime tables
           (ksa/prepare_runtime_ksa.py), then gen_embed_ohos.py ... ksa327680 and game_data_ohos.py (romfs-config.txt,
           shared-fonts.txt, romfs/runtime-index.bin). Done again when game_patches_ksa.c, export_text.c or the rewrite
           report is newer than the export, or the export newer than the embed
  xlate    Z-A's NVN1 translator: the Z-A backend's when it was built from the same sources (build_xlate.sh,
           xlate_edits.py), else native-harmonyos/xlate/build_xlate.sh in dotnet/sdk:10.0-noble-aot as za_202.py builds
           it -> artifacts/xlate-ohos/totk_xlate. ksa_seed.py takes only Z-A's own build (a728ad55) unless KSA_XLATE names
           the translator, and a .NET native build is not byte for byte the same on another PC: KSA_XLATE names it
  seed     1 SPIRV-Cross: another backend's (the same pin), else built in python:3.14
           2 native-harmonyos/ksa/ksa_seed.py --all --clean on a PC Python with lz4 (not -I: lz4 may sit in the user's
             site-packages): the inventory with its gate against nxnative's dm/games/01007E3006DDA000 profile, the
             translation in python:3.14 workers on the Docker volume ksa-seed-nx2h (removed at the end; not the hand
             runs' ksa-seed-work), spirv-val and SSA in nativegames-tools:1, the G-buffer variants and the variants list,
             the pack and the loose export -> prepared/ksa/seed-build/shaders/ksa327680/{seed.vkpack, sb-align.txt}. The
             variants list it rewrites is a copy of the tracked one, made again each run (KSA_VARIANTS =
             prepared/ksa/seed-build/ksa327680-variants.tsv), so a build leaves the backend as it is. --all packs and
             exits 0 also when its G-buffer or variants stage failed: variants.json is checked here (every variant of
             the tracked list in the seed; none missing, refused, invalid, shadowed, unlisted or not chosen)
  deps     libopus / libvpx and libdav1d (the movies): the package's or another backend's (the same pinned sources),
           else built
  libs     native-harmonyos/build_ohos.py --gpu vk --version ksa327680 --guest prepared/ksa/embed
  hap, install, push   common.py; push as ksa/push_ksa.ps1 -GameData -Fonts -RomFS -Seed, the app stopped first
The scripts run without the hand runs' own switches (every KSA_* of the environment: other folders, translator,
volume, the benchmark gate); the ones this file sets name this backend's own places. Before the first step the
totk-android checkout is checked (za_202.upstream_ready). Every step whose output is there is skipped, so a stopped build
continues where it stopped."""
from __future__ import annotations

import json
import os
import shutil
from pathlib import Path

from .. import config
from .. import mirrors
from .. import proc
from .. import scan
from . import oot_v131072
from . import totk_v143
from . import za_202
from .common import docker_path

D2R = za_202.D2R                             # nativegames-tools:1, from the port's tools/docker/d2r.Dockerfile
VER = "ksa327680"   # the port's name for this version: build_ohos.py --version, prepare_guest.py, the seed folder
MODULES = ("main", "subsdk0", "sdk")
EXPECTED = "assets/expected-ksa-v327680.json"
PROFILE = "dm/games/01007E3006DDA000"   # nxnative's profile of the game: the seed's inventory gate reads it
VARIANTS = f"{VER}-variants.tsv"        # native-harmonyos/ksa/<this>: the tracked variants list
# Python packages on the PC, as (import names, any one of them | ..., pip name)
CRYPTOGRAPHY = [("cryptography", "cryptography")]   # inspect_xci_ksa.py (totk-android's NCA readers)
LZ4 = [("lz4.frame", "lz4")]                         # ksa_seed.py's inventory (lz4.frame, lz4.block)
# Docker volumes: ksa_seed.py's work volume (it takes ksa-seed-* only; not the hand runs' ksa-seed-work, whose seed the
# device fills of a hand build add to) and merge_ksa.sh's /venv and /xci
SEED_VOLUME = "ksa-seed-nx2h"
MERGE_VENV = "nx2h-ksa-venv"
MERGE_XCI = "nx2h-ksa-xci"
# variants.json lists that must be empty, with what they mean (ksa_seed.py variants() fails on all but refused, whose
# rows never reach the seed)
VARIANT_FAILS = {"missing": "不在种子里", "refused": "不在着色器清单里", "invalid": "spirv-val 判为无效",
                 "shadowed": "被前面的行盖住", "unlisted": "没登记在 .vv 里", "not_chosen": "运行时选不到",
                 "default_lost": "默认变体因此选不到"}
# the Z-A backend's translator is this one when these sources are the same (build_xlate.sh reads xlate_edits.py)
XLATE_SOURCES = ("native-harmonyos/xlate/build_xlate.sh", "native-harmonyos/xlate/xlate_edits.py")
SPIRV_CROSS_FROM = (("za_202", "prepared/za/seed-build/spirv-cross/spirv-cross"),
                    ("oot_v131072", "prepared/oot/seed-build/spirv-cross/spirv-cross"),
                    ("mkw_v917504", "prepared/mkw/seed-build/spirv-cross/spirv-cross"))


class Backend(oot_v131072.Backend):
    key = "ksa_v327680"
    title_id = "01007E3006DDA000"
    name = "星之卡比 新星同盟"
    version = "4.0.0"
    update = "v327680"
    slug = "ksa"
    log_name = "ksa"
    # prepared/ksa after a full build: 7.6 GB (RomFS 4.0, seed folder 3.7 with its loose export), plus the merge's
    # temporary update NCA and image beside the RomFS (merge_ksa.sh wants 19 GiB free there) and hactool's build
    disk_gb = 35
    # what the image's python3 must import for these steps: none beyond capstone / lz4. rewrite_ksa.py --skip-equiv runs
    # patch_nso.py and structck.py only; unicorn is equiv.py's alone. The seed's spirv-val / spirv-opt are _seed_tools'
    tools_py = ()

    # the card as a folder of its own: the TOTK backend's helpers
    _same = staticmethod(totk_v143.Backend._same)
    _clear = staticmethod(totk_v143.Backend._clear)
    _copy = totk_v143.Backend._copy

    def __init__(self, ev, hdc):
        super().__init__(ev, hdc)
        k = self.ksa = self.prep / "ksa"
        self.exefs = k / "update" / "exefs"
        self.rewritten = k / "rewrite" / "rewritten"
        self.game_data = k / "game-data"
        self.romfs = k / "romfs"
        self.fonts = k / "shared-fonts"
        self.embed = k / "embed"
        self.seed_build = k / "seed-build"
        self.seed = self.seed_build / "shaders" / VER
        self.spirv_cross = self.seed_build / "spirv-cross" / "spirv-cross"
        self.variants = self.seed_build / VARIANTS
        self.xlate = self.root / "artifacts" / "xlate-ohos" / "totk_xlate"
        # the OoT places that are not this game's (no NUP, no plain NSOs, no shader split, mesh, step notes or Ampere
        # translator): None, so an OoT step taken by mistake fails at once instead of writing into prepared/oot
        self.part = self.plain = self.split = self.mesh = self.notes = self.xlate_src = self.oot = None

    # ---------- what is there ----------
    def _packed(self) -> bool:
        return (self.seed / "seed.vkpack").is_file() and (self.seed / "sb-align.txt").is_file()

    def _seed_ok(self) -> bool:
        return self._packed() and self._variants_ok()[0]

    def _done(self) -> dict:
        """Each step's product, from file checks only; the ExeFS hashes (_modules_ok) are checked in prepare() only."""
        g = self.game_data
        seed = self._seed_ok()
        return {
            "fonts": (self.fonts / "manifest.json").is_file(),
            "inspect": self._inspected(),
            "merge": self._romfs_ok(),
            "rewrite": self._rewrite_ok(),
            "guest": self._guest_current() and all((g / f).is_file() for f in
                                                   ("runtime-tables.bin", "romfs-config.txt", "shared-fonts.txt"))
                     and (self.romfs / "runtime-index.bin").is_file(),
            "xlate": self.xlate.is_file() and self.xlate.with_name("totk_xlate.sha256").is_file(),   # the hash last
            "seed_spirvcross": seed or self.spirv_cross.is_file(),
            "seed": seed,
            "deps": self.opus.is_file() and self.vpx.is_file(),
            "dav1d": self.dav1d.is_file(),
        }

    def _inspected(self) -> bool:
        """inspect_xci_ksa.py writes control.json after the ExeFS folders."""
        return (self.ksa / "control.json").is_file() and (self.exefs / "main").is_file()

    def _expected_ids(self) -> dict:
        """assets/expected-ksa-v327680.json: build_id, exefs_sha256, romfs, rewritten_sha256."""
        if self._expected is None:
            try:
                self._expected = json.loads((self.root / EXPECTED).read_text(encoding="utf-8"))
            except (OSError, ValueError):
                self._expected = {}
        return self._expected

    def _romfs_ok(self) -> bool:
        """merge_ksa.sh's RomFS: romfs.bin and its index.json (the reference's merge writes both into a temporary folder and
        renames it into place) with the size, SHA-256 and file count the expected file records."""
        want = self._expected_ids().get("romfs") or {}
        try:
            r = json.loads((self.romfs / "index.json").read_text(encoding="utf-8"))
            size = (self.romfs / "romfs.bin").stat().st_size
        except (OSError, ValueError):
            return False
        return bool(want) and size == want.get("romfs_size") == r.get("romfs_size") \
            and r.get("romfs_sha256") == want.get("romfs_sha256") and len(r.get("files") or []) == want.get("files")

    def _rewrite_ok(self) -> bool:
        """rewrite_ksa.py's phase12-validation.json (written last) passed, on this game's ExeFS, with the recorded Darwin
        images (what --skip-equiv rests on; prepare_runtime_ksa.py checks it again)."""
        try:
            r = json.loads((self.rewritten / "phase12-validation.json").read_text(encoding="utf-8"))
        except (OSError, ValueError):
            return False
        e = self._expected_ids()
        want, rec = e.get("exefs_sha256") or {}, e.get("rewritten_sha256") or {}
        got, darwin = r.get("module_file_sha256") or {}, r.get("darwin_image_sha256") or {}
        return r.get("status") == "pass" and r.get("rom_version") == self.update and bool(want) and bool(rec) \
            and all(got.get(f"exefs/{m}") == want.get(m) and darwin.get(m) == rec.get(f"{m}.patched.bin") for m in MODULES)

    def _guest_current(self) -> bool:
        """The guest sources come from main's exported text, and that from today's patches and rewrite (prepare_guest.py
        compiles game_patches_ksa.c with export_text.c)."""
        x0, mod = self.ksa / "x0" / "main.x0.bin", self.embed / "guest_modules.c"
        if not (x0.is_file() and mod.is_file()):
            return False
        nh = self.root / "native-harmonyos"
        sources = [nh / "overlay/runtime/game_patches_ksa.c", nh / "tools/export_text.c", self.rewritten / "phase12-validation.json"]
        newest = max((p.stat().st_mtime for p in sources if p.is_file()), default=0)
        return x0.stat().st_mtime >= newest and mod.stat().st_mtime >= x0.stat().st_mtime

    def _variants_ok(self) -> tuple:
        """(True, '') when ksa_seed.py's variants.json (its --variants pass of this run; the seed step removes an earlier
        one first) lists nothing missing, refused, invalid, shadowed, unlisted or not chosen, and every variant of the
        tracked list is in the seed (its sha1 map): the variants the tested seed had. Else (False, why)."""
        try:
            res = json.loads((self.seed_build / "variants.json").read_text(encoding="utf-8"))
        except (OSError, ValueError):
            return False, "没有 variants.json：G-buffer 或补翻变体一步没有跑完"
        bad = [f"{len(res[k])} 个{what}" for k, what in VARIANT_FAILS.items() if res.get(k)]
        if bad:
            return False, "、".join(bad)
        tracked = self.root / "native-harmonyos" / "ksa" / VARIANTS
        try:
            want = {l.split("\t", 1)[0] for l in tracked.read_text(encoding="utf-8").splitlines()
                    if l.strip() and not l.startswith("#")}
        except OSError:
            return False, f"缺 {tracked}"
        lost = sorted(want - set(res.get("sha1") or {}))
        if lost:
            return False, f"受版本控制的变体表里有 {len(lost)} 个不在种子里（例如 {lost[0][:20]}…）"
        other = res.get("other") or []
        if other:   # the translator built on this PC is not byte-identical to the tested one: only counted
            self.ev.say(f"    {len(other)} 个补翻变体的模块和测试版的不同（本机构建的翻译器），只记录")
        return True, ""

    def needs_inputs(self) -> bool:
        """The card is read by the inspect and merge steps only; their products stay in prepared/ksa."""
        return not (self._inspected() and self._romfs_ok())

    def needs_keys(self) -> bool:
        from .. import fonts
        return self.needs_inputs() or not ((self.fonts / "manifest.json").is_file() or fonts.ready())

    def needs_zstd(self) -> bool:
        return False   # no shader split here: the seed reads the merged RomFS's LZ4 containers itself

    def needs_nxnative(self) -> bool:
        """The seed's inventory checks every shader against nxnative's profile of this game."""
        return not self._seed_ok()

    def pick_inputs(self, items) -> tuple:
        """The card image whose base is this game, whatever its version tag says (the 4.0.0 update's tag first)."""
        def ours(it):
            return any(t.upper() == self.title_id and r == "base" for t, _, r in it.titles)
        cards = sorted((it for it in items if it.kind == "xci" and ours(it)),
                       key=lambda it: not any(r == "update" and v == self.update for _, v, r in it.titles))
        problems = []
        if not cards:
            other = sorted({it.kind for it in items if it.kind != "xci" and ours(it)})
            problems.append(f"缺星之卡比 新星同盟的卡带镜像（.xci，含本体和 4.0.0 更新，文件名里要有 [{self.title_id}]）"
                            + (f"；{' / '.join('.' + k for k in other)} 这里还不支持，要未压缩的卡带镜像 .xci" if other else ""))
        return {"xci": cards[0].path if cards else None}, problems

    # ---------- what the steps need ----------
    def nxnative(self):
        """seedds/nxnative (MIT) with this game's profile (dm/games/01007E3006DDA000: shader_map.tsv, shader_facts.tsv):
        NXNATIVE, nx2h.local.json "nxnative", else beside this app's checkout or the backend; None: not found."""
        if not self._nxnative:
            places = [os.environ.get("NXNATIVE"), config.local().get("nxnative")]
            places = [Path(p) for p in places if p] + [config.REPO.parent / "nxnative", self.root.parent / "nxnative"]
            self._nxnative = next((p for p in places if all((p / PROFILE / f).is_file()
                                                            for f in ("shader_map.tsv", "shader_facts.tsv"))), None)
        return self._nxnative

    def _need_nxnative(self):
        nx = self.nxnative()
        if not nx:
            self.ev.red(f"缺 nxnative 仓库（着色器种子要按它的 {PROFILE} 核对全部着色器）：" + self.nxnative_how())
        return nx

    def _ksa_env(self) -> dict:
        """_env() plus what the port's scripts read: NXNATIVE, the image every step here uses (TOTK_D2R_IMAGE, which the
        backend's local.ohos.env would otherwise give prepare_guest.py), no .pyc beside the scripts (-B for the children
        too); first on PATH the Python of this build. Without the hand runs' own switches: every KSA_* (other build,
        RomFS or ExeFS folders, another translator, SPIRV-Cross, variants list or volume, a depth mode, the gate that waits
        for another project's benchmark) and TOTK_SHARED_FONTS; the steps set the ones they need to this backend's own."""
        env = self._env()
        for k in [k for k in env if k.upper().startswith("KSA_") or k.upper() == "TOTK_SHARED_FONTS"]:
            env.pop(k)
        env["TOTK_D2R_IMAGE"] = D2R
        env["PYTHONDONTWRITEBYTECODE"] = "1"
        nx = self.nxnative()
        if nx:
            env["NXNATIVE"] = str(nx)
        if config.python():
            env["PATH"] = str(Path(config.python()).parent) + os.pathsep + env.get("PATH", "")
        return env

    def _seed_env(self) -> dict:
        """ksa_seed.py's places, all this backend's: the build folder, the merged RomFS, the update's main, the translator
        (named, so a translator built here is taken), SPIRV-Cross, the variants list's copy and the work volume."""
        return dict(self._ksa_env(), KSA_SEED_BUILD=str(self.seed_build), KSA_ROMFS=str(self.romfs),
                    KSA_MAIN=str(self.exefs / "main"), KSA_XLATE=str(self.xlate), KSA_SPIRV_CROSS=str(self.spirv_cross),
                    KSA_VARIANTS=str(self.variants), KSA_SEED_VOLUME=SEED_VOLUME)

    # ---------- steps ----------
    def steps(self, inputs: dict, keys, library: list) -> list:
        """[(label, done, run)], the hand pipeline's order (docs/DESIGN-KSA.md; native-harmonyos/ksa); the fonts first:
        this card has none, so where they come from is settled before the long steps."""
        d = self._done
        card = inputs.get("xci")
        return [
            ("系统字体（这张卡带里没有，从别处取）", lambda: d()["fonts"], lambda: self._fonts_step(keys, library, card)),
            ("读卡带镜像：本体和 4.0.0 更新的程序", lambda: d()["inspect"], lambda: self._inspect(card, keys)),
            ("核对游戏模块", self._modules_ok, self._check_modules),
            ("合并本体和 4.0.0 更新的 RomFS", lambda: d()["merge"], lambda: self._merge(card, keys)),
            ("改写游戏代码（main / subsdk0 / sdk）", lambda: d()["rewrite"], self._rewrite),
            ("客体库、运行时表和游戏数据", lambda: d()["guest"], self._guest),
            ("着色器翻译器（Z-A 的 NVN1 版）", lambda: d()["xlate"], self._xlate),
            ("着色器 1/2：SPIRV-Cross", lambda: d()["seed_spirvcross"], self._spirv_cross_bin),
            ("着色器 2/2：整份翻译、校验、补翻变体并打包", lambda: d()["seed"], self._seed),
            ("第三方静态库 libopus / libvpx", lambda: d()["deps"], self._deps),
            ("第三方静态库 dav1d（过场动画）", lambda: d()["dav1d"], self._dav1d),
        ]

    def _font_sources(self, keys, library: list, card=None) -> bool:
        """Somewhere fonts.extract can read the shared fonts from: a firmware dump (nx2h.local.json "firmware", or beside
        the keys) or a card image of another game (this game's card carries none; the player's Kirby card itself, tagged
        or not, never counts)."""
        from .. import fonts
        fw = config.local().get("firmware")
        if fw and Path(fw).is_dir():
            return True
        if keys and fonts.firmware_folders(Path(keys)):
            return True
        mine = str(Path(card).resolve()).lower() if card else ""
        return any(getattr(it, "kind", "") == "xci" and not any(scan.base_of(t) == self.title_id for t, _, _ in it.titles)
                   and str(Path(it.path).resolve()).lower() != mine for it in library or [])

    def _fonts_step(self, keys, library, card=None) -> bool:
        from .. import fonts
        if not fonts.ready() and not self._font_sources(keys, library, card):
            self.ev.red("星之卡比的卡带镜像不带系统字体（它的更新分区是空的）：在游戏文件夹里再放一张你自己的其他游戏的卡带镜像"
                        "（.xci，任何游戏都行），或把你主机导出的固件放在 prod.keys 所在文件夹旁边，再构建")
            return False
        return self._fonts(keys, library)

    def _clear_inspect(self) -> None:
        """inspect_xci_ksa.py's products (it keeps an ExeFS folder it finds, so a stopped or wrong one goes first)."""
        for d in ("base", "update", "control"):
            shutil.rmtree(self.ksa / d, ignore_errors=True)
        for f in ("control.json", "xci-inventory.json", "control.romfs.tmp"):
            (self.ksa / f).unlink(missing_ok=True)

    def _keys_file(self, keys):
        f = Path(keys) / "prod.keys" if keys else None
        if not f or not f.is_file():
            self.ev.red("读卡带镜像要用 prod.keys（你自己的 Switch 导出的）：用 -k 指定它所在的文件夹")
            return None
        return f

    def _inspect(self, card, keys) -> bool:
        if not card:
            self.ev.red("要读的卡带镜像没找到（需要含本体和 4.0.0 更新的 .xci）")
            return False
        kf = self._keys_file(keys)
        py = self._py_with(CRYPTOGRAPHY, "读卡带镜像") if kf else ""
        if not py:
            return False
        self._clear_inspect()
        self.ksa.mkdir(parents=True, exist_ok=True)
        # -B, not -I: cryptography may sit in the user's site-packages, and the readers come from the totk-android
        # checkout, which stays as it is
        if self._run("inspect", [py, "-B", "native-harmonyos/ksa/inspect_xci_ksa.py", str(card), "--keys", str(kf),
                                 "--out", "prepared/ksa", "--reference", str(self.upstream())], env=self._ksa_env())[0]:
            return False
        if not (self.exefs / "main").is_file():
            self.ev.red(f"{Path(card).name} 里没有更新的程序：要的是含本体和 4.0.0 更新的卡带镜像（1G+1U）")
            return False
        return True

    def _check_modules(self) -> bool:
        if self._modules_ok():
            return True
        e = self._expected_ids()
        if not e.get("build_id") or not e.get("exefs_sha256"):
            self.ev.red(f"后端 {self.root} 缺 {EXPECTED}（或读不出来）："
                        + ("把你手上那份完整的 NX2Harmony 重新完整解压到原处" if config.FROZEN
                           else "它是本仓库 backends/ 里的文件，用 git 恢复（git checkout -- backends）"))
        else:
            self._clear_inspect()   # so another card is read next time
            self.ev.red(f"卡带里的程序和 {EXPECTED} 对不上，不是 4.0.0（v327680）的星之卡比 新星同盟：读出的文件已删除，"
                        "换含 4.0.0 更新的卡带镜像重新构建")
        return False

    # ---------- the card as a folder of its own (merge_ksa.sh mounts a folder and takes its first *.xci) ----------
    def _stage_dirs(self, src: Path) -> list:
        return [self.prep / "nx2h-stage" / "card", config.WORK / "stage" / self.key / "card", src.parent / ".nx2h-stage" / "card"]

    def _stage(self, src: Path):
        """A folder whose only *.xci is the card, under a name ending in .xci (merge_ksa.sh takes `ls /base/*.xci | head
        -1`, which Linux matches case by case): the card's own folder when it holds no other; else a hard link (no copy)
        in the backend's ignored prepared/nx2h-stage, this app's work folder or a .nx2h-stage folder beside the card; else
        (another drive, a network or VM shared folder, exFAT: no hard link) a copy with progress in the first of the first
        two places with room for it. None (said why): none of these."""
        src = Path(src)
        name = src.stem + ".xci"
        try:
            here = [p.name for p in src.parent.iterdir() if p.is_file() and p.name.endswith(".xci")]
        except OSError:
            here = []
        if here == [src.name]:
            return src.parent
        places = self._stage_dirs(src)
        for d in places:
            dst = d / name
            try:
                d.mkdir(parents=True, exist_ok=True)
                self._clear(d, name)
                if dst.exists() and not self._same(src, dst):
                    dst.unlink()
                if not dst.exists():
                    os.link(src, dst)
                return d
            except OSError:
                continue
        size = src.stat().st_size
        for d in places[:2]:
            dst = d / name
            try:
                d.mkdir(parents=True, exist_ok=True)
                if dst.exists() and self._same(src, dst):
                    return d
                self._clear(d, "")
                if shutil.disk_usage(str(d)).free < size + (1 << 30):
                    continue
                self.ev.say(f"    {src.parent} 里还有别的卡带镜像，又建不了硬链接：复制 {src.name} 到 {d}"
                            f"（{size / 2**30:.1f} GB，用完就删）")
                self._copy(src, dst)
                return d
            except OSError as e:
                self.ev.say(f"    复制到 {d} 失败：{e}")
        self.ev.red(f"{src.parent} 里还有别的卡带镜像，建不了硬链接，也没有 {size / 2**30:.1f} GB 空位复制："
                    f"把 {src.name} 单独放进一个文件夹再试")
        return None

    def _unstage(self, src) -> None:
        """The link or copy made for the card once the merge is done: a file there with another link, or a whole copy of
        the card. The card's own folder is never touched."""
        if not src:
            return
        src = Path(src)
        for d in self._stage_dirs(src):
            try:
                if not d.is_dir() or d.resolve() == src.parent.resolve():
                    continue
                for f in d.iterdir():
                    if f.is_file() and (f.stat().st_nlink > 1 or (src.is_file() and not os.path.samefile(src, f)
                                                                 and self._same(src, f))):
                        f.unlink()
                d.rmdir()
                if d.parent.name == ".nx2h-stage":
                    d.parent.rmdir()
            except OSError:
                continue

    def merge_command(self, base: Path, keys: Path, env: dict) -> list:
        """docker run of merge_ksa.sh with the mounts its header names (an LF copy of it: a CRLF checkout stops dash)."""
        mounts = [(docker_path(self.upstream()), "/android", True), (docker_path(keys), "/keys", True),
                  (docker_path(base), "/base", True), (docker_path(self.ksa), "/work", False), (MERGE_VENV, "/venv", False),
                  (MERGE_XCI, "/xci", False), (docker_path(self.root), "/repo", True)]
        args = ["docker", "run", "--rm"]
        for src, guest, ro in mounts:
            args += ["-v", f"{src}:{guest}" + (":ro" if ro else "")]
        for k, v in env.items():
            args += ["-e", f"{k}={v}"]
        return args + ["python:3.14"] + self._lf("/repo/native-harmonyos/ksa/merge_ksa.sh", [])

    def _merge(self, card, keys) -> bool:
        """merge_ksa.sh (see the module's notes). A RomFS of another image there (merge_ksa.sh keeps a romfs.bin it finds)
        goes first. A failed first try that got no further than the downloads (no hactool built) runs once more with PyPI's
        own index."""
        if not card:
            self.ev.red("要合并的卡带镜像没找到（需要含本体和 4.0.0 更新的 .xci）")
            return False
        kf = self._keys_file(keys)
        if not kf:
            return False
        if not self.upstream().is_dir():
            self.ev.red(za_202.missing_mount(self.upstream(), "/android"))
            return False
        if self.romfs.exists() and not self._romfs_ok():
            shutil.rmtree(self.romfs, ignore_errors=True)
            self.ev.say("    已有的 RomFS 和记录的 4.0.0 不一致（或不完整），重新合并")
        if not self._ensure_base("python:3.14"):
            return False
        base = self._stage(Path(card))
        if not base:
            return False
        self.ksa.mkdir(parents=True, exist_ok=True)
        pip = mirrors.pip_env(self.ev.say)   # {} unless an index answered faster than PyPI
        attempts = [pip, {}] if pip else [{}]
        code = 1
        for i, env in enumerate(attempts):
            if i:
                self.ev.say("    换 PyPI 官方源再试一次")
            code = self._run("merge" if not i else f"merge-{i + 1}", self.merge_command(base, kf.parent, env))[0]
            if code:
                # merge_ksa.sh installs into /venv only when it has no Python yet: a half-made environment (pip stopped)
                # would stay broken in the volume, so it goes (made again next time, about a minute)
                proc.run(["docker", "volume", "rm", "-f", MERGE_VENV], capture_output=True)
            if not code or (self.ksa / "src" / "hactool" / "hactool").is_file():
                break   # done, or the downloads were: another package index would not help
        if code:
            # the card's copy in the volume is reused when its size matches: a bad copy (or a bad dump replaced by a good
            # one of the same size) would fail every later build the same way
            proc.run(["docker", "volume", "rm", "-f", MERGE_XCI], capture_output=True)
            if not (self.ksa / "src" / "hactool" / "hactool").is_file():
                self.ev.say("    合并要先从 GitHub 取 hactool 源码编译、从 Python 包源装几个包：多半是网络问题，网络好时重新构建"
                            "（已完成的步骤会跳过）")
            else:
                self.ev.say("    合并出的 RomFS 和移植时记录的 4.0.0 不一致，或 hactool 校验卡带没通过：卡带镜像可能不完整或已损坏"
                            "（看日志 merge），从你的主机重新导出一份完整的卡带镜像再构建；prod.keys 太旧也会这样")
            return False
        self._unstage(card)
        proc.run(["docker", "volume", "rm", "-f", MERGE_XCI], capture_output=True)   # merge_ksa.sh removed the copy itself
        return True

    def _rewrite(self) -> bool:
        """--skip-equiv, never --record: the Darwin images must come out as recorded, and equiv is not run again on them."""
        if not self._d2r():
            return False
        return self._docker("rewrite", D2R, [(self.root, "/repo", False)],
                            ["python3", "/repo/native-harmonyos/ksa/rewrite_ksa.py", "--exefs", "/repo/prepared/ksa/update/exefs",
                             "--out", "/repo/prepared/ksa/rewrite", "--skip-equiv"])

    def _guest(self) -> bool:
        """prepare_guest.py ksa327680: one nativegames-tools:1 run (the export and the runtime tables), then
        gen_embed_ohos.py and game_data_ohos.py with the same Python; no shell on the PC."""
        if not self._d2r():
            return False
        env = dict(self._ksa_env(), TOTK_SHARED_FONTS=str(self.fonts))
        return self._run("guest", [config.python(), "-I", "native-harmonyos/prepare_guest.py", VER], env=env)[0] == 0

    def _xlate_from_za(self) -> bool:
        """The Z-A backend's translator when it was built from the same sources (its build_xlate.sh and xlate_edits.py are
        this backend's, against the same pinned totk-android): copied, not built a second time."""
        try:
            za = config.backend_root("za_202")
        except KeyError:
            return False
        theirs = za / "artifacts" / "xlate-ohos"
        if not ((theirs / "totk_xlate").is_file() and (theirs / "totk_xlate.sha256").is_file()) \
                or theirs.resolve() == self.xlate.parent.resolve():
            return False

        def lf(p: Path):
            return p.read_bytes().replace(b"\r\n", b"\n") if p.is_file() else None
        if any(lf(za / rel) is None or lf(za / rel) != lf(self.root / rel) for rel in XLATE_SOURCES):
            return False
        self.xlate.parent.mkdir(parents=True, exist_ok=True)
        for name in ("totk_xlate", "totk_xlate.sha256"):   # the hash last, as the build writes it
            shutil.copy2(theirs / name, self.xlate.parent / name)
        self.ev.say(f"    复制自 {theirs}（Z-A 后端用同一份源码构建的）")
        return True

    def _xlate(self) -> bool:
        """Z-A's NVN1 translator (build_xlate.sh), not the Switch 2 one of the OoT backend."""
        return self._xlate_from_za() or za_202.Backend._xlate(self)

    def _spirv_cross_bin(self) -> bool:
        """Another backend's linux-x64 SPIRV-Cross (the same pin) when it has one, else built as za_202.py builds it."""
        self.spirv_cross.parent.mkdir(parents=True, exist_ok=True)
        for other, rel in SPIRV_CROSS_FROM:
            try:
                theirs = config.backend_root(other) / rel
            except KeyError:
                continue
            if theirs.is_file() and theirs.resolve() != self.spirv_cross.resolve():
                shutil.copy2(theirs, self.spirv_cross)
                self.ev.say(f"    复制自 {theirs}")
                return True
        snippet = ("set -e; SC=/repo/prepared/ksa/seed-build/spirv-cross; mkdir -p $SC/obj; rm -rf $SC.src; "
                   f"git clone -q https://github.com/KhronosGroup/SPIRV-Cross.git $SC.src; git -C $SC.src checkout -q {za_202.SPIRV_CROSS}; "
                   "for f in main spirv_cfg spirv_cpp spirv_cross spirv_cross_parsed_ir spirv_cross_util spirv_glsl spirv_hlsl "
                   "spirv_msl spirv_parser spirv_reflect; do echo $f; done | xargs -P $(nproc) -I{} g++ -O3 -DNDEBUG -std=c++11 "
                   "-Wno-deprecated-declarations -c $SC.src/{}.cpp -o $SC/obj/{}.o; g++ $SC/obj/*.o -o $SC/spirv-cross")
        return self._docker("spirv-cross", "python:3.14", [(self.root, "/repo", False)], ["sh", "-c", snippet])

    def seed_command(self, py: str) -> list:
        return [py, "-B", "native-harmonyos/ksa/ksa_seed.py", "--all", "--clean"]

    def _seed(self) -> bool:
        """ksa_seed.py --all on a fresh copy of the tracked variants list, then its variants.json checked (--all packs and
        exits 0 when the G-buffer or variants stage failed). An earlier run's pack and variants.json go first: this run's
        decide."""
        nx = self._need_nxnative()
        py = self._py_with(LZ4, "着色器种子") if nx else ""
        if not py:
            return False
        if not (self._seed_tools() and self._ensure_base("python:3.14")):
            return False
        tracked = self.root / "native-harmonyos" / "ksa" / VARIANTS
        if not tracked.is_file():
            self.ev.red(f"缺 {tracked}：星之卡比后端不完整，请用完整的 NX2Harmony 软件包")
            return False
        self.seed_build.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(tracked, self.variants)   # this run's copy: --all rewrites it, never the tracked one
        for f in (self.seed_build / "variants.json", self.seed / "seed.vkpack"):
            f.unlink(missing_ok=True)
        if self._run("seed", self.seed_command(py), env=self._seed_env())[0]:
            return False
        ok, why = self._variants_ok()
        if not ok:
            self.ev.red(f"着色器种子的变体没有补齐（{why}）：看日志 seed 和 {self.seed_build / 'variants.json'}，"
                        "修好后重新构建（种子会整份重做）")
        return ok

    def libs(self) -> bool:
        # the embed again when its paths are another PC's (common._embed_here: gen_embed_ohos.py's default module table,
        # main / subsdk0 / sdk, is this game's)
        if not self._embed_here("prepared/ksa"):
            return False
        return self._run("libs", [config.python(), "-I", "native-harmonyos/build_ohos.py", "--gpu", "vk", "--version", VER,
                                  "--guest", "prepared/ksa/embed"])[0] == 0

    # ---------- push ----------
    def push_list(self) -> list:
        """As ksa/push_ksa.ps1 -GameData -Fonts -RomFS -Seed sends them, in that order (game-ksa first: install() waits
        for that folder)."""
        g, r = self.game_data, self.romfs
        out = [(g / f, f"game-ksa/{f}") for f in ("runtime-tables.bin", "romfs-config.txt", "shared-fonts.txt")]
        out += [(f, f"game-ksa/fonts/{f.name}") for f in sorted(self.fonts.glob("*.bfttf"))]
        out += [(r / f, f"game-ksa/{f}") for f in ("runtime-index.bin", "romfs.bin")]
        out += [(self.seed / f, f"android/shaders/{VER}/{f}") for f in ("sb-align.txt", "seed.vkpack")]
        return out

    def push(self) -> bool:
        """push_ksa.ps1 -Fonts wants all six: the runtime reads them when a language asks."""
        n = len(list(self.fonts.glob("*.bfttf")))
        if n != 6:
            self.ev.red(f"{self.fonts} 里有 {n} 个系统字体文件（.bfttf），游戏要 6 个：删掉这个文件夹后重新构建")
            return False
        return super().push()   # the app stopped first (it maps the RomFS and the seed)
