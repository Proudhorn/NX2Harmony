"""The Mario Kart World 1.8.0 backend (nx2h/backends/mkw_v917504.py): its steps and their done checks, the inputs it picks,
the files it sends, and the commands its key steps build, with every script, container and phone call mocked (nothing
runs, no Docker). The last class reads the MKW backend's own scripts as NX2 carries them (backends/MKW) for the options
this module relies on."""
from __future__ import annotations

import hashlib
import importlib.util
import json
import os
import shutil
import sys
import tempfile
import time
import unittest
from pathlib import Path
from unittest import mock

REPO = Path(__file__).resolve().parents[1]
if str(REPO) not in sys.path:
    sys.path.insert(0, str(REPO))

from nx2h import config, scan  # noqa: E402
from nx2h.backends import BACKENDS, MARKERS, load  # noqa: E402
from nx2h.backends import common  # noqa: E402
from nx2h.backends import mkw_v917504 as mkw  # noqa: E402
from nx2h.backends import oot_v131072 as oot  # noqa: E402

MKW_DIR = REPO / "backends" / "MKW"
PART = "0400C3F00006E000-v917504-update"
MODS = ("main", "subsdk0", "subsdk1", "sdk")


class Ev:
    """The events a backend sends, kept as text."""
    json = False

    def __init__(self):
        self.lines = []

    def say(self, t):
        self.lines.append(("say", t))

    def red(self, t):
        self.lines.append(("red", t))

    def step(self, t):
        self.lines.append(("step", t))

    def detail(self, t):
        pass

    def detail_end(self):
        pass

    def progress(self, *a, **k):
        pass

    def text(self, kind="red"):
        return "\n".join(t for k, t in self.lines if k == kind)


class Hdc:
    exe, server = "hdc.exe", ""

    def __init__(self, target="", meminfo=""):
        self.target = target
        self.meminfo = meminfo
        self.shells = []

    def available(self):
        return False

    def shell(self, cmd, timeout=60):
        self.shells.append(cmd)
        return self.meminfo if "meminfo" in cmd else ""


class Base(unittest.TestCase):
    """A backend over an empty temporary folder: the expected file of a made-up game with the real module names."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="nx2h-mkw-"))
        self.addCleanup(shutil.rmtree, self.tmp, True)
        self.root = self.tmp / "MKW"
        self.others = self.tmp / "other"
        (self.root / "assets").mkdir(parents=True)
        self.exefs_sha = {m: hashlib.sha256(m.encode()).hexdigest() for m in MODS + ("rtld", "main.npdm")}
        (self.root / mkw.EXPECTED).write_text(json.dumps(dict(
            build_id={m: f"{i:032x}" for i, m in enumerate(MODS)}, exefs_sha256=self.exefs_sha)), encoding="utf-8")
        roots = {"mkw_v917504": self.root}
        patches = [mock.patch.object(config, "backend_root", lambda k: roots.get(k, self.others / k)),
                   mock.patch.object(config, "games", lambda: []),
                   mock.patch.object(config, "LOGS", self.tmp / "logs"),
                   mock.patch.object(common.bundles, "for_game", lambda t, s="": f"nx2h.u000000.{s}"),
                   mock.patch.object(common.device, "find_deveco", lambda *a, **k: mock.Mock(use=None)),
                   mock.patch.object(common.device, "java_for_scripts", lambda path: None)]
        for p in patches:
            p.start()
            self.addCleanup(p.stop)
        self.ev, self.hdc = Ev(), Hdc()
        self.be = mkw.Backend(self.ev, self.hdc)

    def touch(self, rel, data=b"x"):
        p = self.root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
        return p

    def report(self, status="pass", hashes=None):
        hashes = dict(self.exefs_sha, **(hashes or {}))
        self.touch("prepared/mkw/rewrite/rewritten/phase12-validation.json", json.dumps(dict(
            status=status, module_file_sha256={f"exefs/{m}": hashes[m] for m in MODS})).encode())

    def labels(self):
        return [label for label, _, _ in self.be.steps({"nup": None}, None, [])]


class Identity(Base):
    def test_registered_and_named(self):
        self.assertEqual(BACKENDS["mkw_v917504"], "nx2h.backends.mkw_v917504")
        self.assertEqual(MARKERS["mkw_v917504"], ("native-harmonyos/mkw/rewrite_mkw.py", "MKW"))
        self.assertEqual(config.DEFAULT_BACKENDS["mkw_v917504"], "MKW")
        self.assertIs(load("mkw_v917504"), mkw.Backend)
        b = self.be
        self.assertEqual((b.key, b.title_id, b.version, b.update, b.slug, b.log_name),
                         ("mkw_v917504", "0400C3F00006E000", "1.8.0", "v917504", "mkw", "mkw"))
        self.assertEqual(b.bundle, "nx2h.u000000.mkw")
        self.assertEqual(b.disk_gb, 60)

    def test_no_unicorn_needed(self):
        """The rewrite runs --skip-equiv, so the tools image needs only the SPIR-V tools."""
        self.assertEqual(mkw.Backend.tools_py, ())
        with mock.patch.object(oot.proc, "run", return_value=mock.Mock(returncode=0)) as run:
            self.assertTrue(self.be._has_tools())
        script = run.call_args[0][0][-1]
        self.assertNotIn("unicorn", script)
        self.assertIn("spirv-val", script)

    def test_places(self):
        p = self.root / "prepared"
        self.assertEqual(self.be.part, p / "nup" / PART)
        self.assertEqual(self.be.seed, p / "mkw" / "seed-build" / "shaders" / "mkw917504")
        self.assertEqual(self.be.spirv_cross, p / "mkw" / "seed-build" / "spirv-cross" / "spirv-cross")
        self.assertEqual(self.be.xlate, self.root / "artifacts" / "xlate-ohos-ns2-spill" / "totk_xlate")
        self.assertEqual(self.be.xlate_src, self.root / "artifacts" / "xlate-src-ns2-spill")


class Steps(Base):
    def test_order(self):
        want = ["解开 NUP", "核对游戏模块", "改写游戏代码", "运行时表", "打包 RomFS", "系统字体", "客体库", "游戏数据",
                "着色器翻译器", "SPIRV-Cross", "打包种子", "libopus", "dav1d"]
        got = self.labels()
        self.assertEqual(len(got), len(want))
        for label, word in zip(got, want):
            self.assertIn(word, label)

    def test_nothing_made_yet(self):
        d = self.be._done()
        self.assertFalse(any(d.values()), d)
        self.assertTrue(self.be.needs_inputs())
        self.assertTrue(self.be.needs_nxnative())
        self.assertTrue(self.be.needs_zstd())

    def test_finished_steps_are_skipped(self):
        """With every product there no step runs (a rerun continues where it stopped)."""
        ran = []
        steps = [(label, (lambda: True), (lambda label=label: ran.append(label))) for label in self.labels()]
        self.assertTrue(self.be._steps(steps))
        self.assertEqual(ran, [])
        self.assertEqual(self.ev.text("say").count("已有，跳过"), len(steps))

    def test_a_step_without_its_product_fails(self):
        self.assertFalse(self.be._steps([("x", lambda: False, lambda: True)]))
        self.assertIn("没有产出预期的文件", self.ev.text())

    def test_unpack_done(self):
        self.touch(f"prepared/nup/{PART}/exefs/main")
        self.assertFalse(self.be._done()["unpack"])
        self.touch(f"prepared/nup/{PART}/.part.json")
        self.assertTrue(self.be._done()["unpack"])

    def test_modules_checked_against_the_expected_file(self):
        for m in MODS:
            i = MODS.index(m)
            head = b"NSO0" + bytes(0x3c) + bytes.fromhex(f"{i:032x}")
            self.touch(f"prepared/nup/{PART}/exefs/{m}", head)
        self.assertFalse(self.be._modules_ok())   # their SHA-256 are not the expected ones
        e = json.loads((self.root / mkw.EXPECTED).read_text())
        e["exefs_sha256"] = {m: hashlib.sha256((self.be.exefs / m).read_bytes()).hexdigest() for m in MODS}
        (self.root / mkw.EXPECTED).write_text(json.dumps(e))
        self.be._expected = None
        self.assertTrue(self.be._modules_ok())
        self.assertTrue(self.be._check_modules())

    def test_rewrite_done_only_on_a_passing_report_of_these_modules(self):
        self.assertFalse(self.be._done()["rewrite"])
        self.report()
        self.assertTrue(self.be._done()["rewrite"])
        self.report(status="fail")
        self.assertFalse(self.be._done()["rewrite"])
        self.report(hashes={"subsdk1": "0" * 64})   # a four-module game: subsdk1 counts
        self.assertFalse(self.be._done()["rewrite"])

    def test_guest_done_when_newer_than_its_sources(self):
        src = self.touch("native-harmonyos/overlay/runtime/game_patches_mkw.c")
        x0 = self.touch("prepared/mkw/x0/main.x0.bin")
        emb = self.touch("prepared/mkw/embed/guest_modules.c")
        now = time.time()
        os.utime(src, (now - 30, now - 30))
        os.utime(x0, (now - 20, now - 20))
        os.utime(emb, (now - 10, now - 10))
        self.assertTrue(self.be._done()["embed"])
        os.utime(src, (now, now))   # the frame-step patches changed: export again
        self.assertFalse(self.be._done()["embed"])

    def test_seed_done_needs_the_note(self):
        self.touch("prepared/mkw/seed-build/shaders/mkw917504/seed.vkpack")
        self.touch("prepared/mkw/seed-build/shaders/mkw917504/sb-align.txt", b"256\n")
        self.assertFalse(self.be._done()["seed"], "a pack an unfinished run left behind")
        self.be._note("seed")
        self.touch(mkw.VARIANTS, b"# header\nk1-a\tps\tfout:0=uint\nk2-b\tvs\tattr:0=float\tsha\n")
        self.touch("prepared/mkw/seed-build/variants.json", b'{"rows": 2}')
        d = self.be._done()
        self.assertTrue(d["seed"] and d["seed_split"] and d["seed_spirvcross"])
        self.assertFalse(self.be.needs_zstd())

    def test_seed_made_again_for_a_longer_variants_list(self):
        """A newer backend may list more variants: the seed made for the old list is not done any more."""
        self.touch("prepared/mkw/seed-build/shaders/mkw917504/seed.vkpack")
        self.touch("prepared/mkw/seed-build/shaders/mkw917504/sb-align.txt", b"256\n")
        self.be._note("seed")
        self.touch(mkw.VARIANTS, b"# header\nk1-a\tps\tfout:0=uint\nk2-b\tvs\tattr:0=float\tsha\n")
        self.touch("prepared/mkw/seed-build/variants.json", b'{"rows": 1}')
        self.assertFalse(self.be._done()["seed"])

    def test_split_done_by_its_note(self):
        self.touch("prepared/mkw/shader-split/shader_map.tsv")
        self.assertFalse(self.be._done()["seed_split"])
        self.be._note("seed_split")
        self.assertTrue(self.be._done()["seed_split"])

    def test_game_files_needed_until_everything_made_from_them_is_there(self):
        self.report()
        self.touch("prepared/mkw/game-data/runtime-tables.bin")
        self.touch("prepared/mkw/romfs/romfs.bin")
        self.touch("prepared/mkw/romfs/index.json")
        self.assertTrue(self.be.needs_inputs(), "the shader list still reads the unpacked game")
        self.touch("prepared/mkw/shader-split/shader_map.tsv")
        self.be._note("seed_split")
        self.assertFalse(self.be.needs_inputs())
        labels = self.be.steps({"nup": None}, None, [])
        self.assertTrue(labels[0][1]() and labels[1][1](), "unpack and module check skipped")

    def test_xlate_done(self):
        self.touch("artifacts/xlate-ohos-ns2-spill/totk_xlate")
        self.assertFalse(self.be._done()["xlate"])
        self.touch("artifacts/xlate-ohos-ns2-spill/totk_xlate.sha256")
        self.assertTrue(self.be._done()["xlate"])
        self.touch("artifacts/xlate-ohos-ns2/totk_xlate")   # the production translator is not this one
        self.assertTrue(self.be._done()["xlate"])


class Inputs(Base):
    def item(self, titles, kind="nup"):
        return scan.Item(Path(f"X:/games/{kind}-{len(titles)}.{kind}"), kind, titles)

    def test_picks_the_update_only_nup(self):
        good = self.item([("0400C3F00006E000", "v917504", "update")])
        older = self.item([("0400C3F00006E000", "v851968", "update")])
        card = self.item([("0400C3F00006E000", "v917504", "update")], kind="nsp")
        inputs, problems = self.be.pick_inputs([older, card, good])
        self.assertEqual(inputs, {"nup": good.path})
        self.assertEqual(problems, [])

    def test_base_plus_800_update_counts_too(self):
        other = self.item([("0400C3F00006E800", "v917504", "update")])
        self.assertEqual(self.be.pick_inputs([other])[0]["nup"], other.path)

    def test_another_game_or_version_is_a_problem(self):
        for titles in ([("0400486024DEC800", "v917504", "update")], [("0400C3F00006E000", "v851968", "update")]):
            inputs, problems = self.be.pick_inputs([self.item(titles)])
            self.assertIsNone(inputs["nup"])
            self.assertEqual(len(problems), 1)
            self.assertIn("v917504", problems[0])

    def test_keys_only_for_the_fonts(self):
        with mock.patch("nx2h.fonts.ready", return_value=None):
            self.assertTrue(self.be.needs_keys())
            self.touch("prepared/mkw/shared-fonts/manifest.json")
            self.assertFalse(self.be.needs_keys())
        (self.root / "prepared/mkw/shared-fonts/manifest.json").unlink()
        with mock.patch("nx2h.fonts.ready", return_value=Path("X:/fonts")):
            self.assertFalse(self.be.needs_keys())


class Push(Base):
    def test_paths_as_the_runtime_reads_them(self):
        for f in ("a.bfttf", "b.bfttf"):
            self.touch(f"prepared/mkw/shared-fonts/{f}")
        rels = [rel for _, rel in self.be.push_list()]
        self.assertEqual(rels, ["game-mkw/runtime-tables.bin", "game-mkw/romfs-config.txt", "game-mkw/shared-fonts.txt",
                                "game-mkw/fonts/a.bfttf", "game-mkw/fonts/b.bfttf", "game-mkw/runtime-index.bin",
                                "game-mkw/romfs.bin", "android/shaders/mkw917504/sb-align.txt",
                                "android/shaders/mkw917504/seed.vkpack"])
        local = dict((rel, p) for p, rel in self.be.push_list())
        self.assertEqual(local["android/shaders/mkw917504/seed.vkpack"],
                         self.root / "prepared/mkw/seed-build/shaders/mkw917504/seed.vkpack")
        self.assertEqual(local["game-mkw/romfs.bin"], self.root / "prepared/mkw/romfs/romfs.bin")

    def test_the_app_is_stopped_before_the_push(self):
        with mock.patch.object(common.BaseBackend, "push", return_value=True):
            self.assertTrue(self.be.push())
        self.assertIn("aa force-stop nx2h.u000000.mkw", self.hdc.shells)


class Phone(Base):
    def prepare(self, meminfo, target="SER"):
        self.hdc.target, self.hdc.meminfo = target, meminfo
        with mock.patch.object(mkw.Backend, "upstream_ready", return_value=False) as up:
            self.be.prepare({}, None, [])
        return up.called

    def test_prepare_leaves_the_phone_to_cli(self):
        """cli checks the phone before signing, and only when the build installs: a HAP-only build (--no-install) with a
        remembered phone plugged in is never refused here."""
        self.assertTrue(self.prepare("MemTotal:       15876512 kB\nMemFree: 1 kB\n"))
        self.assertEqual(self.ev.text(), "")

    def test_phone_note_for_less_memory_than_the_tested_phone(self):
        self.hdc.target, self.hdc.meminfo = "SER", "MemTotal:       11534336 kB\n"
        self.assertIn("SGU-AL10", self.be.phone_note())
        self.hdc.meminfo = "MemTotal:       20129076 kB\n"
        self.assertEqual(self.be.phone_note(), "")
        self.hdc.target = ""
        self.assertEqual(self.be.phone_note(), "")

    def test_no_phone_or_no_answer_goes_on(self):
        self.assertTrue(self.prepare("", target=""))
        self.assertEqual(self.hdc.shells, [], "no phone: not asked")
        self.assertTrue(self.prepare("[Fail]ExecuteCommand need connect-key?"))


class CommandBase(Base):
    """The commands the key steps build (self._run / self._docker captured)."""

    def setUp(self):
        super().setUp()
        self.runs, self.dockers = [], []

        def run(name, cmd, cwd=None, env=None):
            self.runs.append((name, [str(c) for c in cmd], env))
            return self.result.get(name, (0, []))
        self.result = {}
        for p in (mock.patch.object(self.be, "_run", side_effect=run),
                  mock.patch.object(self.be, "_docker", side_effect=lambda *a, **k: self.dockers.append((a, k)) or True),
                  mock.patch.object(self.be, "_d2r", return_value=True),
                  mock.patch.object(self.be, "_py_with", return_value="PY"),
                  mock.patch.object(self.be, "nxnative", return_value=Path("X:/nxnative"))):
            p.start()
            self.addCleanup(p.stop)

    def step(self, word, inputs=None):
        return next(run for label, _, run in self.be.steps(inputs or {"nup": Path("X:/g/mkw.nup")}, None, [])
                    if word in label)


class Commands(CommandBase):
    def test_unpack_with_the_ports_own_tool(self):
        self.assertTrue(self.step("解开 NUP")())
        name, cmd, _ = self.runs[-1]
        self.assertEqual(cmd, ["PY", "tools/nup_extract.py", str(Path("X:/g/mkw.nup")), "--out", "prepared/nup", "--parts", "update"])
        self.assertFalse(self.step("解开 NUP", {"nup": None})())
        self.assertIn("NUP", self.ev.text())

    def test_rewrite_skips_equiv_and_never_records(self):
        self.assertTrue(self.step("改写")())
        (name, image, mounts, cmd), _ = self.dockers[-1]
        self.assertEqual((name, image), ("rewrite", "nativegames-tools:1"))
        self.assertEqual(mounts, [(self.root, "/repo", False)])
        self.assertEqual(cmd, ["python3", "/repo/native-harmonyos/mkw/rewrite_mkw.py", "--exefs", f"/repo/prepared/nup/{PART}/exefs",
                               "--out", "/repo/prepared/mkw/rewrite", "--skip-equiv"])
        self.assertNotIn("--record", cmd)

    def test_tables_from_the_original_modules(self):
        self.assertTrue(self.step("运行时表")())
        (name, image, mounts, cmd), _ = self.dockers[-1]
        self.assertEqual(name, "tables")
        self.assertIn("/repo/native-harmonyos/mkw/prepare_runtime_mkw.py", cmd)
        self.assertEqual(cmd[cmd.index("--exefs") + 1], f"/repo/prepared/nup/{PART}/exefs")
        self.assertEqual(cmd[cmd.index("--out") + 1], "/repo/prepared/mkw/game-data")

    def test_romfs_from_the_unpacked_part_checked_against_the_nup(self):
        self.assertTrue(self.step("RomFS")())
        name, cmd, _ = self.runs[-1]
        self.assertEqual((name, cmd), ("romfs", ["PY", "native-harmonyos/mkw/pack_romfs_mkw.py", f"prepared/nup/{PART}",
                                                  str(Path("X:/g/mkw.nup")), "prepared/mkw/romfs"]))
        self.assertFalse(self.step("RomFS", {"nup": None})())

    def test_guest_for_four_modules(self):
        self.assertTrue(self.step("客体库")())
        name, cmd, env = self.runs[-1]
        self.assertEqual(cmd[-2:], ["native-harmonyos/prepare_guest.py", "mkw917504"])
        self.assertEqual(cmd[1], "-I")
        self.assertEqual(env["TOTK_D2R_IMAGE"], "nativegames-tools:1")
        self.assertEqual(env["NXNATIVE"], str(Path("X:/nxnative")))

    def test_translator_with_the_spill_from_this_backend(self):
        with mock.patch.object(oot.mirrors, "nuget_envs", lambda say=None: [{}]):
            self.assertTrue(self.step("着色器翻译器")())
        name, cmd, _ = self.runs[-1]
        self.assertEqual(name, "xlate-src")
        self.assertEqual(cmd[-2:], ["native-harmonyos/xlate/prepare_xlate_ns2.py", str(self.root / "artifacts/xlate-src-ns2-spill")])
        (name, image, mounts, _), _ = self.dockers[-1]
        self.assertEqual(image, oot.DOTNET)
        self.assertIn((self.root / "artifacts/xlate-ohos-ns2-spill", "/out", False), mounts)

    def test_env_drops_the_hand_runs_switches(self):
        with mock.patch.dict(os.environ, {"MKW_SEED_BUILD": "X:/elsewhere", "MKW_XLATE": "X:/old", "MKW_SEED_VOLUME": "mkw-seed-work",
                                          "MKW_SPLIT": "X:/split", "OOT_XLATE": "X:/o"}),                 mock.patch.object(self.be, "zstd", return_value=""):
            env = self.be._oot_env()
        for k in ("MKW_SEED_BUILD", "MKW_SEED_VOLUME", "MKW_SPLIT", "OOT_XLATE"):
            self.assertNotIn(k, env)
        self.assertEqual(env["MKW_XLATE"], str(self.be.xlate))
        self.assertEqual(env["MKW_DUMP"], str(self.root / "prepared" / "nup" / PART))
        self.assertEqual(env["MKW_SPIRV_CROSS"], str(self.be.spirv_cross))
        self.assertIn(str(Path(config.python()).parent), env["PATH"].split(os.pathsep), "the Python of build_hap's hap_icon.py")

    def test_spirv_cross_copied_or_built_where_the_seed_looks(self):
        theirs = self.others / "za_202" / "prepared/za/seed-build/spirv-cross/spirv-cross"
        theirs.parent.mkdir(parents=True)
        theirs.write_bytes(b"ELF")
        self.assertTrue(self.step("SPIRV-Cross")())
        self.assertEqual(self.be.spirv_cross.read_bytes(), b"ELF")
        theirs.unlink()
        self.be.spirv_cross.unlink()
        self.assertTrue(self.step("SPIRV-Cross")())
        (name, image, mounts, cmd), _ = self.dockers[-1]
        self.assertEqual((name, image), ("spirv-cross", "python:3.14"))
        self.assertIn("SC=/repo/prepared/mkw/seed-build/spirv-cross", cmd[-1])


class Seed(CommandBase):
    """One mkw_seed.py --all --variants run, then its variants and pack checked here."""

    def setUp(self):
        super().setUp()
        self.touch(mkw.VARIANTS, b"# header\nk1-a\tps\tfout:0=uint\nk2-b\tvs\tattr:0=float\tsha\n")
        for p in (mock.patch.object(self.be, "zstd", return_value=r"X:\zstd\zstd.exe"),
                  mock.patch.object(self.be, "_seed_tools", return_value=True),
                  mock.patch.object(self.be, "_ensure_base", return_value=True)):
            p.start()
            self.addCleanup(p.stop)

    def made(self, variants=None, size=None):
        """What a finished mkw_seed.py --all leaves in seed-build."""
        pack = self.touch("prepared/mkw/seed-build/shaders/mkw917504/seed.vkpack", b"P" * 100)
        self.touch("prepared/mkw/seed-build/shaders/mkw917504/sb-align.txt", b"256\n")
        self.touch("prepared/mkw/seed-build/seed-report.json", json.dumps(
            dict(seed=dict(bytes=size or pack.stat().st_size, entries=7))).encode())
        if variants is not None:
            self.touch("prepared/mkw/seed-build/variants.json", json.dumps(variants).encode())

    def run_seed(self, lines=(), made=None):
        def after(name, cmd, cwd=None, env=None):
            self.runs.append((name, [str(c) for c in cmd], env))
            if made:
                made()
            return 0, list(lines)
        with mock.patch.object(self.be, "_run", side_effect=after):
            return self.step("打包种子")()

    def test_the_command_and_its_environment(self):
        with mock.patch.object(mkw.shutil, "which", return_value=None):   # zstd not on PATH: its folder goes first
            ok = self.run_seed(["[10:00:00] split in 683 s: done"],
                               lambda: self.made(dict(rows=2, missing=[], unlisted=[], same=1, other=[])))
        self.assertTrue(ok, self.ev.text())
        name, cmd, env = self.runs[-1]
        self.assertEqual(name, "seed")
        self.assertEqual(cmd, ["PY", "-B", "native-harmonyos/mkw/mkw_seed.py", "--all", "--variants", mkw.VARIANTS,
                               "--volume", "mkw-seed-nx2h", "--clean", "--split-jobs", str(oot.jobs(16)), "--split"])
        self.assertNotIn("-I", cmd, "lz4 / zstd in the user's site-packages")
        self.assertEqual(env["MKW_DUMP"], str(self.root / "prepared" / "nup" / PART))
        self.assertEqual(env["NXNATIVE"], str(Path("X:/nxnative")))
        self.assertIn(r"X:\zstd", env["PATH"])
        self.assertTrue(self.be._noted("seed_split") and self.be._noted("seed"))
        self.assertTrue(self.be._done()["seed"])

    def test_the_split_is_reused_once_it_went_through(self):
        self.touch("prepared/mkw/shader-split/shader_map.tsv")
        self.touch("prepared/mkw/shader-split/log.txt", b"ok\n")
        self.be._note("seed_split")
        self.assertTrue(self.run_seed(made=lambda: self.made(dict(rows=2, missing=[], unlisted=[]))))
        self.assertNotIn("--split", self.runs[-1][1])

    def test_a_split_that_failed_is_made_again(self):
        self.touch("prepared/mkw/shader-split/shader_map.tsv")
        self.touch("prepared/mkw/shader-split/log.txt", b"[RED] 3 file(s) could not be read\n")
        self.be._note("seed_split")
        self.run_seed(made=lambda: self.made(dict(rows=2, missing=[], unlisted=[])))
        self.assertIn("--split", self.runs[-1][1])
        self.assertFalse(self.be._noted("seed_split"), "no 'split in' line: the split did not go through")

    def test_missing_variants_fail_the_step(self):
        self.assertFalse(self.run_seed(made=lambda: self.made(dict(rows=2, missing=["k1-a"], unlisted=[]))))
        self.assertIn("没进种子", self.ev.text())
        self.assertFalse(self.be._done()["seed"])

    def test_no_variants_report_fails_the_step(self):
        """mkw_seed.py --all goes on without the variants when that stage fails: no variants.json then."""
        self.touch("prepared/mkw/seed-build/variants.json", b'{"rows": 2, "missing": [], "unlisted": []}')   # an old run's
        self.assertFalse(self.run_seed(made=lambda: self.made(None)))
        self.assertFalse(self.be._noted("seed"))

    def test_a_pack_the_report_does_not_describe_fails(self):
        self.assertFalse(self.run_seed(made=lambda: self.made(dict(rows=2, missing=[], unlisted=[]), size=5)))

    def test_no_zstd_program_stops_before_the_split(self):
        with mock.patch.object(self.be, "zstd", return_value=""):
            self.assertFalse(self.run_seed())
        self.assertEqual(self.runs, [])
        self.assertIn("zstd", self.ev.text())


class Libs(CommandBase):
    def test_embed_made_again_with_the_version(self):
        self.touch("prepared/mkw/embed/guest_images.S", b'.incbin "Y:/elsewhere/main.patched.bin", 0, 16\n')
        (self.root / "prepared/mkw/rewrite/rewritten").mkdir(parents=True)
        (self.root / "prepared/mkw/x0").mkdir(parents=True)
        self.assertTrue(self.be.libs())
        (n1, embed, _), (n2, libs, _) = self.runs
        self.assertEqual((n1, embed[-1]), ("embed", "mkw917504"), "gen_embed_ohos.py's fourth argument: four modules")
        self.assertEqual(n2, "libs")
        self.assertEqual(libs[2:], ["native-harmonyos/build_ohos.py", "--gpu", "vk", "--version", "mkw917504",
                                    "--guest", "prepared/mkw/embed"])

    def test_embed_left_when_its_images_are_there(self):
        img = self.touch("prepared/mkw/rewrite/rewritten/main.patched.bin")
        self.touch("prepared/mkw/embed/guest_images.S", f'.incbin "{img.as_posix()}", 0, 16\n'.encode())
        self.assertTrue(self.be.libs())
        self.assertEqual([n for n, _, _ in self.runs], ["libs"])


@unittest.skipUnless((MKW_DIR / "native-harmonyos" / "mkw" / "rewrite_mkw.py").is_file(), "no backends/MKW here")
class BackendScripts(unittest.TestCase):
    """The MKW backend's own scripts, as NX2 carries them: the options and defaults this module relies on."""

    def text(self, rel):
        return (MKW_DIR / rel).read_text(encoding="utf-8")

    def test_rewrite_can_skip_equiv_only_on_recorded_images(self):
        t = self.text("native-harmonyos/mkw/rewrite_mkw.py")
        self.assertIn("'--skip-equiv'", t)
        self.assertIn("if a.skip_equiv and a.record:", t)
        self.assertIn("if not a.skip_equiv and importlib.util.find_spec('unicorn') is None", t)

    def test_seed_defaults_are_relative(self):
        t = self.text("native-harmonyos/mkw/mkw_seed.py")
        self.assertIn("os.environ.get('MKW_DUMP') or PORT / 'prepared' / 'nup'", t)
        self.assertIn("os.environ.get('NXNATIVE') or PORT.parent / 'nxnative'", t)
        self.assertNotRegex(t, r"[A-Z]:\\\\?(Switch|GitHub|HarmonyOS)")

    def test_romfs_packer_takes_the_unpacked_part(self):
        self.assertIn("unpacked NUP part", self.text("native-harmonyos/mkw/pack_romfs_mkw.py"))

    def test_upstream_accepts_the_packaged_copy(self):
        self.assertIn('MARKER = "NX2HARMONY-UPSTREAM.txt"', self.text("native-harmonyos/upstream.py"))

    def test_no_patch_program_and_no_shell(self):
        self.assertIn("import unidiff", self.text("native-harmonyos/xlate/prepare_xlate_ns2.py"))
        self.assertTrue((MKW_DIR / "native-harmonyos/xlate/unidiff.py").is_file())
        self.assertEqual(self.text("native-harmonyos/prepare_guest.sh").strip().splitlines()[-1],
                         'exec python -I "$(dirname "$0")/prepare_guest.py" "$@"')

    def test_dockerfile_keeps_unicorn_with_the_mirrors(self):
        t = self.text("tools/docker/d2r.Dockerfile")
        self.assertIn('${PIP_MIRROR:+--index-url "$PIP_MIRROR"} unicorn==2.1.4', t)
        self.assertIn('${PIP_MIRROR:+--index-url "$PIP_MIRROR"} capstone==5.0.9', t)
        self.assertIn("spirv-tools glslang-tools", t)

    def test_prepare_guest_embeds_four_modules(self):
        nh = MKW_DIR / "native-harmonyos"
        saved = {k: sys.modules.get(k) for k in ("ohos_env", "upstream", "prepare_guest_mkw")}
        bytecode = sys.dont_write_bytecode
        sys.dont_write_bytecode = True   # no __pycache__ in the backend's folder
        sys.path.insert(0, str(nh))
        try:
            for k in ("ohos_env", "upstream"):   # the MKW backend's own, not another backend's imported before
                sys.modules.pop(k, None)
            spec = importlib.util.spec_from_file_location("prepare_guest_mkw", nh / "prepare_guest.py")
            m = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(m)
            cmds = m.commands("mkw917504")
        finally:
            sys.dont_write_bytecode = bytecode
            while str(nh) in sys.path:
                sys.path.remove(str(nh))
            for k, v in saved.items():
                if v is None:
                    sys.modules.pop(k, None)
                else:
                    sys.modules[k] = v
        self.assertEqual(len(cmds), 2, "the export and the embed: tables and game data are other scripts'")
        self.assertIn("game_patches_mkw.c", cmds[0][-1])
        self.assertIn("export_text failed", cmds[0][-1], "a failed export stops the step")
        self.assertEqual(cmds[1][-4:], ["prepared/mkw/rewrite/rewritten", "prepared/mkw/x0", "prepared/mkw/embed", "mkw917504"])


if __name__ == "__main__":
    unittest.main()
