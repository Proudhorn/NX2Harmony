"""The Kirby Star Allies backend (nx2h/backends/ksa_v327680.py) against a backend folder made up in a temporary folder:
the steps in order with their done-checks, the card it picks, what it needs, what it pushes and the commands its key
steps build. Nothing runs: no subprocess, no Docker, no phone; settings and logs go to the temporary folder."""
from __future__ import annotations

import hashlib
import importlib.util
import json
import os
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
from nx2h.backends import common, ksa_v327680, za_202  # noqa: E402
from nx2h.backends.ksa_v327680 import Backend, MERGE_VENV, MERGE_XCI, SEED_VOLUME, VER  # noqa: E402
from nx2h.scan import Item  # noqa: E402

TITLE = "01007E3006DDA000"
MODULES = ("main", "subsdk0", "sdk")
TRACKED = ["# variant\tstage\tanswers\t[sha1]", "aa-3f38062d0133\tps\tfout:2=uint", "bb-111111111111\tvs\tattr:2=uint",
           "cc-222222222222\tvs\tattr:2=uint;attr:6=uint\t" + "0" * 40]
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


class KsaBase(unittest.TestCase):
    """A made-up backend folder (expected file, variants list, patches) and the settings, logs and other backends'
    folders in a temporary folder; the backend built on it with no phone."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp = Path(tmp.name)
        self.root = self.tmp / "backends" / "KSA"
        self.others = {}   # backend name -> folder (another backend's artifacts)
        self.make_project()
        patches = [mock.patch.object(config, "backend_root",
                                     lambda name: self.root if name == "ksa_v327680" else self.others.get(name, self.tmp / "none" / name)),
                   mock.patch.object(config, "LOGS", self.tmp / "logs"),
                   mock.patch.object(config, "LOCAL", self.tmp / "nx2h.local.json"),
                   mock.patch.object(config, "WORK", self.tmp / "work"),
                   mock.patch.object(config, "python", lambda: str(self.tmp / "py" / "python.exe")),
                   mock.patch.object(common.bundles, "for_game", lambda t, s="": "nx2h.u000000.ksa"),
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
        self.k = self.root / "prepared" / "ksa"

    def make_project(self):
        """The files of the project the backend reads, with an expected file that matches make_*'s fake game files."""
        nh = self.root / "native-harmonyos"
        write(nh / "ksa" / "ksa327680-variants.tsv", "\n".join(TRACKED) + "\n")
        write(nh / "overlay/runtime/game_patches_ksa.c", "/* patches */\n")
        write(nh / "tools/export_text.c", "/* export */\n")
        self.exefs_files = {}
        bids = {}
        for i, name in enumerate(("main", "subsdk0", "sdk", "rtld")):
            bid = bytes([i + 1]) * 16
            bids[name] = bid.hex()
            self.exefs_files[name] = b"NSO0" + bytes(0x3C) + bid + bytes([i]) * 64
        self.exefs_files["main.npdm"] = b"META" + bytes(60)
        self.romfs_bin = b"R" * 100
        self.expected = {
            "title": TITLE, "version": "v327680", "modules": list(MODULES), "build_id": bids,
            "exefs_sha256": {n: sha(d) for n, d in self.exefs_files.items()},
            "romfs": {"romfs_size": len(self.romfs_bin), "romfs_sha256": sha(self.romfs_bin), "files": 3},
            "rewritten_sha256": {f"{m}.patched.bin": sha(m.encode()) for m in MODULES},
        }
        write(self.root / "assets" / "expected-ksa-v327680.json", json.dumps(self.expected))

    # ---------- the products of each step ----------
    def make_fonts(self):
        write(self.k / "shared-fonts" / "manifest.json", "{}")
        for i in range(6):
            write(self.k / "shared-fonts" / f"{i}-font.bfttf", b"F")

    def make_inspect(self):
        for name, data in self.exefs_files.items():
            write(self.k / "update" / "exefs" / name, data)
        write(self.k / "control.json", "{}")

    def make_romfs(self, sha256=None):
        write(self.k / "romfs" / "romfs.bin", self.romfs_bin)
        write(self.k / "romfs" / "index.json", json.dumps({"romfs_size": len(self.romfs_bin), "files": [{}, {}, {}],
                                                           "romfs_sha256": sha256 or sha(self.romfs_bin)}))

    def make_rewrite(self):
        report = {"status": "pass", "rom_version": "v327680",
                  "module_file_sha256": {f"exefs/{m}": sha(self.exefs_files[m]) for m in MODULES},
                  "darwin_image_sha256": {m: sha(m.encode()) for m in MODULES}}
        write(self.k / "rewrite" / "rewritten" / "phase12-validation.json", json.dumps(report))

    def make_guest(self):
        later = os.path.getmtime(self.k / "rewrite" / "rewritten" / "phase12-validation.json") + 10
        for p, t in ((write(self.k / "x0" / "main.x0.bin"), later), (write(self.k / "embed" / "guest_modules.c"), later + 1)):
            os.utime(p, (t, t))
        for f in ("runtime-tables.bin", "romfs-config.txt", "shared-fonts.txt"):
            write(self.k / "game-data" / f)
        write(self.k / "romfs" / "runtime-index.bin")

    def make_xlate(self, root=None):
        d = (root or self.root) / "artifacts" / "xlate-ohos"
        write(d / "totk_xlate", b"ELF")
        write(d / "totk_xlate.sha256", sha(b"ELF"))

    def variants_json(self, **lists):
        res = {k: [] for k in ("missing", "refused", "invalid", "shadowed", "unlisted", "not_chosen", "default_lost")}
        res.update(rows=len(VARIANTS), sha1={v: "0" * 40 for v in VARIANTS})
        res.update(lists)
        return json.dumps(res)

    def make_seed(self, **lists):
        s = self.k / "seed-build"
        write(s / "spirv-cross" / "spirv-cross")
        write(s / "shaders" / VER / "seed.vkpack")
        write(s / "shaders" / VER / "sb-align.txt", "256\n")
        write(s / "variants.json", self.variants_json(**lists))

    def make_deps(self):
        for rel in ("native-opus/build-ohos/opus/libopus.a", "native-vpx/ohos/lib/libvpx.a", "native-dav1d/ohos/lib/libdav1d.a"):
            write(self.root / "artifacts" / rel)

    def make_all(self):
        self.make_fonts()
        self.make_inspect()
        self.make_romfs()
        self.make_rewrite()
        self.make_guest()
        self.make_xlate()
        self.make_seed()
        self.make_deps()


class Identity(KsaBase):
    def test_the_game(self):
        be = self.be
        self.assertEqual((be.key, be.title_id, be.version, be.update, be.slug, be.log_name),
                         ("ksa_v327680", TITLE, "4.0.0", "v327680", "ksa", "ksa"))
        self.assertEqual(VER, "ksa327680")
        self.assertEqual(be.disk_gb, 35)
        self.assertEqual(be.tools_py, (), "rewrite_ksa.py --skip-equiv needs no unicorn")
        self.assertFalse(be.needs_zstd())
        self.assertTrue(SEED_VOLUME.startswith("ksa-seed-") and SEED_VOLUME != "ksa-seed-work")

    def test_its_places(self):
        be = self.be
        self.assertEqual(be.exefs, self.k / "update" / "exefs")
        self.assertEqual(be.seed, self.k / "seed-build" / "shaders" / VER)
        self.assertEqual(be.xlate, self.root / "artifacts" / "xlate-ohos" / "totk_xlate")
        self.assertIsNone(be.part, "no NUP for this game")


class PickInputs(KsaBase):
    def item(self, name, kind="xci", titles=None):
        return Item(self.tmp / "games" / name, kind, list(titles or []))

    def test_the_card_whatever_its_version_tag(self):
        plain = self.item(f"Kirby [{TITLE}].xci", titles=[(TITLE, "v0", "base")])
        inputs, problems = self.be.pick_inputs([plain])
        self.assertEqual((inputs, problems), ({"xci": plain.path}, []))

    def test_the_4_0_0_card_first(self):
        plain = self.item(f"Kirby [{TITLE}].xci", titles=[(TITLE, "v0", "base")])
        tagged = self.item(f"Kirby [{TITLE}][v327680].xci",
                           titles=[(TITLE, "v0", "base"), (TITLE[:13] + "800", "v327680", "update")])
        self.assertEqual(self.be.pick_inputs([plain, tagged])[0]["xci"], tagged.path)

    def test_not_another_game_or_another_kind(self):
        other = self.item("Other [0100F2C0115B6000].xci", titles=[("0100F2C0115B6000", "v0", "base")])
        xcz = self.item(f"Kirby [{TITLE}].xcz", kind="xcz", titles=[(TITLE, "v0", "base")])
        upd = self.item(f"Kirby [{TITLE[:13]}800][v327680].nsp", kind="nsp", titles=[(TITLE[:13] + "800", "v327680", "update")])
        inputs, problems = self.be.pick_inputs([other, xcz, upd])
        self.assertIsNone(inputs["xci"])
        self.assertEqual(len(problems), 1)
        self.assertIn(TITLE, problems[0])
        self.assertIn(".xcz", problems[0], "says the compressed card is not taken")
        self.assertNotIn(".nsp", problems[0], "an update alone is not this game's base")

    def test_nothing(self):
        inputs, problems = self.be.pick_inputs([])
        self.assertEqual(inputs, {"xci": None})
        self.assertTrue(problems)


class Needs(KsaBase):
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

    def test_keys_while_the_card_or_the_fonts_are_needed(self):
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

    def test_nxnative_with_this_games_profile_only(self):
        without = self.tmp / "nx-old"
        write(without / "dm/gfx/tools/shader_split.py")
        good = self.tmp / "nx-new"
        for f in ("shader_map.tsv", "shader_facts.tsv"):
            write(good / "dm/games" / TITLE / f)
        with mock.patch.dict(os.environ, {"NXNATIVE": str(without)}), \
                mock.patch.object(config, "local", lambda: {"nxnative": str(good)}):
            self.assertEqual(self.be.nxnative(), good)


class Steps(KsaBase):
    LABELS = ["系统字体", "读卡带镜像", "核对游戏模块", "合并本体和 4.0.0 更新的 RomFS", "改写游戏代码", "客体库、运行时表和游戏数据",
              "着色器翻译器", "着色器 1/2：SPIRV-Cross", "着色器 2/2", "第三方静态库 libopus / libvpx", "第三方静态库 dav1d"]

    def test_order(self):
        steps = self.be.steps({"xci": None}, None, [])
        self.assertEqual(len(steps), len(self.LABELS))
        for (label, done, run), want in zip(steps, self.LABELS):
            with self.subTest(want):
                self.assertTrue(label.startswith(want), label)
                self.assertTrue(callable(done) and callable(run))

    def test_done_checks_follow_the_products(self):
        d = self.be._done
        self.assertFalse(any(d().values()))
        for make, key in ((self.make_fonts, "fonts"), (self.make_inspect, "inspect"), (self.make_romfs, "merge"),
                          (self.make_rewrite, "rewrite"), (self.make_guest, "guest"), (self.make_xlate, "xlate"),
                          (self.make_seed, "seed"), (self.make_deps, "deps")):
            with self.subTest(key):
                self.assertFalse(d()[key])
                make()
                self.assertTrue(d()[key])
        self.assertTrue(all(d().values()), d())
        self.assertTrue(self.be._modules_ok())

    def test_a_newer_patch_makes_the_guest_again(self):
        self.make_inspect()
        self.make_romfs()
        self.make_rewrite()
        self.make_guest()
        self.assertTrue(self.be._done()["guest"])
        p = self.root / "native-harmonyos/overlay/runtime/game_patches_ksa.c"
        t = os.path.getmtime(self.k / "x0" / "main.x0.bin") + 100
        os.utime(p, (t, t))
        self.assertFalse(self.be._done()["guest"], "game_patches_ksa.c is watched")

    def test_a_rewrite_of_another_image_is_not_done(self):
        self.make_rewrite()
        r = json.loads((self.k / "rewrite/rewritten/phase12-validation.json").read_text())
        r["darwin_image_sha256"]["sdk"] = "0" * 64
        write(self.k / "rewrite/rewritten/phase12-validation.json", json.dumps(r))
        self.assertFalse(self.be._done()["rewrite"])

    def test_everything_there_runs_nothing(self):
        self.make_all()
        be = self.be
        names = ("_fonts_step", "_inspect", "_check_modules", "_merge", "_rewrite", "_guest", "_xlate", "_spirv_cross_bin",
                 "_seed", "_deps", "_dav1d")
        for n in names:
            p = mock.patch.object(be, n, side_effect=AssertionError(n))
            p.start()
            self.addCleanup(p.stop)
        self.assertTrue(be._steps(be.steps({"xci": None}, None, [])))
        self.assertEqual(self.ev.said, ["    已有，跳过"] * len(Steps.LABELS))

    def test_a_missing_product_runs_its_step_and_stops_there(self):
        self.make_all()
        (self.k / "rewrite/rewritten/phase12-validation.json").unlink()
        be = self.be
        ran = []
        with mock.patch.object(be, "_rewrite", side_effect=lambda: ran.append("rewrite") or True), \
                mock.patch.object(be, "_guest", side_effect=AssertionError("after the failed step")):
            self.assertFalse(be._steps(be.steps({"xci": None}, None, [])))
        self.assertEqual(ran, ["rewrite"])
        self.assertIn("运行结束但没有产出预期的文件", self.ev.reds[-1])

    def test_the_variants_decide_the_seed(self):
        self.make_seed()
        self.assertTrue(self.be._done()["seed"])
        for lists in ({"missing": ["aa-3f38062d0133"]}, {"refused": ["x"]}, {"invalid": ["x"]}, {"not_chosen": ["x"]},
                      {"sha1": {v: "0" * 40 for v in VARIANTS[1:]}}):
            with self.subTest(lists):
                write(self.k / "seed-build" / "variants.json", self.variants_json(**lists))
                self.assertFalse(self.be._done()["seed"])
                self.assertTrue(self.be._done()["seed_spirvcross"], "SPIRV-Cross is still there")
        (self.k / "seed-build" / "variants.json").unlink()
        self.assertFalse(self.be._done()["seed"])


class Push(KsaBase):
    def test_push_list(self):
        self.make_fonts()
        rels = [rel for _, rel in self.be.push_list()]
        self.assertEqual(rels, ["game-ksa/runtime-tables.bin", "game-ksa/romfs-config.txt", "game-ksa/shared-fonts.txt"]
                         + [f"game-ksa/fonts/{i}-font.bfttf" for i in range(6)]
                         + ["game-ksa/runtime-index.bin", "game-ksa/romfs.bin",
                            "android/shaders/ksa327680/sb-align.txt", "android/shaders/ksa327680/seed.vkpack"])
        local = dict((rel, p) for p, rel in self.be.push_list())
        self.assertEqual(local["game-ksa/romfs.bin"], self.k / "romfs" / "romfs.bin")
        self.assertEqual(local["android/shaders/ksa327680/seed.vkpack"],
                         self.k / "seed-build" / "shaders" / "ksa327680" / "seed.vkpack")
        self.assertEqual(local["game-ksa/fonts/0-font.bfttf"], self.k / "shared-fonts" / "0-font.bfttf")

    def test_six_fonts_or_no_push(self):
        self.make_fonts()
        (self.k / "shared-fonts" / "5-font.bfttf").unlink()
        with mock.patch.object(common.BaseBackend, "push", side_effect=AssertionError("pushed")):
            self.assertFalse(self.be.push())
        self.assertIn("6 个", self.ev.reds[-1])


class Commands(KsaBase):
    """The commands the key steps build, caught at _run (nothing runs)."""

    def setUp(self):
        super().setUp()
        self.runs = []
        self.effects = {}   # run name -> what the made-up run does (and its exit code)
        self.upstream = self.tmp / "totk-android"
        self.upstream.mkdir()
        self.keys = self.tmp / "keys"
        write(self.keys / "prod.keys", "")
        be = self.be
        for name, value in (("_run", self.fake_run), ("upstream", lambda: self.upstream), ("_d2r", lambda: True),
                            ("_ensure_base", lambda image: True), ("_seed_tools", lambda: True),
                            ("_py_with", lambda need, why: "PYX")):
            p = mock.patch.object(be, name, side_effect=value)
            p.start()
            self.addCleanup(p.stop)

    def fake_run(self, name, cmd, cwd=None, env=None):
        self.runs.append((name, [str(c) for c in cmd], env))
        effect = self.effects.get(name)
        return (effect(cmd, env) if effect else 0), []

    def test_inspect(self):
        card = write(self.tmp / "games" / f"Kirby [{TITLE}].xci", b"HEAD")
        self.effects["inspect"] = lambda cmd, env: (self.make_inspect(), 0)[1]
        write(self.k / "update" / "exefs" / "stale", b"from a stopped run")
        with mock.patch.dict(os.environ, {"KSA_XLATE": "elsewhere"}):
            self.assertTrue(self.be._inspect(card, self.keys))
        name, cmd, env = self.runs[0]
        self.assertEqual(cmd, ["PYX", "-B", "native-harmonyos/ksa/inspect_xci_ksa.py", str(card), "--keys",
                               str(self.keys / "prod.keys"), "--out", "prepared/ksa", "--reference", str(self.upstream)])
        self.assertFalse((self.k / "update" / "exefs" / "stale").exists(), "an earlier run's ExeFS goes first")
        self.assertNotIn("KSA_XLATE", env)

    def test_inspect_needs_the_update(self):
        card = write(self.tmp / "games" / "Kirby.xci", b"HEAD")
        self.assertFalse(self.be._inspect(card, self.keys))
        self.assertIn("4.0.0", self.ev.reds[-1])

    def test_check_modules_drops_another_cards_files(self):
        self.make_inspect()
        write(self.k / "update" / "exefs" / "main", b"NSO0" + bytes(100))
        self.assertFalse(self.be._check_modules())
        self.assertFalse((self.k / "update").exists())
        self.assertFalse((self.k / "control.json").exists())

    def test_merge_command(self):
        cmd = self.be.merge_command(self.tmp / "stage", self.keys, {"PIP_INDEX_URL": "https://mirror/simple"})
        self.assertEqual(cmd[:3], ["docker", "run", "--rm"])
        vols = [cmd[i + 1] for i, c in enumerate(cmd) if c == "-v"]
        dp = common.docker_path
        self.assertEqual(vols, [f"{dp(self.upstream)}:/android:ro", f"{dp(self.keys)}:/keys:ro", f"{dp(self.tmp / 'stage')}:/base:ro",
                                f"{dp(self.k)}:/work", f"{MERGE_VENV}:/venv", f"{MERGE_XCI}:/xci", f"{dp(self.root)}:/repo:ro"])
        self.assertIn("PIP_INDEX_URL=https://mirror/simple", cmd)
        i = cmd.index("python:3.14")
        self.assertEqual(cmd[i + 1:i + 3], ["sh", "-c"])
        self.assertIn("/repo/native-harmonyos/ksa/merge_ksa.sh", cmd[i + 3])
        self.assertIn("tr -d '\\r'", cmd[i + 3], "an LF copy")

    def card_alone(self):
        return write(self.tmp / "games" / "alone" / f"Kirby [{TITLE}].xci", b"HEAD")

    def test_merge_runs_once_and_tidies_up(self):
        card = self.card_alone()
        self.effects["merge"] = lambda cmd, env: (self.make_romfs(), 0)[1]
        with mock.patch.object(ksa_v327680.mirrors, "pip_env", lambda say=None: {}), \
                mock.patch.object(ksa_v327680.proc, "run") as run:
            self.assertTrue(self.be._merge(card, self.keys))
        self.assertEqual([n for n, _, _ in self.runs], ["merge"])
        cmd = self.runs[0][1]
        self.assertIn(f"{common.docker_path(card.parent)}:/base:ro", cmd, "the card's own folder holds no other card")
        run.assert_called_once()
        self.assertEqual(run.call_args[0][0], ["docker", "volume", "rm", "-f", MERGE_XCI])

    def test_merge_tries_pypi_after_failed_downloads(self):
        card = self.card_alone()
        self.effects["merge"] = lambda cmd, env: 1
        self.effects["merge-2"] = lambda cmd, env: (self.make_romfs(), 0)[1]
        with mock.patch.object(ksa_v327680.mirrors, "pip_env", lambda say=None: {"PIP_INDEX_URL": "https://m/simple"}), \
                mock.patch.object(ksa_v327680.proc, "run") as run:
            self.assertTrue(self.be._merge(card, self.keys))
        self.assertEqual([n for n, _, _ in self.runs], ["merge", "merge-2"])
        self.assertEqual([c[0][0] for c in run.call_args_list], [["docker", "volume", "rm", "-f", MERGE_VENV],
                                                                 ["docker", "volume", "rm", "-f", MERGE_XCI]])
        self.assertIn("PIP_INDEX_URL=https://m/simple", self.runs[0][1])
        self.assertFalse(any(c.startswith("PIP_INDEX_URL") for c in self.runs[1][1]))

    def test_merge_failure_after_the_downloads_is_not_tried_again(self):
        card = self.card_alone()
        write(self.k / "src" / "hactool" / "hactool")
        self.effects["merge"] = lambda cmd, env: 1
        with mock.patch.object(ksa_v327680.mirrors, "pip_env", lambda say=None: {"PIP_INDEX_URL": "https://m/simple"}), \
                mock.patch.object(ksa_v327680.proc, "run") as run:
            self.assertFalse(self.be._merge(card, self.keys))
        self.assertEqual([n for n, _, _ in self.runs], ["merge"])
        # a Python environment pip may have left half made goes (merge_ksa.sh would take it as it is next time), and so
        # does the card's copy (reused whenever its size matches: a bad copy would fail every later build)
        self.assertEqual([c[0][0] for c in run.call_args_list], [["docker", "volume", "rm", "-f", MERGE_VENV],
                                                                 ["docker", "volume", "rm", "-f", MERGE_XCI]])

    def test_merge_drops_a_romfs_of_another_image(self):
        card = self.card_alone()
        self.make_romfs(sha256="0" * 64)
        self.effects["merge"] = lambda cmd, env: (self.assertFalse((self.k / "romfs").exists()), self.make_romfs(), 0)[2]
        with mock.patch.object(ksa_v327680.mirrors, "pip_env", lambda say=None: {}), mock.patch.object(ksa_v327680.proc, "run"):
            self.assertTrue(self.be._merge(card, self.keys))

    def test_rewrite_skips_equiv_and_never_records(self):
        self.assertTrue(self.be._rewrite())
        name, cmd, _ = self.runs[0]
        self.assertEqual(name, "rewrite")
        i = cmd.index(za_202.D2R)
        self.assertEqual(cmd[i + 1:], ["python3", "/repo/native-harmonyos/ksa/rewrite_ksa.py", "--exefs",
                                       "/repo/prepared/ksa/update/exefs", "--out", "/repo/prepared/ksa/rewrite", "--skip-equiv"])
        self.assertNotIn("--record", cmd)

    def test_guest(self):
        with mock.patch.dict(os.environ, {"TOTK_SHARED_FONTS": "elsewhere", "KSA_SEED_BUILD": "elsewhere"}):
            self.assertTrue(self.be._guest())
        name, cmd, env = self.runs[0]
        self.assertEqual(cmd, [config.python(), "-I", "native-harmonyos/prepare_guest.py", "ksa327680"])
        self.assertEqual(env["TOTK_SHARED_FONTS"], str(self.k / "shared-fonts"))
        self.assertEqual(env["TOTK_D2R_IMAGE"], za_202.D2R)
        self.assertNotIn("KSA_SEED_BUILD", env)

    def test_seed(self):
        nx = self.tmp / "nxnative"
        for f in ("shader_map.tsv", "shader_facts.tsv"):
            write(nx / "dm/games" / TITLE / f)
        tracked = self.root / "native-harmonyos/ksa/ksa327680-variants.tsv"
        before = tracked.read_bytes()
        write(self.k / "seed-build" / "variants.json", self.variants_json())   # an earlier run's: removed first

        def seed(cmd, env):
            self.assertFalse((self.k / "seed-build" / "variants.json").exists())
            self.assertEqual(Path(env["KSA_VARIANTS"]).read_bytes(), before, "a fresh copy of the tracked list")
            write(Path(env["KSA_VARIANTS"]), "# rewritten by --all\n")   # --all's G-buffer pass writes the list it is given
            self.make_seed()
            return 0
        self.effects["seed"] = seed
        with mock.patch.dict(os.environ, {"NXNATIVE": str(nx), "KSA_YIELD_FILE": "flag", "KSA_DEPTH_MINUS_W": "0"}):
            self.assertTrue(self.be._seed())
        name, cmd, env = self.runs[0]
        self.assertEqual(cmd, ["PYX", "-B", "native-harmonyos/ksa/ksa_seed.py", "--all", "--clean"])
        s = self.k / "seed-build"
        self.assertEqual({k: v for k, v in env.items() if k.startswith("KSA_")},
                         {"KSA_SEED_BUILD": str(s), "KSA_ROMFS": str(self.k / "romfs"), "KSA_MAIN": str(self.k / "update/exefs/main"),
                          "KSA_XLATE": str(self.root / "artifacts/xlate-ohos/totk_xlate"),
                          "KSA_SPIRV_CROSS": str(s / "spirv-cross/spirv-cross"), "KSA_VARIANTS": str(s / "ksa327680-variants.tsv"),
                          "KSA_SEED_VOLUME": SEED_VOLUME})
        self.assertEqual(env["NXNATIVE"], str(nx))
        self.assertEqual(tracked.read_bytes(), before, "the tracked variants list stays as it is")

    def test_seed_fails_on_missing_variants(self):
        nx = self.tmp / "nxnative"
        for f in ("shader_map.tsv", "shader_facts.tsv"):
            write(nx / "dm/games" / TITLE / f)
        self.effects["seed"] = lambda cmd, env: (self.make_seed(missing=["aa-3f38062d0133"]), 0)[1]   # --all exits 0
        with mock.patch.dict(os.environ, {"NXNATIVE": str(nx)}):
            self.assertFalse(self.be._seed())
        self.assertIn("变体没有补齐", self.ev.reds[-1])

    def test_seed_needs_nxnative(self):
        with mock.patch.dict(os.environ, {"NXNATIVE": ""}), mock.patch.object(config, "REPO", self.tmp / "repo"):
            self.assertFalse(self.be._seed())
        self.assertEqual(self.runs, [])
        self.assertIn("nxnative", self.ev.reds[-1])

    def za_backend(self, same=True):
        za = self.tmp / "backends" / "LZA"
        self.others["za_202"] = za
        for rel in ksa_v327680.XLATE_SOURCES:
            text = f"# {rel}\n"
            write(self.root / rel, text)
            write(za / rel, (text if same else text + "# another\n").replace("\n", "\r\n"))   # line ends do not count
        self.make_xlate(za)
        return za

    def test_xlate_from_the_za_backend(self):
        self.za_backend()
        with mock.patch.object(za_202.Backend, "_xlate", side_effect=AssertionError("built")):
            self.assertTrue(self.be._xlate())
        self.assertTrue(self.be._done()["xlate"])

    def test_xlate_built_when_the_sources_differ(self):
        self.za_backend(same=False)
        with mock.patch.object(za_202.Backend, "_xlate", return_value=True) as build:
            self.assertTrue(self.be._xlate())
        build.assert_called_once()
        self.assertFalse(self.be.xlate.exists())

    def test_spirv_cross_from_another_backend(self):
        oot = self.tmp / "backends" / "OOT"
        self.others["oot_v131072"] = oot
        write(oot / "prepared/oot/seed-build/spirv-cross/spirv-cross", b"SC")
        self.assertTrue(self.be._spirv_cross_bin())
        self.assertEqual(self.be.spirv_cross.read_bytes(), b"SC")
        self.assertEqual(self.runs, [])

    def test_spirv_cross_built(self):
        self.assertTrue(self.be._spirv_cross_bin())
        name, cmd, _ = self.runs[0]
        self.assertEqual(name, "spirv-cross")
        self.assertIn("SC=/repo/prepared/ksa/seed-build/spirv-cross", cmd[-1])
        self.assertIn(za_202.SPIRV_CROSS, cmd[-1])

    def test_libs(self):
        self.assertTrue(self.be.libs())
        self.assertEqual(self.runs[0][1], [config.python(), "-I", "native-harmonyos/build_ohos.py", "--gpu", "vk", "--version",
                                           "ksa327680", "--guest", "prepared/ksa/embed"])


class Fonts(KsaBase):
    """Without keys here: fonts.firmware_folders would look through the folders around them."""

    def test_this_card_alone_has_no_fonts(self):
        card = Item(self.tmp / f"Kirby [{TITLE}].xci", "xci", [(TITLE, "v0", "base")])
        with mock.patch.object(Backend, "_fonts", side_effect=AssertionError("read")):
            self.assertFalse(self.be._fonts_step(None, [card]))
        self.assertIn("系统字体", self.ev.reds[-1])

    def test_another_card_has_them(self):
        card = Item(self.tmp / f"Kirby [{TITLE}].xci", "xci", [(TITLE, "v0", "base")])
        other = Item(self.tmp / "Other [0100F2C0115B6000].xci", "xci", [("0100F2C0115B6000", "v0", "base")])
        with mock.patch.object(Backend, "_fonts", return_value=True) as read:
            self.assertTrue(self.be._fonts_step(None, [card, other]))
        read.assert_called_once_with(None, [card, other])

    def test_a_firmware_named_in_the_settings(self):
        (self.tmp / "fw").mkdir()
        with mock.patch.object(config, "local", lambda: {"firmware": str(self.tmp / "fw")}), \
                mock.patch.object(Backend, "_fonts", return_value=True):
            self.assertTrue(self.be._fonts_step(None, []))

    def test_the_fonts_another_game_made(self):
        with mock.patch.object(fonts, "ready", lambda: self.tmp / "work" / "shared-fonts"), \
                mock.patch.object(Backend, "_fonts", return_value=True):
            self.assertTrue(self.be._fonts_step(None, []))


class Staging(KsaBase):
    def test_the_cards_own_folder_when_alone(self):
        card = write(self.tmp / "games" / "a" / "Kirby.xci", b"HEAD")
        write(self.tmp / "games" / "a" / "notes.txt")
        self.assertEqual(self.be._stage(card), card.parent)

    def test_a_link_when_another_card_is_there(self):
        card = write(self.tmp / "games" / "b" / "Kirby.XCI", b"HEAD")
        write(self.tmp / "games" / "b" / "Other.xci", b"HEAD")
        d = self.be._stage(card)
        self.assertEqual(d, self.k.parent / "nx2h-stage" / "card")
        self.assertEqual([p.name for p in d.iterdir()], ["Kirby.xci"], "named as merge_ksa.sh's *.xci finds it")
        self.assertTrue(os.path.samefile(d / "Kirby.xci", card))
        self.be._unstage(card)
        self.assertFalse(d.exists())
        self.assertTrue(card.is_file())


class ScriptsOfTheBackend(unittest.TestCase):
    """The backend's own scripts as NX2 adapted them (backends/KSA): read, never run."""
    NH = REPO / "backends" / "KSA" / "native-harmonyos"

    def test_prepare_guest_does_what_prepare_guest_sh_did_for_kirby(self):
        saved_path, saved = list(sys.path), {m: sys.modules.get(m) for m in ("ohos_env", "upstream")}
        dont = sys.dont_write_bytecode
        sys.dont_write_bytecode = True   # nothing written into the backend
        try:
            spec = importlib.util.spec_from_file_location("ksa_prepare_guest", self.NH / "prepare_guest.py")
            pg = importlib.util.module_from_spec(spec)
            with mock.patch.dict(os.environ, {"TOTK_D2R_IMAGE": "", "TOTK_SHARED_FONTS": ""}):
                spec.loader.exec_module(pg)
                docker, embed, gamedata = pg.commands("ksa327680")
        finally:
            sys.dont_write_bytecode = dont
            sys.path[:] = saved_path
            for m, mod in saved.items():
                if mod is None:
                    sys.modules.pop(m, None)
                else:
                    sys.modules[m] = mod
        script = docker[-1]
        self.assertEqual(docker[-4:-1], ["nativegames-tools:1", "sh", "-c"])
        self.assertIn("-DTOTK_GAME_KSA=1 -DTOTK_OHOS_EXPORT=1 -I/tmp/rt", script)
        self.assertIn("/tmp/rt/game_patches_ksa.c", script)
        self.assertIn("env TOTK_EXPORT_KSA=1 /tmp/b/export_text $P/prepared/ksa/rewrite/rewritten $V/x0 > /tmp/b/export.log", script)
        self.assertNotIn("| tail", script, "the export's own status decides")
        self.assertIn("python3 -B $P/native-harmonyos/ksa/prepare_runtime_ksa.py --rewritten $P/prepared/ksa/rewrite/rewritten "
                      "--report $P/prepared/ksa/rewrite/rewritten/phase12-validation.json --out $V/game-data "
                      "--exefs $P/prepared/ksa/update/exefs", script)
        self.assertEqual(embed[1:], ["-I", "native-harmonyos/gen_embed_ohos.py", "prepared/ksa/rewrite/rewritten", "prepared/ksa/x0",
                                     "prepared/ksa/embed", "ksa327680"])
        self.assertEqual(gamedata[1:], ["-I", "native-harmonyos/game_data_ohos.py", "prepared/ksa/romfs", "prepared/ksa/shared-fonts",
                                        "prepared/ksa/game-data"])

    def test_the_seed_and_the_rewrite_take_nx2s_options(self):
        seed = (self.NH / "ksa" / "ksa_seed.py").read_text(encoding="utf-8")
        self.assertIn("os.environ['KSA_VARIANTS']", seed)
        self.assertIn("os.environ.get('NXNATIVE') or PORT.parent / 'nxnative'", seed)
        rewrite = (self.NH / "ksa" / "rewrite_ksa.py").read_text(encoding="utf-8")
        self.assertIn("'--skip-equiv'", rewrite)
        self.assertIn("not with --record", rewrite)
        tables = (self.NH / "ksa" / "prepare_runtime_ksa.py").read_text(encoding="utf-8")
        self.assertIn("'recorded-image'", tables)


if __name__ == "__main__":
    unittest.main()
