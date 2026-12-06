"""Samurai Warriors 5 1.03 (010089A0117D4000, update 010089A0117D4800 v196608, NintendoSDK 10.6.0, NVN1, KTGL): the SW5
port's scripts (the SW5 backend project, its docs/DESIGN-SW5.md), in the order they were run by hand. A Switch 1 game on
Kirby Star Allies' host, so this module is ksa_v327680's with Samurai Warriors 5's inputs and steps. Its status is
games.tsv's. It was tested on the 20 GB phone (SGU-AL10) only (DESIGN-SW5.md S1): any phone may install it, and one with
less memory gets a note (phone_note) that the game may close itself when memory runs short.

  inputs   the game's card image (.xci, the base game; the scanner knows it only by its file name's [010089A0117D4000]
           tag) and the 1.03 update as an .nsz or .nsp (title 010089A0117D4800 from its ticket; a [v196608] tag or none),
           and prod.keys. Of several cards the one holding the port's base Program NCA (the expected file's
           program_nca.base, read from the card's plain partition tables without keys) is taken, a card whose update
           partition holds something (the system fonts) and with the fewest secure-partition entries first: modded copies
           of the same card hold the same NCA name among dozens of others. Of several updates the one holding
           program_nca.update first, an .nsp before an .nsz. The hashes decide below, never the names
  fonts    first, as the check before the long steps: nx2h/fonts.py's shared fonts (the clean card's update partition
           carries all five font titles; else a firmware dump or another of the player's cards, or the ones made for
           another game) -> prepared/sw5/shared-fonts
  update   native-harmonyos/sw5/decompress_sw5.sh in python:3.14 (an .nsz: NSZ's hash-verified NCA conversion, nsz 5.0.0
           in merge_sw5.sh's Python environment, a [CORRUPTED] NCA fails): -> prepared/sw5/containers/<name>.nsp, the only
           .nsp there, and a mark of the source (name, size, time) written last. An .nsp is hard-linked (else copied)
           there instead: the player's folder may hold other .nsp files (the DLC), and merge_sw5.sh takes the first
  inspect  native-harmonyos/sw5/inspect_sw5.py --base <card> --update <that .nsp> --keys --out prepared/sw5 --reference
           <totk-android> on a PC Python with cryptography: prepared/sw5/{base,update}/exefs, control/, inventory.json,
           control.json (last); then update/exefs against assets/expected-sw5-v196608.json (build IDs, every file's
           SHA-256) and base/exefs against its base_exefs_sha256
  merge    native-harmonyos/sw5/merge_sw5.sh in python:3.14 with the mounts its header names: the totk-android checkout
           (/android, read-only), the keys' folder (/keys, read-only), a folder whose only .xci is the card (/base,
           read-only: the card's own folder, else a hard link or a copy in prepared/nx2h-stage/card, Kirby's staging),
           prepared/sw5/containers (/update, read-only), prepared/sw5 (/work: hactool's source and build, the merge's
           temporary files and the RomFS, on the backend's drive; the reference wants the update NCA plus 18 GiB free
           there), the project (/repo, read-only: the expected file's RomFS record is only read), and two Docker volumes:
           its Python environment (/venv, nx2h-sw5-venv, which the update step made) and the card's copy hactool reads
           in 4 KiB pieces (/xci, nx2h-sw5-xci, the card's size; removed after the merge). hactool comes from GitHub, pip
           from the fastest package index (PYPI's own on a second try) -> prepared/sw5/romfs/{romfs.bin, index.json} with
           the recorded size, SHA-256 and 141 files
  rewrite  native-harmonyos/sw5/rewrite_sw5.py in nativegames-tools:1 (main, subsdk0, subsdk1, sdk; never --record): the
           Darwin images must reproduce the expected file's hashes, and step 7, the emulator equivalence check (equiv.py,
           several minutes for the four modules), runs as in the port's own builds: unicorn 2.1.4 in the image (tools_py)
  guest    native-harmonyos/prepare_guest.py sw5196608 (prepare_guest.sh's SW5 branch, no shell on the PC): one
           nativegames-tools:1 run exports main with game_patches_sw5.c (-DTOTK_GAME_SW5 -DGAME_SDK_OLD -DGAME_MOVIE_HOST,
           TOTK_EXPORT_SW5=1) and writes the runtime tables (sw5/prepare_runtime_sw5.py), then gen_embed_ohos.py ...
           sw5196608 (four modules) and game_data_ohos.py (romfs-config.txt, shared-fonts.txt, romfs/runtime-index.bin)
  xlate    Kirby's NVN1 translator with the two SW5 switches, built from this backend's own xlate/build_xlate.sh and
           xlate/xlate_edits.py in dotnet/sdk:10.0-noble-aot (za_202.py's build) -> artifacts/xlate-ohos/totk_xlate.
           sw5_seed.py takes only the tested build (bfacfb67) unless SW5_XLATE names the translator, and a .NET native
           build is not byte for byte the same on another PC: SW5_XLATE names it
  seed     1 SPIRV-Cross: another backend's (the same pin), else built in python:3.14
           2 native-harmonyos/sw5/sw5_seed.py --all --clean --no-export on a PC Python with lz4: S1's inventory with its
             eleven gates (gate 9 against nxnative's Hyrule Warriors: Age of Calamity map, dm/games/01002B00111A2000),
             the translation in python:3.14 workers on the Docker volume sw5-seed-nx2h (removed at the end; not the hand
             runs' sw5-seed-work), spirv-val, SSA and the audits in nativegames-tools:1, the classification, the texbuf /
             attrint variants and the variants list, the pairs, the pack -> prepared/sw5/seed-build/shaders/sw5196608/
             {seed.vkpack, sb-align.txt}. The three lists it rewrites are copies in seed-build (SW5_VARIANTS made again
             from the tracked list each run, SW5_FAILURES_TSV, SW5_IMG_HANDLE_TSV), so a build leaves the backend as it is.
             --all packs also when a later stage failed and then exits 1: done means exit 0, the pack its report
             describes, and variants.json with nothing missing, unlisted, not chosen or default lost and every variant of
             the tracked list in the seed (a note in prepared/sw5/nx2h-steps)
  bcpack   native-harmonyos/sw5/bcpack/bcpack.py build (host: the standard library; the work in nativegames-tools:1):
           the offline BC texture pack -> prepared/sw5/bcpack/pack/sw5.bcpack (about 3.9 GB) with build.json and
           check.json. --expect-sha256 the tested pack's when the merged RomFS is the recorded one (always, as the merge
           checks it). Exit 4, a pack whose self-checks all passed but whose bytes are not the tested ones (another
           compiler in a newer nativegames-tools:1 may pick other ETC2 blocks), is taken with a note naming its sha256;
           failed self-checks never are
  deps     libopus / libvpx and libdav1d (the movies): the package's or another backend's (the same pinned sources),
           else built
  libs     native-harmonyos/build_ohos.py --gpu vk --version sw5196608 --guest prepared/sw5/embed
  hap, install, push   common.py; push as sw5/push_sw5.ps1 and sw5/bcpack_push.ps1 send them: files/game-sw5,
           files/android/shaders/sw5196608 and files/android/bcpack (totk_napi.c GAME_DATA_DIR / GAME_DIR, and the
           bcpack folder it makes at start), the app stopped first (it maps the RomFS and the seed and keeps the pack open)
The scripts run without the hand runs' own switches (every SW5_* and KSA_* of the environment: other folders,
translator, volume, lists, the benchmark gates; TOTK_SHARED_FONTS); the ones this file sets name this backend's own
places. Before the first step the totk-android checkout is checked (za_202.upstream_ready). Every step whose output is
there is skipped, so a stopped build continues where it stopped."""
from __future__ import annotations

import json
import os
import re
import shutil
import struct
from pathlib import Path

from .. import config
from .. import mirrors
from .. import proc
from .. import scan
from . import ksa_v327680 as ksa
from . import mkw_v917504
from . import oot_v131072 as oot
from . import za_202
from .common import docker_path

D2R = za_202.D2R                             # nativegames-tools:1, from the port's tools/docker/d2r.Dockerfile
VER = "sw5196608"   # the port's name for this version: build_ohos.py --version, prepare_guest.py, the seed folder
UPDATE_TITLE = "010089A0117D4800"
MODULES = ("main", "subsdk0", "subsdk1", "sdk")   # runtime/loader.c names[NM] under TOTK_GAME_SW5, in this order
EXPECTED = "assets/expected-sw5-v196608.json"
AOC_MAP = "dm/games/01002B00111A2000/shader_map.tsv"   # nxnative's Age of Calamity map: the seed's gate 9 reads it
NXNATIVE_FILES = ("dm/gfx/tools/shader_split.py", "dm/games/game.py", AOC_MAP)   # what sw5_seed.py imports or reads
LISTS = (f"{VER}-variants.tsv", f"{VER}-xlate-failures.tsv", f"{VER}-img-handle-cs.tsv")   # native-harmonyos/sw5/<these>
CRYPTOGRAPHY = ksa.CRYPTOGRAPHY   # inspect_sw5.py (totk-android's NCA readers)
LZ4 = [("lz4.block", "lz4")]      # sw5_seed.py's inventory
# Docker volumes: sw5_seed.py's work volume (it takes sw5-seed-* only; not the hand runs' sw5-seed-work, whose seed the
# device fills of a hand build fork from), and merge_sw5.sh's /venv (decompress_sw5.sh's too: the same pins) and /xci
SEED_VOLUME = "sw5-seed-nx2h"
MERGE_VENV = "nx2h-sw5-venv"
MERGE_XCI = "nx2h-sw5-xci"
# variants.json lists that must be empty (sw5_seed.py variants() fails on these; refused, shadowed and invalid rows never
# reach the seed, and then the tracked-list check below fails instead)
VARIANT_FAILS = {"missing": "不在种子里", "unlisted": "没登记在 .vv 里", "not_chosen": "运行时选不到",
                 "default_lost": "默认变体因此选不到"}
# the tested pack (the port's prepared/sw5/bcpack/pack/sw5.bcpack.sha256, 2026-12-06; a fresh clone of 4b405a3 made the
# same): 3,931,010,976 B from the recorded 1.03 RomFS
BCPACK_SHA256 = "3679ba31f98e4c5deefffc1fa9e64ff5284af7ef37a2e131132b08d744cab50a"
SPIRV_CROSS_FROM = ksa.SPIRV_CROSS_FROM + (("ksa_v327680", "prepared/ksa/seed-build/spirv-cross/spirv-cross"),)
TESTED_PHONE_KB = mkw_v917504.TESTED_PHONE_KB   # SGU-AL10 (20 GB) reports 20,129,076 kB; a 16 GB phone well under


def _hfs0(f, off: int) -> list:
    """[(name, offset, size)] of the HFS0 partition at off: a card image's partition tables are plain (no keys)."""
    f.seek(off)
    head = f.read(16)
    if len(head) < 16 or head[:4] != b"HFS0":
        return []
    n, strsize = struct.unpack_from("<II", head, 4)
    if n > 4096 or strsize > 1 << 20:
        return []
    ents, strings = f.read(0x40 * n), f.read(strsize)
    if len(ents) < 0x40 * n:
        return []
    data = off + 16 + 0x40 * n + strsize
    out = []
    for i in range(n):
        o, size, name_off = struct.unpack_from("<QQI", ents, 0x40 * i)
        end = strings.find(b"\0", name_off)
        out.append((strings[name_off:end if end >= 0 else None].decode("utf-8", "replace"), data + o, size))
    return out


def card_contents(path):
    """{root partition: [its entry names]} of a card image (update, normal, secure, ...), read without keys; None when
    the file is no card image or cannot be read: no card header, no secure partition, or a partition running past the
    file's end (a dump cut short; a trimmed one ends with its secure partition)."""
    try:
        with open(path, "rb") as f:
            end = os.fstat(f.fileno()).st_size
            f.seek(0x100)
            if f.read(4) != b"HEAD":
                return None
            f.seek(0x130)
            root = struct.unpack("<Q", f.read(8))[0]
            if root + 16 > end:
                return None
            parts = _hfs0(f, root)
            if not any(n == "secure" for n, _, _ in parts) or any(off + size > end for _, off, size in parts):
                return None
            return {name: [n for n, _, _ in _hfs0(f, off)] for name, off, _ in parts}
    except (OSError, struct.error, ValueError, OverflowError):
        return None


def pfs0_contents(path) -> list:
    """The entry names of an .nsp / .nsz (a plain PFS0); [] when unreadable."""
    try:
        with open(path, "rb") as f:
            return scan.pfs0_names(f)
    except OSError:
        return []


class Backend(ksa.Backend):
    key = "sw5_v196608"
    title_id = "010089A0117D4000"
    name = "战国无双 5"
    version = "1.03"
    update = "v196608"
    slug = "sw5"
    log_name = "sw5"
    # prepared/sw5 after a full build: about 25 GB (RomFS 9.9, seed folder about 8.4 without its loose export, BC pack
    # 3.9, the update NSP 0.3, rewrite 0.15), plus the merge's temporary update NCA and image beside the RomFS
    # (extract_update_romfs.py wants the update NCA plus 18 GiB free there)
    disk_gb = 45
    # rewrite_sw5.py runs step 7 (equiv.py) as the port's builds did, which imports unicorn; _seed_tools adds it to an
    # image built from another backend's Dockerfile without it (spirv-val / spirv-opt for the seed the same way)
    tools_py = (("unicorn", "unicorn==2.1.4"),)

    phone_mem_kb = mkw_v917504.Backend.phone_mem_kb

    def __init__(self, ev, hdc):
        super().__init__(ev, hdc)
        s = self.sw5 = self.prep / "sw5"
        self.ksa = s   # what Kirby's inherited helpers call their folder (_inspected): never prepared/ksa here
        self.exefs = s / "update" / "exefs"
        self.base_exefs = s / "base" / "exefs"
        self.containers = s / "containers"   # the update's .nsp, alone (merge_sw5.sh's /update)
        self.rewritten = s / "rewrite" / "rewritten"
        self.game_data = s / "game-data"
        self.romfs = s / "romfs"
        self.fonts = s / "shared-fonts"
        self.embed = s / "embed"
        self.seed_build = s / "seed-build"
        self.seed = self.seed_build / "shaders" / VER
        self.spirv_cross = self.seed_build / "spirv-cross" / "spirv-cross"
        self.variants = self.seed_build / LISTS[0]
        self.bcpack = s / "bcpack"
        self.notes = s / "nx2h-steps"
        self.xlate = self.root / "artifacts" / "xlate-ohos" / "totk_xlate"

    # ---------- what is there ----------
    def _done(self) -> dict:
        """Each step's product, from file checks only; the ExeFS hashes (_modules_ok) are checked in prepare() only."""
        g = self.game_data
        seed = self._seed_ok()
        return {
            "fonts": (self.fonts / "manifest.json").is_file(),
            "update": self._update_ready(None),
            "inspect": self._inspected(),
            "merge": self._romfs_ok(),
            "rewrite": self._rewrite_ok(),
            "guest": self._guest_current() and all((g / f).is_file() for f in
                                                   ("runtime-tables.bin", "romfs-config.txt", "shared-fonts.txt"))
                     and (self.romfs / "runtime-index.bin").is_file(),
            "xlate": self.xlate.is_file() and self.xlate.with_name("totk_xlate.sha256").is_file(),   # the hash last
            "seed_spirvcross": seed or self.spirv_cross.is_file(),
            "seed": seed,
            "bcpack": self._bcpack_ok(),
            "deps": self.opus.is_file() and self.vpx.is_file(),
            "dav1d": self.dav1d.is_file(),
        }

    def _inspected(self) -> bool:
        """inspect_sw5.py writes control.json after both ExeFS folders."""
        return (self.sw5 / "control.json").is_file() and (self.exefs / "main").is_file() \
            and (self.base_exefs / "main").is_file()

    def _expected_ids(self) -> dict:
        """assets/expected-sw5-v196608.json: program_nca, build_id, exefs_sha256, base_exefs_sha256, rewritten_sha256,
        romfs."""
        if self._expected is None:
            try:
                self._expected = json.loads((self.root / EXPECTED).read_text(encoding="utf-8"))
            except (OSError, ValueError):
                self._expected = {}
        return self._expected

    def _base_ok(self) -> bool:
        """The base card's ExeFS (inspect_sw5.py's base/exefs) is the one the port recorded (base_exefs_sha256)."""
        want = self._expected_ids().get("base_exefs_sha256") or {}
        return bool(want) and all((self.base_exefs / n).is_file() and oot.sha256(self.base_exefs / n) == h
                                  for n, h in want.items())

    def _modules_ok(self) -> bool:
        """The update's ExeFS (build IDs, every file's SHA-256: the OoT check) and the base card's."""
        return super()._modules_ok() and self._base_ok()

    def _rewrite_ok(self) -> bool:
        """rewrite_sw5.py's phase12-validation.json (written last) passed, on this game's ExeFS, with the recorded Darwin
        images and a passing equivalence check of each module."""
        try:
            r = json.loads((self.rewritten / "phase12-validation.json").read_text(encoding="utf-8"))
        except (OSError, ValueError):
            return False
        e = self._expected_ids()
        want, rec = e.get("exefs_sha256") or {}, e.get("rewritten_sha256") or {}
        got, darwin, equiv = r.get("module_file_sha256") or {}, r.get("darwin_image_sha256") or {}, r.get("equiv") or {}
        return r.get("status") == "pass" and r.get("rom_version") == self.update and bool(want) and bool(rec) \
            and all(got.get(f"exefs/{m}") == want.get(m) and darwin.get(m) == rec.get(f"{m}.patched.bin")
                    and (equiv.get(m) or {}).get("ok") is True for m in MODULES)

    def _guest_current(self) -> bool:
        """The guest sources come from main's exported text, and that from today's patches and rewrite (prepare_guest.py
        compiles game_patches_sw5.c with export_text.c)."""
        x0, mod = self.sw5 / "x0" / "main.x0.bin", self.embed / "guest_modules.c"
        if not (x0.is_file() and mod.is_file()):
            return False
        nh = self.root / "native-harmonyos"
        sources = [nh / "overlay/runtime/game_patches_sw5.c", nh / "tools/export_text.c", self.rewritten / "phase12-validation.json"]
        newest = max((p.stat().st_mtime for p in sources if p.is_file()), default=0)
        return x0.stat().st_mtime >= newest and mod.stat().st_mtime >= x0.stat().st_mtime

    def _tracked(self, i: int = 0) -> Path:
        return self.root / "native-harmonyos" / "sw5" / LISTS[i]

    def _variants_ok(self, say: bool = False) -> tuple:
        """(True, '') when sw5_seed.py's variants.json (its --variants pass of this run; the seed step removes an earlier
        one first) lists nothing missing, unlisted, not chosen or default lost, and every variant of the tracked list is
        in the seed (its sha1 map). Else (False, why). say: also tell how many variants' modules differ from the tested
        ones (the sha1s the tracked list records; a translator built on this PC is not byte-identical: only counted)."""
        try:
            res = json.loads((self.seed_build / "variants.json").read_text(encoding="utf-8"))
        except (OSError, ValueError):
            return False, "没有 variants.json：补翻变体一步没有跑完"
        bad = [f"{len(res[k])} 个{what}" for k, what in VARIANT_FAILS.items() if res.get(k)]
        if bad:
            return False, "、".join(bad)
        try:
            want = {l.split("\t", 1)[0] for l in self._tracked().read_text(encoding="utf-8").splitlines()
                    if l.strip() and not l.startswith("#")}
        except OSError:
            return False, f"缺 {self._tracked()}"
        lost = sorted(want - set(res.get("sha1") or {}))
        if lost:
            return False, f"受版本控制的变体表里有 {len(lost)} 个不在种子里（例如 {lost[0][:20]}…）"
        if say:
            other = res.get("other") or []
            self.ev.say(f"    变体表 {len(want)} 个都在种子里；记录了测试版 SHA-1 的 {res.get('same', 0) + len(other)} 个里 "
                        f"{len(other)} 个和测试版的模块不同（本机构建的翻译器），只记录")
        return True, ""

    def _seed_ok(self) -> bool:
        """This backend's seed run finished (its note: exit 0 and the checks below), the pack its report describes, and
        the variants for today's tracked list (a newer backend may list more, and then the seed is made again)."""
        pack = self.seed / "seed.vkpack"
        if not (self._noted("seed") and pack.is_file() and (self.seed / "sb-align.txt").is_file()):
            return False
        try:
            rep = json.loads((self.seed_build / "seed-report.json").read_text(encoding="utf-8"))
        except (OSError, ValueError):
            return False
        return (rep.get("seed") or {}).get("bytes") == pack.stat().st_size and self._variants_ok()[0]

    def _romfs_expected(self) -> bool:
        """The merged RomFS's own record (index.json, written by the verified merge) is the expected file's 1.03 image:
        the BC pack must then be the tested one."""
        want = (self._expected_ids().get("romfs") or {}).get("romfs_sha256")
        try:
            got = json.loads((self.romfs / "index.json").read_text(encoding="utf-8")).get("romfs_sha256")
        except (OSError, ValueError):
            return False
        return bool(want) and got == want

    def _bcpack_ok(self) -> bool:
        """bcpack.py's pack with its build.json (written after the pack: its size, sha256 and the self-checks' verdict) and
        check.json saying they passed; the tested pack's sha256 when the RomFS is the recorded one, or the sha256 a run
        took with a note (exit 4 with every self-check passed, _bcpack_step)."""
        p = self.bcpack / "pack"
        pack = p / "sw5.bcpack"
        try:
            bj = json.loads((p / "build.json").read_text(encoding="utf-8"))
            cj = json.loads((p / "check.json").read_text(encoding="utf-8"))
            size = pack.stat().st_size
        except (OSError, ValueError):
            return False
        return bj.get("file_size") == size and bool(bj.get("sha256")) and (bj.get("driver") or {}).get("checks") == "passed" \
            and cj.get("ok") is True and (not self._romfs_expected() or bj.get("sha256") in (BCPACK_SHA256, self._bcpack_taken()))

    def _bcpack_taken(self):
        """The sha256 of a pack taken although it is not the tested one (its note: <time>, that sha256, the tested pack's
        it stood in for), while the tested pack is still that one; else None (a later backend's builder makes it anew)."""
        try:
            f = (self.notes / "bcpack-other.txt").read_text(encoding="utf-8").strip().split("\t")
        except OSError:
            return None
        return (f[1].strip() or None) if len(f) > 2 and f[2].strip() == BCPACK_SHA256 else None

    def _bcpack_checks(self):
        """(build.json's sha256, whether its self-checks passed and check.json says ok) of the pack there."""
        p = self.bcpack / "pack"
        try:
            bj = json.loads((p / "build.json").read_text(encoding="utf-8"))
            cj = json.loads((p / "check.json").read_text(encoding="utf-8"))
        except (OSError, ValueError):
            return None, False
        return bj.get("sha256"), (bj.get("driver") or {}).get("checks") == "passed" and cj.get("ok") is True

    def _update_id(self, upd: Path) -> str:
        """The mark of the update the staged .nsp was made from: its name, size and time."""
        st = upd.stat()
        return f"{upd.name} {st.st_size} {int(st.st_mtime)}"

    def _staged_update(self):
        """prepared/sw5/containers' only .nsp, or None."""
        nsps = sorted(self.containers.glob("*.nsp")) if self.containers.is_dir() else []
        return nsps[0] if len(nsps) == 1 and nsps[0].stat().st_size else None

    def _update_ready(self, upd) -> bool:
        """The staged .nsp with its mark (written last); made from upd when one is given."""
        nsp = self._staged_update()
        if not nsp:
            return False
        try:
            mark = nsp.with_name(nsp.name + ".done").read_text(encoding="utf-8").strip()
        except OSError:
            return False
        try:
            return not upd or mark == self._update_id(Path(upd))
        except OSError:
            return False

    def needs_nxnative(self) -> bool:
        """The seed's inventory reads nxnative's shader_split.py and Age of Calamity's map."""
        return not self._seed_ok()

    # ---------- the inputs ----------
    def pick_inputs(self, items) -> tuple:
        """The card image of this game holding the port's base Program NCA (the clean card ranked first) and the 1.03
        update (.nsp or .nsz, its v196608 or no version tag; the one holding the update's Program NCA first)."""
        e = self._expected_ids().get("program_nca") or {}
        base_nca, upd_nca = (e.get("base") or "").lower(), (e.get("update") or "").lower()

        def ours(it):
            return any(t.upper() == self.title_id and r == "base" for t, _, r in it.titles)
        cards = [it for it in items if it.kind == "xci" and ours(it)]
        ranked, unread = [], []
        for it in cards:
            c = card_contents(it.path)
            if c is None:
                unread.append(it.path.name)
                continue
            secure = [n.lower() for n in c.get("secure") or []]
            if base_nca and base_nca not in secure:
                continue
            ranked.append(((not c.get("update"), len(secure), str(it.path).lower()), it))
        ranked.sort(key=lambda r: r[0])
        problems = []
        card = ranked[0][1].path if ranked else None
        if not card and cards and len(unread) == len(cards):
            problems.append(f"战国无双 5 的卡带镜像读不了（{'、'.join(unread)}）：文件不完整、被占用，或不是卡带镜像")
        elif not card and cards:
            problems.append(f"{len(cards) - len(unread)} 张战国无双 5 的卡带镜像里都没有移植时用的本体程序（{base_nca or '记录缺失'}）："
                            "要原版卡带镜像（.xci，未改动的；改过的 MOD 卡带不行）"
                            + (f"；另有 {len(unread)} 张读不了（{'、'.join(unread)}）" if unread else ""))
        elif not card:
            other = sorted({it.kind for it in items if it.kind != "xci" and ours(it)})
            problems.append(f"缺战国无双 5 的卡带镜像（.xci，文件名里要有 [{self.title_id}]）"
                            + (f"；{' / '.join('.' + k for k in other)} 的本体这里还不支持，要未压缩的卡带镜像 .xci" if other else ""))
        updates, versions = [], set()
        for it in items:
            if it.kind not in ("nsp", "nsz"):
                continue
            v = next((v for t, v, r in it.titles if t.upper() == UPDATE_TITLE and r == "update"), "")
            if v in (self.update, None):
                updates.append(it)
            elif v:
                versions.add(v)

        def holds(it):
            stems = {n.lower().rsplit(".", 1)[0] for n in pfs0_contents(it.path)}
            return bool(upd_nca) and upd_nca.rsplit(".", 1)[0] in stems
        updates.sort(key=lambda it: (not holds(it), it.kind != "nsp", str(it.path).lower()))
        upd = updates[0].path if updates else None
        if not upd:
            problems.append(f"缺战国无双 5 的 1.03 更新（.nsz 或 .nsp，[{UPDATE_TITLE}]，文件名带 [{self.update}] 或不带版本）"
                            + (f"；找到的是 {'、'.join(sorted(versions))}，要 1.03（{self.update}）" if versions else ""))
        return {"xci": card, "update": upd}, problems

    # ---------- what the steps need ----------
    def nxnative(self):
        """seedds/nxnative (MIT) with what sw5_seed.py imports and reads (shader_split.py, dm/games/game.py, Age of
        Calamity's shader_map.tsv): NXNATIVE, nx2h.local.json "nxnative", else beside this app's checkout or the backend;
        None: not found."""
        if not self._nxnative:
            places = [os.environ.get("NXNATIVE"), config.local().get("nxnative")]
            places = [Path(p) for p in places if p] + [config.REPO.parent / "nxnative", self.root.parent / "nxnative"]
            self._nxnative = next((p for p in places if all((p / f).is_file() for f in NXNATIVE_FILES)), None)
        return self._nxnative

    def _need_nxnative(self):
        nx = self.nxnative()
        if not nx:
            self.ev.red(f"缺 nxnative 仓库（着色器种子要用它的 shader_split.py 和 {AOC_MAP}）：" + self.nxnative_how())
        return nx

    def _env(self) -> dict:
        """common.py's, without the hand runs' own switches (every SW5_* and KSA_*: other folders, translator, lists,
        volumes, the benchmark gates; TOTK_SHARED_FONTS), with this backend's folder as SW5_PREP and this build's Python
        first on PATH: build_hap.ps1 runs `python -B sw5/hap_lib_check.py` (which must run) and the icon tool (which
        stands aside when NX2 has swapped the icon in); sw5_seed.py starts its children with the Python that runs it."""
        env = super()._env()
        for k in [k for k in env if k.upper().startswith(("SW5_", "KSA_")) or k.upper() == "TOTK_SHARED_FONTS"]:
            env.pop(k)
        env["SW5_PREP"] = str(self.sw5)
        if config.python():
            env["PATH"] = str(Path(config.python()).parent) + os.pathsep + env.get("PATH", "")
        return env

    def _ksa_env(self) -> dict:
        """_env() plus what the port's scripts read: NXNATIVE, the image every step here uses (TOTK_D2R_IMAGE, which the
        backend's local.ohos.env would otherwise give prepare_guest.py), no .pyc beside the scripts."""
        env = self._env()
        env["TOTK_D2R_IMAGE"] = D2R
        env["PYTHONDONTWRITEBYTECODE"] = "1"
        nx = self.nxnative()
        if nx:
            env["NXNATIVE"] = str(nx)
        return env

    def _seed_env(self) -> dict:
        """sw5_seed.py's places, all this backend's: the build folder, the merged RomFS, the update's main, the translator
        (named, so a translator built here is taken), SPIRV-Cross, the work volume and the copies of the three lists it
        writes (in the build folder: the tracked ones stay as they are)."""
        b = self.seed_build
        return dict(self._ksa_env(), SW5_SEED_BUILD=str(b), SW5_ROMFS=str(self.romfs), SW5_MAIN=str(self.exefs / "main"),
                    SW5_XLATE=str(self.xlate), SW5_SPIRV_CROSS=str(self.spirv_cross), SW5_SEED_VOLUME=SEED_VOLUME,
                    SW5_VARIANTS=str(self.variants), SW5_FAILURES_TSV=str(b / LISTS[1]), SW5_IMG_HANDLE_TSV=str(b / LISTS[2]))

    # ---------- steps ----------
    def steps(self, inputs: dict, keys, library: list) -> list:
        """[(label, done, run)], the hand pipeline's order (docs/DESIGN-SW5.md section 6; native-harmonyos/sw5); the fonts
        first, so where they come from is settled before the long steps."""
        d = self._done
        card, upd = inputs.get("xci"), inputs.get("update")
        made = lambda: not self.needs_inputs()   # everything made from the game files is there
        return [
            ("系统字体", lambda: d()["fonts"], lambda: self._fonts_step(keys, library, card)),
            ("1.03 更新：NSZ 解压成 NSP（NSP 直接用）", lambda: made() or self._update_ready(upd), lambda: self._decompress(upd, keys)),
            ("读卡带镜像和 1.03 更新：本体和更新的程序", lambda: d()["inspect"], lambda: self._inspect(card, keys)),
            ("核对游戏模块", self._modules_ok, lambda: self._check_modules(card)),
            ("合并本体和 1.03 更新的 RomFS", lambda: d()["merge"], lambda: self._merge(card, keys)),
            ("改写游戏代码（main / subsdk0 / subsdk1 / sdk，含等价检查）", lambda: d()["rewrite"], self._rewrite),
            ("客体库、运行时表和游戏数据", lambda: d()["guest"], self._guest),
            ("着色器翻译器（NVN1 版，用这个后端的源码构建）", lambda: d()["xlate"], self._xlate),
            ("着色器 1/2：SPIRV-Cross", lambda: d()["seed_spirvcross"], self._spirv_cross_bin),
            ("着色器 2/2：整份翻译、校验、分类、补翻变体并打包（约 40 分钟）", lambda: d()["seed"], self._seed),
            ("BC 纹理包（约 2 分钟）", lambda: d()["bcpack"], self._bcpack_step),
            ("第三方静态库 libopus / libvpx", lambda: d()["deps"], self._deps),
            ("第三方静态库 dav1d（过场动画）", lambda: d()["dav1d"], self._dav1d),
        ]

    def _font_sources(self, keys, library: list, card=None) -> bool:
        """Somewhere fonts.extract can read the shared fonts from: a firmware dump (nx2h.local.json "firmware", or beside
        the keys) or any card image (this game's clean card carries them in its update partition)."""
        from .. import fonts
        fw = config.local().get("firmware")
        if fw and Path(fw).is_dir():
            return True
        if keys and fonts.firmware_folders(Path(keys)):
            return True
        return any(getattr(it, "kind", "") == "xci" for it in library or [])

    def _fonts_step(self, keys, library, card=None) -> bool:
        """nx2h/fonts.py's shared fonts, the chosen card tried first (the modded copies of it have an empty update
        partition and only cost a failed read each)."""
        from .. import fonts
        if not fonts.ready() and not self._font_sources(keys, library, card):
            self.ev.red("系统字体要从卡带镜像的更新分区或主机固件里取：在游戏文件夹里放战国无双 5 的原版卡带镜像"
                        "（.xci，它带着系统字体）或你自己的其他游戏卡带镜像，或把你主机导出的固件放在 prod.keys 所在文件夹旁边，再构建")
            return False
        mine = str(Path(card).resolve()).lower() if card else ""
        first = [it for it in library or [] if mine and str(Path(it.path).resolve()).lower() == mine]
        return self._fonts(keys, first + [it for it in library or [] if it not in first])

    # ---------- the update: an .nsp alone in prepared/sw5/containers ----------
    def decompress_command(self, nsz: Path, keys: Path, env: dict) -> list:
        """docker run of decompress_sw5.sh with the mounts its header names (an LF copy of it: a CRLF checkout stops dash);
        the file is named in the command, so the other files of its folder do not matter."""
        mounts = [(docker_path(keys), "/keys", True), (docker_path(nsz.parent), "/in", True), (docker_path(self.sw5), "/work", False),
                  (MERGE_VENV, "/venv", False), (docker_path(self.root), "/repo", True)]
        args = ["docker", "run", "--rm"]
        for src, guest, ro in mounts:
            args += ["-v", f"{src}:{guest}" + (":ro" if ro else "")]
        for k, v in env.items():
            args += ["-e", f"{k}={v}"]
        return args + ["python:3.14"] + self._lf("/repo/native-harmonyos/sw5/decompress_sw5.sh", [nsz.name])

    def _stage_update(self, nsp: Path) -> bool:
        """The player's .nsp as the only .nsp of prepared/sw5/containers: a hard link (no copy), else a copy (281 MB); its
        mark last."""
        shutil.rmtree(self.containers, ignore_errors=True)
        self.containers.mkdir(parents=True, exist_ok=True)
        dst = self.containers / (nsp.stem + ".nsp")
        try:
            os.link(nsp, dst)
        except OSError:
            try:
                self._copy(nsp, dst)
            except OSError as e:
                self.ev.red(f"复制 {nsp.name} 到 {self.containers} 失败：{e}")
                return False
        dst.with_name(dst.name + ".done").write_text(self._update_id(nsp) + "\n", encoding="utf-8")
        return True

    def _decompress(self, upd, keys) -> bool:
        """decompress_sw5.sh for an .nsz (a first try that got no further than pip runs once more with PyPI's own index;
        the Python environment it made goes after a failure, as the merge's); an .nsp is staged as it is."""
        if not upd:
            self.ev.red("要用的 1.03 更新没找到（需要 [010089A0117D4800] 的 .nsz 或 .nsp）")
            return False
        upd = Path(upd)
        if upd.suffix.lower() == ".nsp":
            return self._stage_update(upd)
        kf = self._keys_file(keys)
        if not kf or not self._ensure_base("python:3.14"):
            return False
        self.sw5.mkdir(parents=True, exist_ok=True)
        pip = mirrors.pip_env(self.ev.say)   # {} unless an index answered faster than PyPI
        code, lines = 1, []

        def unreadable(lines):   # decompress_sw5.sh's own refusals, before pip: the mount or the file, not the network
            return any(l.endswith(" in /in") or l.endswith("is not an .nsz") for l in lines)

        def refused(code, lines):   # docker run itself failed (a mount, the disk, the daemon): the script never ran
            return code == 125 or any(l.startswith("docker: ") for l in lines)
        for i, env in enumerate([pip, {}] if pip else [{}]):
            if i:
                self.ev.say("    换 PyPI 官方源再试一次")
            code, lines = self._run("decompress" if not i else f"decompress-{i + 1}",
                                    self.decompress_command(upd, kf.parent, dict(env, SW5_UPDATE_ID=self._update_id(upd))))
            if code and not refused(code, lines):
                proc.run(["docker", "volume", "rm", "-f", MERGE_VENV], capture_output=True)
            if not code or unreadable(lines) or refused(code, lines) or any(l.startswith("nsz ready") for l in lines):
                break   # done, the file, Docker, or the packages were there: another package index would not help
        if code:
            if any("CORRUPTED" in l or "hash check" in l for l in lines):
                self.ev.say(f"    {upd.name} 没通过 NSZ 的 NCA 哈希校验：文件下载不完整或已损坏，重新取一份 1.03 更新再构建")
            elif refused(code, lines):
                self.ev.say(f"    Docker 没能启动解压的容器（看日志里 docker: 开头的那行）：确认 Docker Desktop 在运行、能访问 {upd.parent}"
                            " 所在的盘，网络盘或拔掉的移动硬盘不行；也可以把更新文件放到本机硬盘上再构建")
            elif unreadable(lines):
                self.ev.say(f"    Docker 里读不到 {upd.name}：确认文件还在、没有被别的程序占用，Docker Desktop 能访问它所在的盘")
            elif not any(l.startswith("nsz ready") for l in lines):
                self.ev.say("    解压前要从 Python 包源装 nsz 等几个包：多半是网络问题，网络好时重新构建（已完成的步骤会跳过）")
            else:
                self.ev.say("    看日志 decompress；prod.keys 太旧（缺这个更新的密钥）也会这样")
            return False
        return self._update_ready(upd)

    # ---------- inspect, check, merge ----------
    def _clear_inspect(self) -> None:
        """inspect_sw5.py's products (it keeps an ExeFS folder it finds, so a stopped or wrong one goes first)."""
        for d in ("base", "update", "control"):
            shutil.rmtree(self.sw5 / d, ignore_errors=True)
        for f in ("control.json", "inventory.json", "control.romfs.tmp"):
            (self.sw5 / f).unlink(missing_ok=True)

    def _inspect(self, card, keys) -> bool:
        if not card:
            self.ev.red("要读的卡带镜像没找到（需要战国无双 5 的原版 .xci）")
            return False
        nsp = self._staged_update()
        if not nsp:
            self.ev.red(f"{self.containers} 里没有 1.03 更新的 .nsp：上一步没有完成")
            return False
        kf = self._keys_file(keys)
        py = self._py_with(CRYPTOGRAPHY, "读卡带镜像") if kf else ""
        if not py:
            return False
        self._clear_inspect()
        self.sw5.mkdir(parents=True, exist_ok=True)
        # -B, not -I: cryptography may sit in the user's site-packages, and the readers come from the totk-android
        # checkout, which stays as it is
        if self._run("inspect", [py, "-B", "native-harmonyos/sw5/inspect_sw5.py", "--base", str(card), "--update", str(nsp),
                                 "--keys", str(kf), "--out", "prepared/sw5", "--reference", str(self.upstream())],
                     env=self._ksa_env())[0]:
            return False
        if not self._inspected():
            self.ev.red("读卡带镜像和更新没有写出两边的程序（看日志 inspect）")
            return False
        return True

    def _check_modules(self, card=None) -> bool:
        if self._modules_ok():
            return True
        e = self._expected_ids()
        if not e.get("build_id") or not e.get("exefs_sha256"):
            self.ev.red(f"后端 {self.root} 缺 {EXPECTED}（或读不出来）："
                        + ("把你手上那份完整的 NX2Harmony 重新完整解压到原处" if config.FROZEN
                           else "它是本仓库 backends/ 里的文件，用 git 恢复（git checkout -- backends）"))
            return False
        upd_ok = oot.Backend._modules_ok(self)
        self._clear_inspect()   # so other files are read next time
        if not upd_ok:
            self.ev.red(f"1.03 更新里的程序和 {EXPECTED} 对不上，不是 1.03（{self.update}）的战国无双 5 更新："
                        "读出的文件已删除，换 1.03 更新（[010089A0117D4800]）重新构建")
        else:
            self.ev.red(f"卡带镜像{(' ' + Path(card).name) if card else ''}里的本体程序和移植时记录的不一致（改过的卡带？）："
                        "读出的文件已删除，换原版卡带镜像重新构建")
        return False

    def merge_command(self, base: Path, keys: Path, env: dict) -> list:
        """docker run of merge_sw5.sh with the mounts its header names (an LF copy of it: a CRLF checkout stops dash)."""
        mounts = [(docker_path(self.upstream()), "/android", True), (docker_path(keys), "/keys", True),
                  (docker_path(base), "/base", True), (docker_path(self.containers), "/update", True),
                  (docker_path(self.sw5), "/work", False), (MERGE_VENV, "/venv", False), (MERGE_XCI, "/xci", False),
                  (docker_path(self.root), "/repo", True)]
        args = ["docker", "run", "--rm"]
        for src, guest, ro in mounts:
            args += ["-v", f"{src}:{guest}" + (":ro" if ro else "")]
        for k, v in env.items():
            args += ["-e", f"{k}={v}"]
        return args + ["python:3.14"] + self._lf("/repo/native-harmonyos/sw5/merge_sw5.sh", [])

    def _merge(self, card, keys) -> bool:
        """merge_sw5.sh (see the module's notes), as Kirby's merge: a RomFS of another image there (merge_sw5.sh keeps a
        romfs.bin it finds) goes first; a failed first try that got no further than the downloads (no hactool built) runs
        once more with PyPI's own index; the Python environment goes after a failure, the card's copy always."""
        if not card:
            self.ev.red("要合并的卡带镜像没找到（需要战国无双 5 的原版 .xci）")
            return False
        if not self._staged_update():
            self.ev.red(f"{self.containers} 里没有 1.03 更新的 .nsp：重新构建（解压这一步会再做）")
            return False
        kf = self._keys_file(keys)
        if not kf:
            return False
        if not self.upstream().is_dir():
            self.ev.red(za_202.missing_mount(self.upstream(), "/android"))
            return False
        if self.romfs.exists() and not self._romfs_ok():
            shutil.rmtree(self.romfs, ignore_errors=True)
            self.ev.say("    已有的 RomFS 和记录的 1.03 不一致（或不完整），重新合并")
        if not self._ensure_base("python:3.14"):
            return False
        base = self._stage(Path(card))
        if not base:
            return False
        self.sw5.mkdir(parents=True, exist_ok=True)
        hactool = self.sw5 / "src" / "hactool" / "hactool"
        pip = mirrors.pip_env(self.ev.say)
        code = 1
        for i, env in enumerate([pip, {}] if pip else [{}]):
            if i:
                self.ev.say("    换 PyPI 官方源再试一次")
            code = self._run("merge" if not i else f"merge-{i + 1}", self.merge_command(base, kf.parent, env))[0]
            if code:
                proc.run(["docker", "volume", "rm", "-f", MERGE_VENV], capture_output=True)
            if not code or hactool.is_file():
                break
        if code:
            proc.run(["docker", "volume", "rm", "-f", MERGE_XCI], capture_output=True)
            if not hactool.is_file():
                self.ev.say("    合并要先从 GitHub 取 hactool 源码编译、从 Python 包源装几个包：多半是网络问题，网络好时重新构建"
                            "（已完成的步骤会跳过）")
            else:
                self.ev.say("    合并出的 RomFS 和移植时记录的 1.03 不一致，或 hactool 校验没通过：卡带镜像或更新可能不完整或已损坏"
                            "（看日志 merge），重新导出后再构建；prod.keys 太旧、缺更新的票据（Missing common ticket）也会这样；"
                            "合并要在 prepared 所在的盘上有更新 NCA 加 18 GB 的空位")
            return False
        self._unstage(card)
        proc.run(["docker", "volume", "rm", "-f", MERGE_XCI], capture_output=True)   # merge_sw5.sh removed the copy itself
        return True

    # ---------- the code, the guest, the translator ----------
    def _rewrite(self) -> bool:
        """rewrite_sw5.py, never --record: the Darwin images must come out as recorded; step 7 (equiv.py) runs, so the
        image needs unicorn (_seed_tools adds it, with the seed's SPIR-V tools, to an image that lacks it)."""
        if not self._seed_tools():
            return False
        return self._docker("rewrite", D2R, [(self.root, "/repo", False)],
                            ["python3", "/repo/native-harmonyos/sw5/rewrite_sw5.py", "--exefs", "/repo/prepared/sw5/update/exefs",
                             "--out", "/repo/prepared/sw5/rewrite"])

    def _guest(self) -> bool:
        """prepare_guest.py sw5196608: one nativegames-tools:1 run (the export and the runtime tables), then
        gen_embed_ohos.py and game_data_ohos.py with the same Python; no shell on the PC."""
        if not self._d2r():
            return False
        env = dict(self._ksa_env(), TOTK_SHARED_FONTS=str(self.fonts))
        return self._run("guest", [config.python(), "-I", "native-harmonyos/prepare_guest.py", VER], env=env)[0] == 0

    def _xlate(self) -> bool:
        """This backend's own build_xlate.sh (with its xlate_edits.py: the two SW5 switches), as za_202.py builds Z-A's;
        neither Z-A's nor Kirby's translator, whose sources differ."""
        return za_202.Backend._xlate(self)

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
        snippet = ("set -e; SC=/repo/prepared/sw5/seed-build/spirv-cross; mkdir -p $SC/obj; rm -rf $SC.src; "
                   f"git clone -q https://github.com/KhronosGroup/SPIRV-Cross.git $SC.src; git -C $SC.src checkout -q {za_202.SPIRV_CROSS}; "
                   "for f in main spirv_cfg spirv_cpp spirv_cross spirv_cross_parsed_ir spirv_cross_util spirv_glsl spirv_hlsl "
                   "spirv_msl spirv_parser spirv_reflect; do echo $f; done | xargs -P $(nproc) -I{} g++ -O3 -DNDEBUG -std=c++11 "
                   "-Wno-deprecated-declarations -c $SC.src/{}.cpp -o $SC/obj/{}.o; g++ $SC/obj/*.o -o $SC/spirv-cross")
        return self._docker("spirv-cross", "python:3.14", [(self.root, "/repo", False)], ["sh", "-c", snippet])

    # ---------- the seed, the BC pack ----------
    def seed_command(self, py: str) -> list:
        return [py, "-B", "native-harmonyos/sw5/sw5_seed.py", "--all", "--clean", "--no-export"]

    def _seed(self) -> bool:
        """sw5_seed.py --all on a fresh copy of the tracked variants list. An earlier run's pack, variants.json, report and
        note go first: this run's decide. --all packs and exits 1 when a later stage failed: exit 0, the report's pack and
        variants.json are checked here, then the note is written."""
        nx = self._need_nxnative()
        py = self._py_with(LZ4, "着色器种子") if nx else ""
        if not py:
            return False
        if not (self._seed_tools() and self._ensure_base("python:3.14")):
            return False
        tracked = self._tracked()
        if not tracked.is_file():
            self.ev.red(f"缺 {tracked}：战国无双 5 后端不完整，请用完整的 NX2Harmony 软件包")
            return False
        self.seed_build.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(tracked, self.variants)   # this run's copy: --all rewrites it, never the tracked one
        for f in (self.notes / "seed.txt", self.seed_build / "variants.json", self.seed_build / "seed-report.json",
                  self.seed / "seed.vkpack"):
            f.unlink(missing_ok=True)
        if self._run("seed", self.seed_command(py), env=self._seed_env())[0]:
            # a stage failed: the plan's gates, the translation or the checks (no pack), or a later one (classify,
            # texbuf / attrint, variants, pairs: packed all the same); sw5_seed.py's own lines say which
            self.ev.red(f"着色器种子没有做成或有一步没通过（看日志 seed 末尾的 “steps that failed”，以及 {self.seed_build} 里的"
                        " classify.json、variants.json）：修好后重新构建（种子会整份重做）")
            return False
        ok, why = self._variants_ok(say=True)
        if not ok:
            self.ev.red(f"着色器种子的变体没有补齐（{why}）：看日志 seed 和 {self.seed_build / 'variants.json'}，"
                        "修好后重新构建（种子会整份重做）")
            return False
        try:
            rep = json.loads((self.seed_build / "seed-report.json").read_text(encoding="utf-8"))
        except (OSError, ValueError):
            rep = {}
        pack = self.seed / "seed.vkpack"
        if not pack.is_file() or (rep.get("seed") or {}).get("bytes") != pack.stat().st_size:
            self.ev.red("着色器种子的报告（seed-build/seed-report.json）和 seed.vkpack 对不上：看日志 seed，重新构建")
            return False
        self.ev.say(f"    种子 {pack.stat().st_size / 2 ** 20:.0f} MiB，{(rep.get('seed') or {}).get('entries', '?')} 项")
        return self._note("seed")

    def bcpack_command(self) -> list:
        """bcpack.py build (the standard library only; -B: no .pyc beside it; not -I, so the environment's UTF-8 output
        holds for the paths it prints), with the tested pack's sha256 when the RomFS is the recorded image."""
        cmd = [config.python(), "-B", "native-harmonyos/sw5/bcpack/bcpack.py", "build"]
        return cmd + (["--expect-sha256", BCPACK_SHA256] if self._romfs_expected() else [])

    def _bcpack_step(self) -> bool:
        """The offline BC texture pack (bcpack.py: sync check, census, libbcx, builder, sha256, self-checks; Docker
        nativegames-tools:1). Exit 0 ok; 1 a step or a check failed; 3 the converter is no longer the phone's code; 4 the
        pack is not the tested one."""
        if not self._d2r():
            return False
        env = dict(self._ksa_env(), SW5_ROMFS=str(self.romfs), SW5_BCPACK_OUT=str(self.bcpack))
        (self.notes / "bcpack-other.txt").unlink(missing_ok=True)
        code = self._run("bcpack", self.bcpack_command(), env=env)[0]
        if code == 4:
            sha, passed = self._bcpack_checks()
            if passed and sha:
                self._note("bcpack-other", f"{sha}\t{BCPACK_SHA256}")
                self.ev.say(f"    注意：BC 纹理包的自检全部通过，但和测试时的不是逐字节相同（sha256 {sha[:16]}…；多半是工具镜像"
                            " nativegames-tools:1 里的编译器版本不同，个别 ETC2 块的选择不同）：照常使用")
                return True
            self.ev.red("BC 纹理包和测试时的不同，自检也没有全部通过：看日志 bcpack 和 "
                        f"{self.bcpack / 'pack' / 'check.json'}，修好后重新构建")
        elif code == 3:
            self.ev.red("BC 纹理包的转换代码和运行时的对不上（bcpack.py 的同步检查）：后端不完整或被改过，请用完整的 NX2Harmony 软件包")
        elif code:
            self.ev.red(f"BC 纹理包没有做成（看日志 bcpack 和 {self.bcpack / 'logs'}）：修好后重新构建")
        return code == 0

    def libs(self) -> bool:
        if not self._embed_here("prepared/sw5"):
            return False
        return self._run("libs", [config.python(), "-I", "native-harmonyos/build_ohos.py", "--gpu", "vk", "--version", VER,
                                  "--guest", "prepared/sw5/embed"])[0] == 0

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

    # ---------- the phone ----------
    def phone_note(self, kb=-1) -> str:
        """'' for a phone with the memory of the tested one (the 20 GB SGU-AL10, DESIGN-SW5.md S1), else a note for the
        player: the game installs and runs, but was never tested with less memory and may close itself (闪退) when the
        system runs short. kb: its MemTotal when already read. No phone (--no-install) or no answer: ''."""
        kb = self.phone_mem_kb() if kb == -1 else kb
        if kb is None or kb >= TESTED_PHONE_KB:
            return ""
        return (f"注意：战国无双 5 只在 20 GB 内存的手机（SGU-AL10）上测试过；这台手机内存约 {kb / 1024 ** 2:.0f} GB，"
                "照常构建和安装，但运行中可能因内存不足闪退")

    def push_list(self) -> list:
        """As sw5/push_sw5.ps1 and sw5/bcpack_push.ps1 send them, in that order (game-sw5 first: install() waits for that
        folder; the runtime makes android/bcpack at the same start)."""
        g, r = self.game_data, self.romfs
        out = [(g / f, f"game-sw5/{f}") for f in ("runtime-tables.bin", "romfs-config.txt", "shared-fonts.txt")]
        out += [(f, f"game-sw5/fonts/{f.name}") for f in sorted(self.fonts.glob("*.bfttf"))]
        out += [(r / f, f"game-sw5/{f}") for f in ("runtime-index.bin", "romfs.bin")]
        out += [(self.seed / f, f"android/shaders/{VER}/{f}") for f in ("sb-align.txt", "seed.vkpack")]
        out.append((self.bcpack / "pack" / "sw5.bcpack", "android/bcpack/sw5.bcpack"))
        return out
