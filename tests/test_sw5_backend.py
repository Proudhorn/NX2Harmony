"""The Samurai Warriors 5 backend (nx2h/backends/sw5_v196608.py) against a backend folder made up in a temporary folder:
the steps in order with their done-checks, the card and update it picks (made-up card images and packages whose plain
partition tables name the expected NCAs), what it needs, what it pushes, the phone note and the commands its key steps
build. Nothing runs: no subprocess, no Docker, no phone; settings and logs go to the temporary folder. The last class
reads the backend's own adapted scripts (backends/SW5), never runs them."""
from __future__ import annotations

import ast
import hashlib
import importlib.util
import json
import os
import re
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

REPO = Path(__file__).resolve().parents[1]
if str(REPO) not in sys.path:
    sys.path.insert(0, str(REPO))

from nx2h import config, fonts, proc  # noqa: E402
from nx2h.backends import common, sw5_v196608, za_202  # noqa: E402
from nx2h.backends.sw5_v196608 import (BCPACK_SHA256, MERGE_VENV, MERGE_XCI, SEED_VOLUME, TESTED_PHONE_KB,  # noqa: E402
                                       UPDATE_TITLE, VER, Backend)
from nx2h.scan import Item  # noqa: E402

TITLE = "010089A0117D4000"
MODULES = ("main", "subsdk0", "subsdk1", "sdk")
BASE_NCA = "68b298826c6cb3cceb426d74c1fe2034.nca"
UPD_NCA = "7ddcd61bd19bd66fb90b9b1a5df5ab11.nca"
TRACKED = ["# variant\tstage\tanswers\t[sha1]", "a" * 64 + "-111111111111\tps\ttex:16=buffer",
           "b" * 64 + "-222222222222\tvs\tattr:2=uint", "c" * 64 + "-333333333333\tcs\ttex:0=buffer;tex:1=buffer\t" + "0" * 40]
VARIANTS = [l.split("\t", 1)[0] for l in TRACKED if not l.startswith("#")]


class Ev:
    """Events: what the backend says, kept."""
    json = False

    def __init__(self):
        self.said, self.reds, self.steps = [], [], []

    def say(self, t):
        self.said.append(t)

    def red(self, t):
        self.reds.append(t)

    def step(self, t):
        self.steps.append(t)

    def detail(self, t):
        pass

    def detail_end(self):
        pass

    def progress(self, *a, **k):
        pass


def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def write(p: Path, data=b"x") -> Path:
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_bytes(data if isinstance(data, bytes) else data.encode("utf-8"))
    return p


def hfs0(entries: list) -> bytes:
    """An HFS0 partition of (name, data) entries."""
    strings = b"".join(n.encode() + b"\0" for n, _ in entries)
    table, blobs, off, name_off = b"", b"", 0, 0
    for n, data in entries:
        table += struct.pack("<QQII", off, len(data), name_off, 0) + bytes(0x40 - 24)
        blobs += data
        off += len(data)
        name_off += len(n) + 1
    return b"HFS0" + struct.pack("<II", len(entries), len(strings)) + bytes(4) + table + strings + blobs


def card_bytes(secure: list, update: list = ()) -> bytes:
    """A card image's plain layout: "HEAD" at 0x100, the root partition's offset at 0x130, the root HFS0 holding the
    update, normal and secure partitions (each an HFS0 of the given names)."""
    root = hfs0([("update", hfs0([(n, b"U") for n in update])), ("normal", hfs0([])),
                 ("secure", hfs0([(n, b"S") for n in secure]))])
    head = bytearray(0x200)
    head[0x100:0x104] = b"HEAD"
    head[0x130:0x138] = struct.pack("<Q", 0x200)
    return bytes(head) + root


def pfs0_bytes(names: list) -> bytes:
    strings = b"".join(n.encode() + b"\0" for n in names)
    table, name_off = b"", 0
    for n in names:
        table += struct.pack("<QQII", 0, 1, name_off, 0)
        name_off += len(n) + 1
    return b"PFS0" + struct.pack("<II", len(names), len(strings)) + bytes(4) + table + strings


class Sw5Base(unittest.TestCase):
    """A made-up backend folder (expected file, variants list, patches) and the settings, logs and other backends'
    folders in a temporary folder; the backend built on it with no phone."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp = Path(tmp.name)
        self.root = self.tmp / "backends" / "SW5"
        self.others = {}   # backend name -> folder (another backend's artifacts)
        self.make_project()
        patches = [mock.patch.object(config, "backend_root",
                                     lambda name: self.root if name == "sw5_v196608" else self.others.get(name, self.tmp / "none" / name)),
                   mock.patch.object(config, "LOGS", self.tmp / "logs"),
                   mock.patch.object(config, "LOCAL", self.tmp / "nx2h.local.json"),
                   mock.patch.object(config, "WORK", self.tmp / "work"),
                   mock.patch.object(config, "python", lambda: str(self.tmp / "py" / "python.exe")),
                   mock.patch.object(common.bundles, "for_game", lambda t, s="": "nx2h.u000000.sw5"),
                   mock.patch.object(common.device, "find_deveco", lambda *a, **k: mock.Mock(use=None)),
                   mock.patch.object(common.device, "java_for_scripts", lambda path: None),
                   mock.patch.object(fonts, "ready", lambda: None),
                   # nothing runs: a test that expects a program names it with a patch of its own
                   mock.patch.object(proc, "run", side_effect=AssertionError("ran a program")),
                   mock.patch.object(proc, "popen", side_effect=AssertionError("ran a program")),
                   mock.patch.object(subprocess, "run", side_effect=AssertionError("ran a program")),
                   mock.patch.object(subprocess, "Popen", side_effect=AssertionError("ran a program"))]
        for p in patches:
            p.start()
            self.addCleanup(p.stop)
        self.ev = Ev()
        self.be = Backend(self.ev, None)
        self.s = self.root / "prepared" / "sw5"

    def make_project(self):
        """The files of the project the backend reads, with an expected file that matches make_*'s fake game files."""
        nh = self.root / "native-harmonyos"
        write(nh / "sw5" / "sw5196608-variants.tsv", "\n".join(TRACKED) + "\n")
        write(nh / "overlay/runtime/game_patches_sw5.c", "/* patches */\n")
        write(nh / "tools/export_text.c", "/* export */\n")
        self.exefs_files, self.base_files, bids = {}, {}, {}
        for i, name in enumerate(("main", "subsdk0", "subsdk1", "sdk", "rtld")):
            bid = bytes([i + 1]) * 16
            bids[name] = bid.hex()
            self.exefs_files[name] = b"NSO0" + bytes(0x3C) + bid + bytes([i]) * 64
            self.base_files[name] = b"NSO0" + bytes(0x3C) + bytes([i + 9]) * 16 + bytes([i]) * 64
        self.exefs_files["main.npdm"] = self.base_files["main.npdm"] = b"META" + bytes(60)
        self.romfs_bin = b"R" * 100
        self.expected = {
            "title": TITLE, "update_title": UPDATE_TITLE, "version": "v196608", "modules": list(MODULES),
            "program_nca": {"base": BASE_NCA, "update": UPD_NCA}, "build_id": {k: v for k, v in bids.items() if k != "rtld"},
            "exefs_sha256": {n: sha(d) for n, d in self.exefs_files.items()},
            "base_exefs_sha256": {n: sha(d) for n, d in self.base_files.items()},
            "romfs": {"romfs_size": len(self.romfs_bin), "romfs_sha256": sha(self.romfs_bin), "files": 3},
            "rewritten_sha256": {f"{m}.patched.bin": sha(m.encode()) for m in MODULES},
        }
        write(self.root / "assets" / "expected-sw5-v196608.json", json.dumps(self.expected))

    # ---------- the products of each step ----------
    def make_fonts(self):
        write(self.s / "shared-fonts" / "manifest.json", "{}")
        for i in range(6):
            write(self.s / "shared-fonts" / f"{i}-font.bfttf", b"F")

    def make_update(self, src=None):
        nsp = write(self.s / "containers" / "update.nsp", b"PFS0")
        mark = self.be._update_id(Path(src)) if src else "update.nsz 1 1"
        write(nsp.with_name("update.nsp.done"), mark + "\n")

    def make_inspect(self):
        for name, data in self.exefs_files.items():
            write(self.s / "update" / "exefs" / name, data)
        for name, data in self.base_files.items():
            write(self.s / "base" / "exefs" / name, data)
        write(self.s / "inventory.json", "[]")
        write(self.s / "control.json", "{}")

    def make_romfs(self, sha256=None):
        write(self.s / "romfs" / "romfs.bin", self.romfs_bin)
        write(self.s / "romfs" / "index.json", json.dumps({"romfs_size": len(self.romfs_bin), "files": [{}, {}, {}],
                                                           "romfs_sha256": sha256 or sha(self.romfs_bin)}))

    def make_rewrite(self, equiv_ok=True):
        report = {"status": "pass", "rom_version": "v196608",
                  "module_file_sha256": {f"exefs/{m}": sha(self.exefs_files[m]) for m in MODULES},
                  "darwin_image_sha256": {m: sha(m.encode()) for m in MODULES},
                  "equiv": {m: {"ok": equiv_ok, "divergent_sites": 0} for m in MODULES}}
        write(self.s / "rewrite" / "rewritten" / "phase12-validation.json", json.dumps(report))

    def make_guest(self):
        later = os.path.getmtime(self.s / "rewrite" / "rewritten" / "phase12-validation.json") + 10
        for p, t in ((write(self.s / "x0" / "main.x0.bin"), later), (write(self.s / "embed" / "guest_modules.c"), later + 1)):
            os.utime(p, (t, t))
        for f in ("runtime-tables.bin", "romfs-config.txt", "shared-fonts.txt"):
            write(self.s / "game-data" / f)
        write(self.s / "romfs" / "runtime-index.bin")

    def make_xlate(self):
        d = self.root / "artifacts" / "xlate-ohos"
        write(d / "totk_xlate", b"ELF")
        write(d / "totk_xlate.sha256", sha(b"ELF"))

    def variants_json(self, **lists):
        res = {k: [] for k in ("refused", "shadowed", "invalid", "missing", "unlisted", "not_chosen", "default_lost")}
        res.update(rows=len(VARIANTS), sha1={v: "0" * 40 for v in VARIANTS}, same=1, other=[])
        res.update(lists)
        return json.dumps(res)

    def make_seed(self, note=True, **lists):
        b = self.s / "seed-build"
        write(b / "spirv-cross" / "spirv-cross")
        pack = write(b / "shaders" / VER / "seed.vkpack", b"PACK" * 3)
        write(b / "shaders" / VER / "sb-align.txt", "256\n")
        write(b / "variants.json", self.variants_json(**lists))
        write(b / "seed-report.json", json.dumps({"seed": {"bytes": pack.stat().st_size, "entries": 3}}))
        if note:
            write(self.s / "nx2h-steps" / "seed.txt", "noted\n")

    def make_bcpack(self, sha256=BCPACK_SHA256, checks="passed", ok=True):
        p = self.s / "bcpack" / "pack"
        pack = write(p / "sw5.bcpack", b"SW5BCPK1" * 4)
        write(p / "build.json", json.dumps({"file_size": pack.stat().st_size, "sha256": sha256, "entries": 1,
                                            "driver": {"checks": checks}}))
        write(p / "check.json", json.dumps({"ok": ok}))

    def make_deps(self):
        for rel in ("native-opus/build-ohos/opus/libopus.a", "native-vpx/ohos/lib/libvpx.a", "native-dav1d/ohos/lib/libdav1d.a"):
            write(self.root / "artifacts" / rel)

    def make_all(self):
        self.make_fonts()
        self.make_update()
        self.make_inspect()
        self.make_romfs()
        self.make_rewrite()
        self.make_guest()
        self.make_xlate()
        self.make_seed()
        self.make_bcpack()
        self.make_deps()


class Identity(Sw5Base):
    def test_the_game(self):
        be = self.be
        self.assertEqual((be.key, be.title_id, be.name, be.version, be.update, be.slug, be.log_name),
                         ("sw5_v196608", TITLE, "战国无双 5", "1.03", "v196608", "sw5", "sw5"))
        self.assertEqual((VER, UPDATE_TITLE), ("sw5196608", "010089A0117D4800"))
        self.assertEqual(be.disk_gb, 45)
        self.assertEqual(be.tools_py, (("unicorn", "unicorn==2.1.4"),), "rewrite_sw5.py runs equiv.py")
        self.assertFalse(be.needs_zstd())
        self.assertTrue(SEED_VOLUME.startswith("sw5-seed-") and SEED_VOLUME != "sw5-seed-work")
        self.assertEqual((MERGE_VENV, MERGE_XCI), ("nx2h-sw5-venv", "nx2h-sw5-xci"))

    def test_its_places(self):
        be = self.be
        self.assertEqual(be.exefs, self.s / "update" / "exefs")
        self.assertEqual(be.seed, self.s / "seed-build" / "shaders" / VER)
        self.assertEqual(be.xlate, self.root / "artifacts" / "xlate-ohos" / "totk_xlate")
        self.assertEqual(be.ksa, self.s, "Kirby's inherited helpers never touch prepared/ksa")
        self.assertIsNone(be.part, "no NUP for this game")


class PickInputs(Sw5Base):
    def card(self, name, secure, update=(), titles=None):
        p = write(self.tmp / "games" / name, card_bytes(secure, update))
        return Item(p, "xci", list(titles or [(TITLE, "v0", "base")]))

    def package(self, name, names, version="v196608"):
        kind = name.rsplit(".", 1)[-1]
        p = write(self.tmp / "games" / name, pfs0_bytes(names))
        return Item(p, kind, [(UPDATE_TITLE, version, "update")])

    def test_a_card_cut_short_is_unreadable_not_modded(self):
        whole = card_bytes([BASE_NCA, "a.nca"], ["u.nca"])
        p = write(self.tmp / "games" / f"cut [{TITLE}].xci", whole[:len(whole) - 8])
        self.assertIsNone(sw5_v196608.card_contents(p))
        files, problems = self.be.pick_inputs([Item(p, "xci", [(TITLE, "v0", "base")])])
        self.assertIsNone(files["xci"])
        self.assertIn("读不了", problems[0])
        self.assertIn(p.name, problems[0])
        self.assertNotIn("MOD", problems[0])

    def test_a_damaged_root_offset_does_not_stop_the_library(self):
        head = bytearray(card_bytes([BASE_NCA]))
        head[0x130:0x138] = struct.pack("<Q", 0xFFFFFFFFFFFFFFFF)
        p = write(self.tmp / "games" / f"bad [{TITLE}].xci", bytes(head))
        self.assertIsNone(sw5_v196608.card_contents(p))
        files, problems = self.be.pick_inputs([Item(p, "xci", [(TITLE, "v0", "base")])])
        self.assertIsNone(files["xci"])
        self.assertIn("读不了", problems[0])

    def test_unreadable_and_modded_cards_are_both_counted(self):
        cut = write(self.tmp / "games" / f"cut [{TITLE}].xci", card_bytes([BASE_NCA])[:0x180])
        other = self.card(f"other [{TITLE}].xci", ["x.nca"])
        files, problems = self.be.pick_inputs([Item(cut, "xci", [(TITLE, "v0", "base")]), other])
        self.assertIsNone(files["xci"])
        self.assertIn("1 张", problems[0])
        self.assertIn("另有 1 张读不了", problems[0])
        self.assertIn(cut.name, problems[0])

    def library(self):
        """The player's folder: three modded cards that sort first by name (the base NCA among dozens, no update
        partition), the clean card (5 entries, the system update in its update partition) and the update NSZ."""
        modded = [self.card(f"(1G+1U+19D) (MOD9.2.0) {i} [{TITLE}].xci", [BASE_NCA] + [f"{i}{j:031x}.nca" for j in range(n)])
                  for i, n in ((1, 47), (2, 65), (3, 47))]
        clean = self.card(f"戦国無双５[{TITLE}].xci", [BASE_NCA, "a.nca", "b.nca", "c.cnmt.nca", "d.tik"],
                          update=["font0.nca", "sys.cnmt.nca"])
        nsz = self.package(f"戦国無双５[{UPDATE_TITLE}][JP][v196608].nsz", [UPD_NCA[:-4] + ".ncz", "x.tik"])
        return modded, clean, nsz

    def test_the_clean_card_and_the_update(self):
        modded, clean, nsz = self.library()
        inputs, problems = self.be.pick_inputs(modded + [clean, nsz])
        self.assertEqual((inputs, problems), ({"xci": clean.path, "update": nsz.path}, []))

    def test_a_card_must_hold_the_base_program(self):
        other = self.card(f"Other [{TITLE}].xci", ["x.nca", "y.nca"], update=["f.nca"])
        _, clean, nsz = self.library()
        self.assertEqual(self.be.pick_inputs([other, clean, nsz])[0]["xci"], clean.path)
        inputs, problems = self.be.pick_inputs([other, nsz])
        self.assertIsNone(inputs["xci"])
        self.assertIn(BASE_NCA, problems[0])

    def test_the_update_holding_the_program_and_an_nsp_first(self):
        _, clean, nsz = self.library()
        nsp = self.package(f"SW5 [{UPDATE_TITLE}][v196608].nsp", [UPD_NCA, "x.tik"])
        empty = self.package(f"A SW5 [{UPDATE_TITLE}].nsp", ["other.nca"], version=None)
        self.assertEqual(self.be.pick_inputs([clean, empty, nsz, nsp])[0]["update"], nsp.path)
        self.assertEqual(self.be.pick_inputs([clean, empty, nsz])[0]["update"], nsz.path)
        self.assertEqual(self.be.pick_inputs([clean, empty])[0]["update"], empty.path, "no version tag: the hashes decide")

    def test_another_update_version_is_named(self):
        _, clean, _ = self.library()
        old = self.package(f"SW5 [{UPDATE_TITLE}][v131072].nsz", [UPD_NCA[:-4] + ".ncz"], version="v131072")
        inputs, problems = self.be.pick_inputs([clean, old])
        self.assertIsNone(inputs["update"])
        self.assertEqual(len(problems), 1)
        self.assertIn("v131072", problems[0])
        self.assertIn("1.03", problems[0])

    def test_dlc_and_other_kinds_are_not_inputs(self):
        dlc = Item(write(self.tmp / "games" / "dlc.nsp", pfs0_bytes(["d.nca"])), "nsp", [("010089A0117D5001", None, "dlc")])
        xcz = Item(write(self.tmp / "games" / f"SW5 [{TITLE}].xcz", card_bytes([BASE_NCA])), "xcz", [(TITLE, "v0", "base")])
        inputs, problems = self.be.pick_inputs([dlc, xcz])
        self.assertEqual(inputs, {"xci": None, "update": None})
        self.assertEqual(len(problems), 2)
        self.assertIn(".xcz", problems[0])
        self.assertIn(UPDATE_TITLE, problems[1])

    def test_nothing(self):
        inputs, problems = self.be.pick_inputs([])
        self.assertEqual(inputs, {"xci": None, "update": None})
        self.assertEqual(len(problems), 2)


class Needs(Sw5Base):
    def test_inputs_until_the_card_is_read_and_merged(self):
        self.assertTrue(self.be.needs_inputs())
        self.make_inspect()
        self.assertTrue(self.be.needs_inputs())
        self.make_romfs()
        self.assertFalse(self.be.needs_inputs())

    def test_a_romfs_of_another_image_counts_for_nothing(self):
        self.make_inspect()
        self.make_romfs(sha256="0" * 64)
        self.assertTrue(self.be.needs_inputs())

    def test_keys_while_the_inputs_or_the_fonts_are_needed(self):
        self.assertTrue(self.be.needs_keys())
        self.make_inspect()
        self.make_romfs()
        self.assertTrue(self.be.needs_keys(), "the fonts are still to be read")
        with mock.patch.object(fonts, "ready", lambda: self.tmp / "work" / "shared-fonts"):
            self.assertFalse(self.be.needs_keys(), "the shared fonts another game made")
        self.make_fonts()
        self.assertFalse(self.be.needs_keys())

    def test_nxnative_until_the_seed_is_made(self):
        self.assertTrue(self.be.needs_nxnative())
        self.make_seed()
        self.assertFalse(self.be.needs_nxnative())

    def test_nxnative_with_the_age_of_calamity_map(self):
        without = self.tmp / "nx-old"
        for f in ("dm/gfx/tools/shader_split.py", "dm/games/game.py"):
            write(without / f)
        good = self.tmp / "nx-new"
        for f in sw5_v196608.NXNATIVE_FILES:
            write(good / f)
        with mock.patch.dict(os.environ, {"NXNATIVE": str(without)}), \
                mock.patch.object(config, "local", lambda: {"nxnative": str(good)}):
            self.assertEqual(self.be.nxnative(), good)


class Steps(Sw5Base):
    LABELS = ["系统字体", "1.03 更新：NSZ 解压成 NSP", "读卡带镜像和 1.03 更新", "核对游戏模块", "合并本体和 1.03 更新的 RomFS",
              "改写游戏代码（main / subsdk0 / subsdk1 / sdk", "客体库、运行时表和游戏数据", "着色器翻译器",
              "着色器 1/2：SPIRV-Cross", "着色器 2/2", "BC 纹理包", "第三方静态库 libopus / libvpx", "第三方静态库 dav1d"]

    def test_order(self):
        steps = self.be.steps({"xci": None, "update": None}, None, [])
        self.assertEqual(len(steps), len(self.LABELS))
        for (label, done, run), want in zip(steps, self.LABELS):
            with self.subTest(want):
                self.assertTrue(label.startswith(want), label)
                self.assertTrue(callable(done) and callable(run))

    def test_done_checks_follow_the_products(self):
        d = self.be._done
        self.assertFalse(any(d().values()))
        for make, key in ((self.make_fonts, "fonts"), (self.make_update, "update"), (self.make_inspect, "inspect"),
                          (self.make_romfs, "merge"), (self.make_rewrite, "rewrite"), (self.make_guest, "guest"),
                          (self.make_xlate, "xlate"), (self.make_seed, "seed"), (self.make_bcpack, "bcpack"),
                          (self.make_deps, "deps")):
            with self.subTest(key):
                self.assertFalse(d()[key])
                make()
                self.assertTrue(d()[key])
        self.assertTrue(all(d().values()), d())
        self.assertTrue(self.be._modules_ok())

    def test_everything_there_runs_nothing(self):
        self.make_all()
        be = self.be
        names = ("_fonts_step", "_decompress", "_inspect", "_check_modules", "_merge", "_rewrite", "_guest", "_xlate",
                 "_spirv_cross_bin", "_seed", "_bcpack_step", "_deps", "_dav1d")
        for n in names:
            p = mock.patch.object(be, n, side_effect=AssertionError(n))
            p.start()
            self.addCleanup(p.stop)
        self.assertTrue(be._steps(be.steps({"xci": None, "update": None}, None, [])))
        self.assertEqual(self.ev.said, ["    已有，跳过"] * len(Steps.LABELS))

    def test_the_update_step_follows_the_input(self):
        upd = write(self.tmp / "games" / "u.nsz", b"NSZ")
        self.make_update(upd)
        self.assertTrue(self.be._update_ready(upd))
        write(upd, b"another NSZ, longer")
        self.assertFalse(self.be._update_ready(upd), "another file under the same name is made again")
        self.assertTrue(self.be._update_ready(None))

    def test_a_missing_product_runs_its_step_and_stops_there(self):
        self.make_all()
        (self.s / "rewrite/rewritten/phase12-validation.json").unlink()
        be = self.be
        ran = []
        with mock.patch.object(be, "_rewrite", side_effect=lambda: ran.append("rewrite") or True), \
                mock.patch.object(be, "_guest", side_effect=AssertionError("after the failed step")):
            self.assertFalse(be._steps(be.steps({"xci": None, "update": None}, None, [])))
        self.assertEqual(ran, ["rewrite"])
        self.assertIn("运行结束但没有产出预期的文件", self.ev.reds[-1])

    def test_the_base_card_is_checked_too(self):
        self.make_inspect()
        self.assertTrue(self.be._modules_ok())
        write(self.s / "base" / "exefs" / "main", b"NSO0 of a modded card")
        self.assertFalse(self.be._modules_ok())

    def test_a_rewrite_without_a_passing_equiv_is_not_done(self):
        self.make_rewrite(equiv_ok=False)
        self.assertFalse(self.be._done()["rewrite"])
        self.make_rewrite()
        r = json.loads((self.s / "rewrite/rewritten/phase12-validation.json").read_text())
        r["darwin_image_sha256"]["subsdk1"] = "0" * 64
        write(self.s / "rewrite/rewritten/phase12-validation.json", json.dumps(r))
        self.assertFalse(self.be._done()["rewrite"])

    def test_the_seed_needs_its_note_its_report_and_the_tracked_variants(self):
        self.make_seed(note=False)
        self.assertFalse(self.be._done()["seed"], "a pack --all left after a failed stage")
        self.assertTrue(self.be._done()["seed_spirvcross"])
        self.make_seed()
        self.assertTrue(self.be._done()["seed"])
        for lists in ({"missing": ["x"]}, {"unlisted": ["x"]}, {"not_chosen": ["x"]}, {"default_lost": ["x"]},
                      {"sha1": {v: "0" * 40 for v in VARIANTS[1:]}}):
            with self.subTest(lists):
                write(self.s / "seed-build" / "variants.json", self.variants_json(**lists))
                self.assertFalse(self.be._done()["seed"])
        write(self.s / "seed-build" / "variants.json", self.variants_json(shadowed=["y"], other=[VARIANTS[2]]))
        self.assertTrue(self.be._done()["seed"], "rows outside the tracked list may be shadowed; a sha1 may differ")
        write(self.s / "seed-build" / "seed-report.json", json.dumps({"seed": {"bytes": 1}}))
        self.assertFalse(self.be._done()["seed"], "the report describes another pack")

    def test_the_bc_pack_must_be_the_tested_one_for_the_recorded_romfs(self):
        self.make_romfs()
        self.make_bcpack(sha256="1" * 64)
        self.assertFalse(self.be._done()["bcpack"])
        write(self.s / "nx2h-steps" / "bcpack-other.txt", "2026-12-06 12:00:00\t" + "2" * 64 + "\t" + BCPACK_SHA256 + "\n")
        self.assertFalse(self.be._done()["bcpack"], "a note taking another pack")
        write(self.s / "nx2h-steps" / "bcpack-other.txt", "2026-12-06 12:00:00\t" + "1" * 64 + "\n")
        self.assertFalse(self.be._done()["bcpack"], "a note that does not name the tested pack it stood in for")
        write(self.s / "nx2h-steps" / "bcpack-other.txt", "2026-12-06 12:00:00\t" + "1" * 64 + "\t" + "3" * 64 + "\n")
        self.assertFalse(self.be._done()["bcpack"], "a note made under another tested pack")
        write(self.s / "nx2h-steps" / "bcpack-other.txt", "2026-12-06 12:00:00\t" + "1" * 64 + "\t" + BCPACK_SHA256 + "\n")
        self.assertTrue(self.be._done()["bcpack"], "the pack a run took with a note")
        (self.s / "nx2h-steps" / "bcpack-other.txt").unlink()
        self.make_romfs(sha256="0" * 64)
        self.assertTrue(self.be._done()["bcpack"], "another RomFS has no recorded pack")
        self.make_romfs()
        for kw in ({"checks": "FAILED"}, {"checks": "skipped"}, {"ok": False}):
            with self.subTest(kw):
                self.make_bcpack(**kw)
                self.assertFalse(self.be._done()["bcpack"])
        self.make_bcpack()
        self.assertTrue(self.be._done()["bcpack"])
        write(self.s / "bcpack" / "pack" / "sw5.bcpack", b"cut")
        self.assertFalse(self.be._done()["bcpack"], "the size build.json records")


class Push(Sw5Base):
    def test_push_list(self):
        self.make_fonts()
        rels = [rel for _, rel in self.be.push_list()]
        self.assertEqual(rels, ["game-sw5/runtime-tables.bin", "game-sw5/romfs-config.txt", "game-sw5/shared-fonts.txt"]
                         + [f"game-sw5/fonts/{i}-font.bfttf" for i in range(6)]
                         + ["game-sw5/runtime-index.bin", "game-sw5/romfs.bin",
                            "android/shaders/sw5196608/sb-align.txt", "android/shaders/sw5196608/seed.vkpack",
                            "android/bcpack/sw5.bcpack"])
        local = dict((rel, p) for p, rel in self.be.push_list())
        self.assertEqual(local["game-sw5/romfs.bin"], self.s / "romfs" / "romfs.bin")
        self.assertEqual(local["android/shaders/sw5196608/seed.vkpack"], self.s / "seed-build" / "shaders" / VER / "seed.vkpack")
        self.assertEqual(local["android/bcpack/sw5.bcpack"], self.s / "bcpack" / "pack" / "sw5.bcpack")

    def test_six_fonts_or_no_push(self):
        self.make_fonts()
        (self.s / "shared-fonts" / "5-font.bfttf").unlink()
        with mock.patch.object(common.BaseBackend, "push", side_effect=AssertionError("pushed")):
            self.assertFalse(self.be.push())
        self.assertIn("6 个", self.ev.reds[-1])

    def test_the_app_is_stopped_before_the_push(self):
        self.make_fonts()
        hdc = mock.Mock()
        self.be.hdc = hdc
        with mock.patch.object(common.BaseBackend, "push", return_value=True):
            self.assertTrue(self.be.push())
        hdc.shell.assert_called_once_with("aa force-stop nx2h.u000000.sw5")

    def test_phone_note(self):
        self.assertEqual(self.be.phone_note(None), "", "no phone, no note")
        self.assertEqual(self.be.phone_note(20_129_076), "", "the tested 20 GB phone")
        note = self.be.phone_note(15_500_000)
        self.assertIn("战国无双 5", note)
        self.assertIn("20 GB", note)
        self.assertIn("闪退", note)
        self.assertEqual(TESTED_PHONE_KB, 18_000_000)
        hdc = mock.Mock(target="phone")
        hdc.shell.return_value = "MemTotal:       11800000 kB\n"
        self.be.hdc = hdc
        self.assertIn("约 11 GB", self.be.phone_note())


class Commands(Sw5Base):
    """The commands the key steps build, caught at _run (nothing runs)."""

    def setUp(self):
        super().setUp()
        self.runs = []
        self.effects = {}   # run name -> what the made-up run does: its exit code, or (exit code, output lines)
        self.upstream = self.tmp / "totk-android"
        self.upstream.mkdir()
        self.keys = self.tmp / "keys"
        write(self.keys / "prod.keys", "")
        self.tools = []
        be = self.be
        for name, value in (("_run", self.fake_run), ("upstream", lambda: self.upstream), ("_d2r", lambda: True),
                            ("_ensure_base", lambda image: True), ("_seed_tools", lambda: self.tools.append(1) or True),
                            ("_py_with", lambda need, why: "PYX")):
            p = mock.patch.object(be, name, side_effect=value)
            p.start()
            self.addCleanup(p.stop)

    def fake_run(self, name, cmd, cwd=None, env=None):
        self.runs.append((name, [str(c) for c in cmd], env))
        effect = self.effects.get(name)
        out = effect(cmd, env) if effect else 0
        return out if isinstance(out, tuple) else (out, [])

    def nsz(self):
        return write(self.tmp / "games" / f"戦国無双５[{UPDATE_TITLE}][JP][v196608].nsz", b"NSZ")

    def test_decompress(self):
        upd = self.nsz()
        self.effects["decompress"] = lambda cmd, env: (self.make_update(upd), (0, ["nsz ready", "decompressing x"]))[1]
        with mock.patch.object(sw5_v196608.mirrors, "pip_env", lambda say=None: {"PIP_INDEX_URL": "https://m/simple"}):
            self.assertTrue(self.be._decompress(upd, self.keys))
        name, cmd, _ = self.runs[0]
        self.assertEqual(cmd[:3], ["docker", "run", "--rm"])
        dp = common.docker_path
        vols = [cmd[i + 1] for i, c in enumerate(cmd) if c == "-v"]
        self.assertEqual(vols, [f"{dp(self.keys)}:/keys:ro", f"{dp(upd.parent)}:/in:ro", f"{dp(self.s)}:/work",
                                f"{MERGE_VENV}:/venv", f"{dp(self.root)}:/repo:ro"])
        self.assertIn("PIP_INDEX_URL=https://m/simple", cmd)
        self.assertIn(f"SW5_UPDATE_ID={self.be._update_id(upd)}", cmd)
        i = cmd.index("python:3.14")
        self.assertEqual(cmd[i + 1:i + 3], ["sh", "-c"])
        self.assertIn("/repo/native-harmonyos/sw5/decompress_sw5.sh", cmd[i + 3])
        self.assertIn("tr -d '\\r'", cmd[i + 3], "an LF copy")
        self.assertIn("'" + upd.name + "'", cmd[i + 3], "the file's name quoted")

    def test_decompress_tries_pypi_when_pip_failed(self):
        upd = self.nsz()
        self.effects["decompress"] = lambda cmd, env: 1
        self.effects["decompress-2"] = lambda cmd, env: (self.make_update(upd), (0, ["nsz ready", "decompressing x"]))[1]
        with mock.patch.object(sw5_v196608.mirrors, "pip_env", lambda say=None: {"PIP_INDEX_URL": "https://m/simple"}), \
                mock.patch.object(sw5_v196608.proc, "run") as run:
            self.assertTrue(self.be._decompress(upd, self.keys))
        self.assertEqual([n for n, _, _ in self.runs], ["decompress", "decompress-2"])
        self.assertEqual(run.call_args[0][0], ["docker", "volume", "rm", "-f", MERGE_VENV])
        self.assertFalse(any(c.startswith("PIP_INDEX_URL") for c in self.runs[1][1]))

    def test_a_corrupted_update_is_not_tried_again(self):
        upd = self.nsz()
        self.effects["decompress"] = lambda cmd, env: (1, ["nsz ready", "decompressing x", "[CORRUPTED] 7ddcd61b.ncz",
                                                           "x failed NSZ's NCA hash check: a damaged download or dump"])
        with mock.patch.object(sw5_v196608.mirrors, "pip_env", lambda say=None: {"PIP_INDEX_URL": "https://m/simple"}), \
                mock.patch.object(sw5_v196608.proc, "run"):
            self.assertFalse(self.be._decompress(upd, self.keys))
        self.assertEqual(len(self.runs), 1)
        self.assertIn("哈希校验", self.ev.said[-1])

    def test_a_file_docker_cannot_read_is_not_a_network_problem(self):
        upd = self.nsz()
        self.effects["decompress"] = lambda cmd, env: (1, [f"no {upd.name} in /in"])
        with mock.patch.object(sw5_v196608.mirrors, "pip_env", lambda say=None: {"PIP_INDEX_URL": "https://m/simple"}), \
                mock.patch.object(sw5_v196608.proc, "run"):
            self.assertFalse(self.be._decompress(upd, self.keys))
        self.assertEqual(len(self.runs), 1, "PyPI would not help")
        self.assertIn("Docker 里读不到", self.ev.said[-1])

    def test_dockers_own_refusal_is_not_a_network_problem(self):
        upd = self.nsz()
        self.effects["decompress"] = lambda cmd, env: (125, ["docker: Error response from daemon: invalid mount config"])
        with mock.patch.object(sw5_v196608.mirrors, "pip_env", lambda say=None: {"PIP_INDEX_URL": "https://m/simple"}), \
                mock.patch.object(sw5_v196608.proc, "run") as run:
            self.assertFalse(self.be._decompress(upd, self.keys))
        self.assertEqual(len(self.runs), 1, "PyPI would not help")
        run.assert_not_called()   # the container never ran: its Python environment is as it was
        self.assertIn("Docker 没能启动", self.ev.said[-1])
        self.assertNotIn("网络问题", self.ev.said[-1])

    def test_a_failure_after_pip_is_not_a_network_problem(self):
        upd = self.nsz()
        self.effects["decompress"] = lambda cmd, env: (1, ["nsz ready", "nsz wrote no x.nsp"])
        with mock.patch.object(sw5_v196608.mirrors, "pip_env", lambda say=None: {"PIP_INDEX_URL": "https://m/simple"}), \
                mock.patch.object(sw5_v196608.proc, "run"):
            self.assertFalse(self.be._decompress(upd, self.keys))
        self.assertEqual(len(self.runs), 1)
        self.assertNotIn("网络", self.ev.said[-1])

    def test_an_nsp_is_staged_alone(self):
        upd = write(self.tmp / "games" / f"SW5 [{UPDATE_TITLE}][v196608].NSP", b"PFS0 update")
        write(self.s / "containers" / "old.nsp", b"an earlier update")
        self.assertTrue(self.be._decompress(upd, None))
        self.assertEqual(self.runs, [], "no container for an .nsp")
        nsps = sorted(p.name for p in (self.s / "containers").glob("*.nsp"))
        self.assertEqual(nsps, [f"SW5 [{UPDATE_TITLE}][v196608].nsp"], "the only .nsp, under a lower-case suffix")
        self.assertTrue(self.be._update_ready(upd))
        self.assertTrue(upd.is_file())

    def test_inspect(self):
        card = write(self.tmp / "games" / f"SW5 [{TITLE}].xci", b"HEAD")
        self.make_update()
        self.effects["inspect"] = lambda cmd, env: (self.make_inspect(), 0)[1]
        write(self.s / "update" / "exefs" / "stale", b"from a stopped run")
        with mock.patch.dict(os.environ, {"SW5_XLATE": "elsewhere", "KSA_YIELD_FILE": "flag"}):
            self.assertTrue(self.be._inspect(card, self.keys))
        name, cmd, env = self.runs[0]
        self.assertEqual(cmd, ["PYX", "-B", "native-harmonyos/sw5/inspect_sw5.py", "--base", str(card), "--update",
                               str(self.s / "containers" / "update.nsp"), "--keys", str(self.keys / "prod.keys"),
                               "--out", "prepared/sw5", "--reference", str(self.upstream)])
        self.assertFalse((self.s / "update" / "exefs" / "stale").exists(), "an earlier run's ExeFS goes first")
        self.assertNotIn("SW5_XLATE", env)
        self.assertNotIn("KSA_YIELD_FILE", env)
        self.assertEqual(env["SW5_PREP"], str(self.s))

    def test_inspect_needs_the_staged_update(self):
        card = write(self.tmp / "games" / "SW5.xci", b"HEAD")
        self.assertFalse(self.be._inspect(card, self.keys))
        self.assertEqual(self.runs, [])

    def test_check_modules_drops_the_files_of_a_modded_card(self):
        self.make_inspect()
        write(self.s / "base" / "exefs" / "main", b"NSO0" + bytes(100))
        self.assertFalse(self.be._check_modules(self.tmp / "MOD.xci"))
        self.assertIn("MOD.xci", self.ev.reds[-1])
        self.assertFalse((self.s / "base").exists())
        self.assertFalse((self.s / "control.json").exists())
        self.make_inspect()
        write(self.s / "update" / "exefs" / "sdk", b"NSO0" + bytes(100))
        self.assertFalse(self.be._check_modules())
        self.assertIn("1.03", self.ev.reds[-1])

    def test_merge_command(self):
        cmd = self.be.merge_command(self.tmp / "stage", self.keys, {"PIP_INDEX_URL": "https://mirror/simple"})
        self.assertEqual(cmd[:3], ["docker", "run", "--rm"])
        vols = [cmd[i + 1] for i, c in enumerate(cmd) if c == "-v"]
        dp = common.docker_path
        self.assertEqual(vols, [f"{dp(self.upstream)}:/android:ro", f"{dp(self.keys)}:/keys:ro", f"{dp(self.tmp / 'stage')}:/base:ro",
                                f"{dp(self.s / 'containers')}:/update:ro", f"{dp(self.s)}:/work", f"{MERGE_VENV}:/venv",
                                f"{MERGE_XCI}:/xci", f"{dp(self.root)}:/repo:ro"])
        self.assertIn("PIP_INDEX_URL=https://mirror/simple", cmd)
        i = cmd.index("python:3.14")
        self.assertIn("/repo/native-harmonyos/sw5/merge_sw5.sh", cmd[i + 3])
        self.assertIn("tr -d '\\r'", cmd[i + 3], "an LF copy")

    def card_alone(self):
        return write(self.tmp / "games" / "alone" / f"SW5 [{TITLE}].xci", b"HEAD")

    def test_merge_runs_once_and_tidies_up(self):
        card = self.card_alone()
        self.make_update()
        self.effects["merge"] = lambda cmd, env: (self.make_romfs(), 0)[1]
        with mock.patch.object(sw5_v196608.mirrors, "pip_env", lambda say=None: {}), \
                mock.patch.object(sw5_v196608.proc, "run") as run:
            self.assertTrue(self.be._merge(card, self.keys))
        self.assertEqual([n for n, _, _ in self.runs], ["merge"])
        self.assertIn(f"{common.docker_path(card.parent)}:/base:ro", self.runs[0][1])
        run.assert_called_once()
        self.assertEqual(run.call_args[0][0], ["docker", "volume", "rm", "-f", MERGE_XCI])

    def test_a_failed_merge_removes_both_volumes(self):
        card = self.card_alone()
        self.make_update()
        write(self.s / "src" / "hactool" / "hactool")
        self.effects["merge"] = lambda cmd, env: 1
        with mock.patch.object(sw5_v196608.mirrors, "pip_env", lambda say=None: {"PIP_INDEX_URL": "https://m/simple"}), \
                mock.patch.object(sw5_v196608.proc, "run") as run:
            self.assertFalse(self.be._merge(card, self.keys))
        self.assertEqual([n for n, _, _ in self.runs], ["merge"], "the downloads were done: no second try")
        self.assertEqual([c[0][0] for c in run.call_args_list], [["docker", "volume", "rm", "-f", MERGE_VENV],
                                                                 ["docker", "volume", "rm", "-f", MERGE_XCI]])

    def test_merge_needs_the_staged_update(self):
        self.assertFalse(self.be._merge(self.card_alone(), self.keys))
        self.assertEqual(self.runs, [])

    def test_rewrite_keeps_equiv_and_never_records(self):
        self.assertTrue(self.be._rewrite())
        self.assertEqual(self.tools, [1], "unicorn and the SPIR-V tools in the image first")
        name, cmd, _ = self.runs[0]
        self.assertEqual(name, "rewrite")
        i = cmd.index(za_202.D2R)
        self.assertEqual(cmd[i + 1:], ["python3", "/repo/native-harmonyos/sw5/rewrite_sw5.py", "--exefs",
                                       "/repo/prepared/sw5/update/exefs", "--out", "/repo/prepared/sw5/rewrite"])

    def test_guest(self):
        with mock.patch.dict(os.environ, {"TOTK_SHARED_FONTS": "elsewhere", "SW5_SEED_BUILD": "elsewhere", "SW5_PREP": "x"}):
            self.assertTrue(self.be._guest())
        name, cmd, env = self.runs[0]
        self.assertEqual(cmd, [config.python(), "-I", "native-harmonyos/prepare_guest.py", "sw5196608"])
        self.assertEqual(env["TOTK_SHARED_FONTS"], str(self.s / "shared-fonts"))
        self.assertEqual(env["TOTK_D2R_IMAGE"], za_202.D2R)
        self.assertEqual(env["SW5_PREP"], str(self.s))
        self.assertNotIn("SW5_SEED_BUILD", env)
        self.assertTrue(env["PATH"].startswith(str(Path(config.python()).parent)), "this build's Python first")

    def nxnative(self):
        nx = self.tmp / "nxnative"
        for f in sw5_v196608.NXNATIVE_FILES:
            write(nx / f)
        return nx

    def test_seed(self):
        nx = self.nxnative()
        tracked = self.root / "native-harmonyos/sw5/sw5196608-variants.tsv"
        before = tracked.read_bytes()
        self.make_seed()   # an earlier run's: removed first

        def seed(cmd, env):
            b = self.s / "seed-build"
            for f in (b / "variants.json", b / "seed-report.json", b / "shaders" / VER / "seed.vkpack",
                      self.s / "nx2h-steps" / "seed.txt"):
                self.assertFalse(f.exists(), f)
            self.assertEqual(Path(env["SW5_VARIANTS"]).read_bytes(), before, "a fresh copy of the tracked list")
            write(Path(env["SW5_VARIANTS"]), before + b"d" * 64 + b"-444444444444\tvs\tattr:3=uint\n")   # S6b adds a row
            self.make_seed(note=False)
            return 0
        self.effects["seed"] = seed
        with mock.patch.dict(os.environ, {"NXNATIVE": str(nx), "KSA_YIELD_FILE": "flag", "SW5_SEED_SHARE": "1",
                                          "SW5_VK_PROFILE": "elsewhere"}):
            self.assertTrue(self.be._seed())
        name, cmd, env = self.runs[0]
        self.assertEqual(cmd, ["PYX", "-B", "native-harmonyos/sw5/sw5_seed.py", "--all", "--clean", "--no-export"])
        b = self.s / "seed-build"
        self.assertEqual({k: v for k, v in env.items() if k.startswith("SW5_")},
                         {"SW5_PREP": str(self.s), "SW5_SEED_BUILD": str(b), "SW5_ROMFS": str(self.s / "romfs"),
                          "SW5_MAIN": str(self.s / "update/exefs/main"), "SW5_XLATE": str(self.root / "artifacts/xlate-ohos/totk_xlate"),
                          "SW5_SPIRV_CROSS": str(b / "spirv-cross/spirv-cross"), "SW5_SEED_VOLUME": SEED_VOLUME,
                          "SW5_VARIANTS": str(b / "sw5196608-variants.tsv"), "SW5_FAILURES_TSV": str(b / "sw5196608-xlate-failures.tsv"),
                          "SW5_IMG_HANDLE_TSV": str(b / "sw5196608-img-handle-cs.tsv")})
        self.assertNotIn("KSA_YIELD_FILE", env)
        self.assertEqual(env["NXNATIVE"], str(nx))
        self.assertEqual(tracked.read_bytes(), before, "the tracked variants list stays as it is")
        self.assertTrue((self.s / "nx2h-steps" / "seed.txt").is_file())
        self.assertTrue(self.be._done()["seed"])
        self.assertTrue(any("和测试版的模块不同" in s for s in self.ev.said), "how many differ from the tested sha1s")

    def test_seed_fails_when_a_stage_failed(self):
        self.nxnative()
        nx = self.tmp / "nxnative"
        self.effects["seed"] = lambda cmd, env: (self.make_seed(note=False), 1)[1]   # --all packs, then exits 1
        with mock.patch.dict(os.environ, {"NXNATIVE": str(nx)}):
            self.assertFalse(self.be._seed())
        self.assertFalse((self.s / "nx2h-steps" / "seed.txt").exists())
        self.assertIn("steps that failed", self.ev.reds[-1])

    def test_seed_fails_on_a_lost_tracked_variant(self):
        nx = self.nxnative()
        self.effects["seed"] = lambda cmd, env: (self.make_seed(note=False, sha1={v: "0" * 40 for v in VARIANTS[:2]}), 0)[1]
        with mock.patch.dict(os.environ, {"NXNATIVE": str(nx)}):
            self.assertFalse(self.be._seed())
        self.assertIn("变体没有补齐", self.ev.reds[-1])

    def test_seed_needs_nxnative(self):
        with mock.patch.dict(os.environ, {"NXNATIVE": ""}), mock.patch.object(config, "REPO", self.tmp / "repo"):
            self.assertFalse(self.be._seed())
        self.assertEqual(self.runs, [])
        self.assertIn("01002B00111A2000", self.ev.reds[-1])

    def test_bcpack_for_the_recorded_romfs(self):
        self.make_romfs()
        self.effects["bcpack"] = lambda cmd, env: (self.make_bcpack(), 0)[1]
        with mock.patch.dict(os.environ, {"SW5_BCPACK_GATE": "flag", "SW5_BCPACK_IMAGE": "other:1"}):
            self.assertTrue(self.be._bcpack_step())
        name, cmd, env = self.runs[0]
        self.assertEqual(cmd, [config.python(), "-B", "native-harmonyos/sw5/bcpack/bcpack.py", "build",
                               "--expect-sha256", BCPACK_SHA256])
        self.assertEqual((env["SW5_PREP"], env["SW5_ROMFS"], env["SW5_BCPACK_OUT"]),
                         (str(self.s), str(self.s / "romfs"), str(self.s / "bcpack")))
        self.assertNotIn("SW5_BCPACK_GATE", env)
        self.assertNotIn("SW5_BCPACK_IMAGE", env)

    def test_bcpack_of_another_romfs_has_no_expected_hash(self):
        self.make_romfs(sha256="0" * 64)
        self.assertNotIn("--expect-sha256", self.be.bcpack_command())

    def test_bcpack_that_is_not_the_tested_one_is_taken_when_its_checks_passed(self):
        self.make_romfs()
        self.effects["bcpack"] = lambda cmd, env: (self.make_bcpack(sha256="1" * 64), 4)[1]
        self.assertTrue(self.be._bcpack_step())
        self.assertIn("逐字节", self.ev.said[-1])
        self.assertIn("1" * 16, self.ev.said[-1])
        self.assertTrue(self.be._done()["bcpack"], "and taken as done next time")
        with mock.patch.object(sw5_v196608, "BCPACK_SHA256", "3" * 64):
            self.assertFalse(self.be._done()["bcpack"], "a later backend's tested pack: made anew")
        self.make_bcpack()
        self.effects["bcpack"] = lambda cmd, env: (self.make_bcpack(), 0)[1]
        self.assertTrue(self.be._bcpack_step())
        self.assertFalse((self.s / "nx2h-steps" / "bcpack-other.txt").exists(), "a later run's note goes")

    def test_bcpack_that_differs_and_failed_its_checks_fails(self):
        self.make_romfs()
        for kw in ({"checks": "FAILED"}, {"ok": False}):
            with self.subTest(kw):
                self.effects["bcpack"] = lambda cmd, env, kw=kw: (self.make_bcpack(sha256="1" * 64, **kw), 4)[1]
                self.assertFalse(self.be._bcpack_step())
                self.assertIn("自检也没有全部通过", self.ev.reds[-1])
                self.assertFalse(self.be._done()["bcpack"])

    def test_xlate_is_built_from_this_backends_sources(self):
        with mock.patch.object(za_202.Backend, "_xlate", return_value=True) as build:
            self.assertTrue(self.be._xlate())
        build.assert_called_once_with(self.be)

    def test_spirv_cross_from_kirby(self):
        k = self.tmp / "backends" / "KSA"
        self.others["ksa_v327680"] = k
        write(k / "prepared/ksa/seed-build/spirv-cross/spirv-cross", b"SC")
        self.assertTrue(self.be._spirv_cross_bin())
        self.assertEqual(self.be.spirv_cross.read_bytes(), b"SC")
        self.assertEqual(self.runs, [])

    def test_spirv_cross_built(self):
        self.assertTrue(self.be._spirv_cross_bin())
        name, cmd, _ = self.runs[0]
        self.assertEqual(name, "spirv-cross")
        self.assertIn("SC=/repo/prepared/sw5/seed-build/spirv-cross", cmd[-1])

    def test_libs(self):
        self.assertTrue(self.be.libs())
        self.assertEqual(self.runs[0][1], [config.python(), "-I", "native-harmonyos/build_ohos.py", "--gpu", "vk", "--version",
                                           "sw5196608", "--guest", "prepared/sw5/embed"])

    def test_libs_make_the_embed_again_with_four_modules(self):
        write(self.s / "embed" / "guest_images.S", '.incbin "Z:/another/pc/main.bin"\n')
        (self.s / "rewrite" / "rewritten").mkdir(parents=True)
        (self.s / "x0").mkdir(parents=True)
        self.assertTrue(self.be.libs())
        self.assertEqual([n for n, _, _ in self.runs], ["embed", "libs"])
        self.assertEqual(self.runs[0][1][-1], "sw5196608", "gen_embed_ohos.py's four-module table")


class Fonts(Sw5Base):
    """Without keys here: fonts.firmware_folders would look through the folders around them."""

    def test_the_chosen_card_is_read_first(self):
        modded = Item(self.tmp / f"(MOD) [{TITLE}].xci", "xci", [(TITLE, "v0", "base")])
        clean = Item(self.tmp / f"SW5 [{TITLE}].xci", "xci", [(TITLE, "v0", "base")])
        with mock.patch.object(Backend, "_fonts", return_value=True) as read:
            self.assertTrue(self.be._fonts_step(None, [modded, clean], clean.path))
        read.assert_called_once_with(None, [clean, modded])

    def test_no_card_and_no_firmware(self):
        nsz = Item(self.tmp / "u.nsz", "nsz", [(UPDATE_TITLE, "v196608", "update")])
        with mock.patch.object(Backend, "_fonts", side_effect=AssertionError("read")):
            self.assertFalse(self.be._fonts_step(None, [nsz]))
        self.assertIn("系统字体", self.ev.reds[-1])

    def test_the_fonts_another_game_made(self):
        with mock.patch.object(fonts, "ready", lambda: self.tmp / "work" / "shared-fonts"), \
                mock.patch.object(Backend, "_fonts", return_value=True):
            self.assertTrue(self.be._fonts_step(None, []))


class ScriptsOfTheBackend(unittest.TestCase):
    """The backend's own scripts as NX2 adapted them (backends/SW5): read, never run."""
    NH = REPO / "backends" / "SW5" / "native-harmonyos"

    def prepare_guest(self, ver):
        saved_path, saved = list(sys.path), {m: sys.modules.get(m) for m in ("ohos_env", "upstream")}
        dont = sys.dont_write_bytecode
        sys.dont_write_bytecode = True   # nothing written into the backend
        try:
            spec = importlib.util.spec_from_file_location("sw5_prepare_guest", self.NH / "prepare_guest.py")
            pg = importlib.util.module_from_spec(spec)
            with mock.patch.dict(os.environ, {"TOTK_D2R_IMAGE": "", "TOTK_SHARED_FONTS": ""}):
                spec.loader.exec_module(pg)
                return pg.commands(ver)
        finally:
            sys.dont_write_bytecode = dont
            sys.path[:] = saved_path
            for m, mod in saved.items():
                if mod is None:
                    sys.modules.pop(m, None)
                else:
                    sys.modules[m] = mod

    def test_prepare_guest_does_what_prepare_guest_sh_did_for_sw5(self):
        docker, embed, gamedata = self.prepare_guest("sw5196608")
        script = docker[-1]
        self.assertEqual(docker[-4:-1], ["nativegames-tools:1", "sh", "-c"])
        self.assertIn("-DTOTK_GAME_SW5=1 -DGAME_SDK_OLD=1 -DGAME_MOVIE_HOST=1 -DTOTK_OHOS_EXPORT=1 -I/tmp/rt", script)
        self.assertNotIn("GAME_INIT_START4", script, "the SW5 sdk exports only the 5-argument nn::init::Start")
        self.assertIn("/tmp/rt/game_patches_sw5.c", script)
        self.assertIn("env TOTK_EXPORT_SW5=1 /tmp/b/export_text $P/prepared/sw5/rewrite/rewritten $V/x0 > /tmp/b/export.log", script)
        self.assertIn("python3 -B $P/native-harmonyos/sw5/prepare_runtime_sw5.py --rewritten $P/prepared/sw5/rewrite/rewritten "
                      "--report $P/prepared/sw5/rewrite/rewritten/phase12-validation.json --out $V/game-data "
                      "--exefs $P/prepared/sw5/update/exefs", script)
        self.assertEqual(embed[1:], ["-I", "native-harmonyos/gen_embed_ohos.py", "prepared/sw5/rewrite/rewritten", "prepared/sw5/x0",
                                     "prepared/sw5/embed", "sw5196608"])
        self.assertEqual(gamedata[1:], ["-I", "native-harmonyos/game_data_ohos.py", "prepared/sw5/romfs", "prepared/sw5/shared-fonts",
                                        "prepared/sw5/game-data"])

    def test_prepare_guest_py_says_what_prepare_guest_sh_says(self):
        """oot_same.py reads the export flags from prepare_guest.sh; NX2 runs prepare_guest.py: the same for every version."""
        sh = (self.NH / "prepare_guest.sh").read_text(encoding="utf-8")
        case = sh[sh.index('case "$VER" in'):sh.index("esac")]
        arms = dict(re.findall(r"^  (\w+)\) (.*?);;", case, re.M | re.S))
        tree = ast.parse((self.NH / "prepare_guest.py").read_text(encoding="utf-8"))
        node = next(n.value for n in tree.body if isinstance(n, ast.Assign) and getattr(n.targets[0], "id", "") == "VERSIONS")
        versions = {ast.literal_eval(k): {kw.arg: ast.literal_eval(kw.value) for kw in v.keywords}
                    for k, v in zip(node.keys, node.values)}
        self.assertEqual(set(arms), set(versions))
        for ver, v in versions.items():
            with self.subTest(ver):
                arm = arms[ver]
                defs = re.search(r'DEFS="([^"]*)"', arm).group(1).replace("\\$P", "$P")
                patches = re.search(r"PATCHES=(\S+?);?\s", arm + " ").group(1).replace("\\$P", "$P")
                xenv = re.search(r'XENV="([^"]*)"', arm).group(1)
                self.assertEqual((defs, patches, xenv), (v["defs"], v["patches"], v["xenv"]))
                embed = re.search(r"EMBED_VER=(\w+)", arm)
                self.assertEqual(embed.group(1) if embed else None, v["embed"])

    def test_kirby_gets_the_umbrella_macros_game_version_h_requires(self):
        script = self.prepare_guest("ksa327680")[0][-1]
        self.assertIn("-DTOTK_GAME_KSA=1 -DGAME_SDK_OLD=1 -DGAME_INIT_START4=1 -DGAME_MOVIE_HOST=1", script)
        self.assertIn("ksa/prepare_runtime_ksa.py", script)

    def test_the_seed_takes_nx2s_places(self):
        seed = (self.NH / "sw5" / "sw5_seed.py").read_text(encoding="utf-8")
        for name in ("SW5_VARIANTS", "SW5_FAILURES_TSV", "SW5_IMG_HANDLE_TSV"):
            self.assertIn(f"os.environ['{name}']", seed)
        self.assertIn("os.environ.get('NXNATIVE') or PORT.parent / 'nxnative'", seed)
        self.assertIn("census_skipped=dev is None", seed)
        self.assertIn("except OSError:   # no git on this PC", seed)
        self.assertIn("os.environ.get('SW5_VARIANTS')", (self.NH / "sw5" / "seed_check_sw5.py").read_text(encoding="utf-8"))

    def test_texbuf_keeps_the_device_fills(self):
        """--texbuf rewrites its own rows only: the tracked list's device fill answering slots 0 and 1 buffer stays."""
        tree = ast.parse((self.NH / "sw5" / "sw5_seed.py").read_text(encoding="utf-8"))
        fn = next(n for n in tree.body if isinstance(n, ast.FunctionDef) and n.name == "texbuf_row")
        ns = {"re": re, "TEXBUF_SLOTS": [16, 17, 18, 19, 20, 21]}
        exec(compile(ast.Module(body=[fn], type_ignores=[]), "texbuf_row", "exec"), ns)
        rows = [l for l in (self.NH / "sw5" / "sw5196608-variants.tsv").read_text(encoding="utf-8").splitlines()
                if l and not l.startswith("#")]
        mine = [l for l in rows if ns["texbuf_row"](l)]
        self.assertTrue(mine)
        self.assertFalse(any(len(l.split("\t")) > 3 and l.split("\t")[3] for l in mine), "no device fill (a sha1) among them")
        self.assertFalse(ns["texbuf_row"]("x\tcs\ttex:0=buffer;tex:1=buffer"))
        self.assertTrue(ns["texbuf_row"]("x\tps\ttex:16=buffer;tex:21=buffer"))

    def test_decompress_sw5_sh(self):
        sh = (self.NH / "sw5" / "decompress_sw5.sh").read_bytes()
        self.assertNotIn(b"\r", sh)
        text = sh.decode("utf-8")
        pins = "cryptography==50.0.2 lz4==4.4.5 capstone==5.0.9 nsz==5.0.0"
        self.assertIn(pins, text)
        self.assertIn(pins, (self.NH / "sw5" / "merge_sw5.sh").read_text(encoding="utf-8"), "the same Python environment")
        for want in ("nsz -D --keys /keys/prod.keys", "CORRUPTED", '.nsp.done"', "SW5_UPDATE_ID", 'mv "$PART" "$OUT"',
                     'echo "nsz ready"', '*.nsz) IN="$SRC0" ;;', 'IN="$COPY/$STEM.nsz"; cp "$SRC0" "$IN"'):
            self.assertIn(want, text)
        self.assertLess(text.index('echo "nsz ready"'), text.index("echo \"decompressing "), "the marker before the work")
        self.assertNotIn("ln -s", text, "nsz resolves links: an odd-cased name is copied, not linked")

    def test_build_xlate_sh_runs_publish_native(self):
        sh = (self.NH / "xlate" / "build_xlate.sh").read_text(encoding="utf-8")
        last = [l for l in sh.splitlines() if l.strip()][-1]
        self.assertEqual(last, 'sh "$W/games/totk/tools/totk_xlate/publish_native.sh" dotnet --out /out')
        self.assertIsNone(re.search(r'(?m)^\s*sh"', sh), "a command glued to its argument")

    def test_the_runtime_makes_the_bcpack_folder_for_sw5_only(self):
        c = (self.NH / "ohos" / "totk_napi.c").read_text(encoding="utf-8")
        m = re.search(r'#if defined\(TOTK_GAME_SW5\)\n(?:\s*/\*.*?\*/\n)?\s*snprintf\(path, sizeof path, "%s/bcpack", work_dir\); '
                      r'mkdir\(path, 0770\);\n#endif', c, re.S)
        self.assertTrue(m, "android/bcpack made at start, SW5 only")

    def test_no_fixed_places(self):
        bc = (self.NH / "sw5" / "bcpack" / "bcpack.py").read_text(encoding="utf-8")
        self.assertIn("GATE = os.environ.get('SW5_BCPACK_GATE') or ''", bc)
        inspect = (self.NH / "sw5" / "inspect_sw5.py").read_text(encoding="utf-8")
        self.assertIn("default=UPSTREAM", inspect)
        hap = (self.NH / "build_hap.ps1").read_text(encoding="utf-8")
        self.assertIn("& $pyExe @pyPre -B (Join-Path $PSScriptRoot 'sw5\\hap_lib_check.py')", hap)
        self.assertNotIn("& python -B", hap)


if __name__ == "__main__":
    unittest.main()
