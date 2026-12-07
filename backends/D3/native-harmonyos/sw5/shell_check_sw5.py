"""The app shell against docs/DESIGN-SW5.md section 9 (P4's offline check "外壳按第 9 节逐项比对包名、目录、种子目录、语言选项"),
read from the files, not run: the bundle name in every place that carries one, the data and seed folders against the
runtime's (ohos/totk_napi.c, the TOTK_GAME_SW5 arm), the display name, the settings the game hides or narrows (S20:
render_res, aspect, bc_etc's 关, bc_half; SGSR by default and no 鸿蒙空域超分; S13: 繁體中文 and 日本語 only, 繁體中文 by
default), the controls (standard pad, swipe camera; S26: no on-screen key over another key or a stick in either layout,
at several game-area sizes, by components/Controls/PhoneControls.ets's own sizes and placement), the presets' values
against their options, the default icon of build_hap.ps1, and pages/Game.ets's first-start rewrite (TotkSettings.envDiff,
also run under DevEco's node on cases when node is found).

    python -B native-harmonyos/sw5/shell_check_sw5.py              the project's files; exit 0 when every item passes
    python -B native-harmonyos/sw5/shell_check_sw5.py --selftest   reverse controls: each mutation of the files' text must
                                                                   fail its own item (and the unmutated text must pass)

Every reading fails closed: a value the patterns cannot find fails its item instead of being skipped."""
from __future__ import annotations

import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
FILES = {
    "app": "AppScope/app.json5",
    "app_strings": "AppScope/resources/base/element/string.json",
    "entry_strings": "entry/src/main/resources/base/element/string.json",
    "profile": "entry/src/main/ets/common/GameProfile.ets",
    "model": "entry/src/main/ets/components/Settings/SettingsModel.ets",
    "game": "entry/src/main/ets/pages/Game.ets",
    "crash": "entry/src/main/ets/diagnostics/CrashDiagnostics.ets",
    "env_ps1": "native-harmonyos/ohos_env.ps1",
    "env_py": "native-harmonyos/ohos_env.py",
    "napi": "native-harmonyos/ohos/totk_napi.c",
    "build_hap": "native-harmonyos/build_hap.ps1",
    "controls": "entry/src/main/ets/components/Controls/PhoneControls.ets",
    "std_keys": "entry/src/main/ets/components/Controls/StandardKeys.ets",
}
BUNDLE = "nx2h.u000000.sw5"
TITLE = "战国无双5"


def load(root: Path) -> dict:
    return {k: (root / v).read_text(encoding="utf-8") for k, v in FILES.items()}


def strip_comments(ts: str) -> str:
    """// line comments out of ArkTS (not inside a string: the shell's strings hold no //)."""
    return re.sub(r"(?m)//[^\n]*$", "", ts)


def options(ts: str) -> dict:
    """new SettingOption('key', 'group', 'title', 'default', [new Choice('v', label), ...] ...) -> {key: (group, default, [values])}"""
    out = {}
    for m in re.finditer(r"new SettingOption\('(\w+)',\s*'([^']*)',\s*'([^']*)',\s*'([^']*)',\s*\[(.*?)\]", strip_comments(ts), re.S):
        out[m.group(1)] = (m.group(2), m.group(4), re.findall(r"new Choice\('([^']*)'", m.group(5)))
    return out


def block(ts: str, name: str) -> str:
    m = re.search(r"export const " + name + r"\b[^=]*=\s*\[(.*?)\];", strip_comments(ts), re.S)
    return m.group(1) if m else None


def static(ts: str, name: str):
    m = re.search(r"static readonly " + name + r":\s*[^=]+=\s*(.+?);", strip_comments(ts))
    return m.group(1).strip() if m else None


def napi_arm(c: str) -> str:
    """the TOTK_GAME_SW5 arm of the first #if chain that defines GAME_DIR"""
    m = re.search(r"#elif defined\(TOTK_GAME_SW5\)\n(.*?)#elif", c[c.find('#define GAME_DIR "ksa327680"'):], re.S)
    return m.group(1) if m else ""


def env_diff_js(model: str):
    """TotkSettings.envDiff as JavaScript: the method's body with its type annotations taken out"""
    m = re.search(r"static envDiff\(text: string, lines: string\[\]\): string\[\] \{\n(.*?)\n  \}\n", model, re.S)
    if not m:
        return None
    body = re.sub(r"(const|let) (\w+): [\w\[\]<>]+ =", r"\1 \2 =", m.group(1))
    return "function envDiff(text, lines) {\n" + body + "\n}"


def node_exe():
    for c in (os.environ.get("TOTK_NODE"), shutil.which("node"),
              os.path.join(os.environ.get("TOTK_DEVECO") or r"C:\Program Files\Huawei\DevEco Studio", "tools", "node", "node.exe")):
        if c and os.path.isfile(c):
            return c
    return None


_W = ["# written by the settings page", "TOTK_LANG=zh-Hant", "TOTK_POST_SCALE=sgsr"]
ENV_CASES = [   # (env.txt text, envLines() of the saved settings, the differences expected)
    ("", _W, ["+TOTK_LANG=zh-Hant", "+TOTK_POST_SCALE=sgsr"]),                                   # no lines yet
    ("# written by the settings page\nTOTK_LANG=zh-Hant\nTOTK_POST_SCALE=sgsr\n", _W, []),          # what this build writes
    ("TOTK_POST_SCALE=sgsr\r\n# old\r\n\r\n  TOTK_LANG=zh-Hant  \r\n", _W, []),                     # order, CRLF, spaces, comments aside
    ("TOTK_LANG=ja\nTOTK_POST_SCALE=sgsr\n", ["TOTK_LANG=ja", "TOTK_POST_SCALE=sgsr"], []),         # the user's own choice stays
    ("TOTK_LANG=ko\nTOTK_POST_SCALE=sgsr\n", _W, ["+TOTK_LANG=zh-Hant", "-TOTK_LANG=ko"]),          # a value no longer a choice
    ("TOTK_ASPECT=0\nTOTK_RUMBLE=1\nTOTK_RUMBLE_GAIN=1\n", ["TOTK_RUMBLE=1", "TOTK_RUMBLE_GAIN=1"], ["-TOTK_ASPECT=0"]),   # a key no longer written
    ("TOTK_RUMBLE=1\n", ["TOTK_RUMBLE=1", "TOTK_RUMBLE_GAIN=1"], ["+TOTK_RUMBLE_GAIN=1"]),         # a line not written before
    ("#TOTK_LANG=zh-Hant\n", ["TOTK_LANG=zh-Hant"], ["+TOTK_LANG=zh-Hant"]),                        # a commented-out line is no line
    ("TOTK_LANG_X=zh-Hant\n", ["TOTK_LANG=zh-Hant"], ["+TOTK_LANG=zh-Hant", "-TOTK_LANG_X=zh-Hant"]),
    ("TOTK_APP_WIDTH=2720\n", ["TOTK_APP_WIDTH=2848"], ["+TOTK_APP_WIDTH=2848", "-TOTK_APP_WIDTH=2720"]),   # another screen size
    ("TOTK_LANG=ja\nTOTK_LANG=zh-Hant\n", ["TOTK_LANG=zh-Hant"], ["-TOTK_LANG=ja"]),              # a key twice
]


def run_env_cases(model: str, node: str):
    js = env_diff_js(model)
    if js is None:
        return "TotkSettings.envDiff(text: string, lines: string[]): string[] not found in SettingsModel.ets"
    prog = js + "\nconst cases = " + json.dumps(ENV_CASES) + ";\nconst bad = [];\n" \
        "cases.forEach((c, i) => { const got = envDiff(c[0], c[1]); if (JSON.stringify(got) !== JSON.stringify(c[2])) " \
        "bad.push(i + ': ' + JSON.stringify(got)); });\nconsole.log(JSON.stringify(bad));\n"
    with tempfile.TemporaryDirectory() as d:
        p = Path(d) / "env_cases.js"
        p.write_text(prog, encoding="utf-8")
        r = subprocess.run([node, str(p)], capture_output=True, text=True)
    if r.returncode:
        return "node: " + (r.stderr.strip().splitlines() or ["exit %d" % r.returncode])[-1]
    bad = json.loads(r.stdout.strip() or "null")
    return None if bad == [] else "cases that answered wrong: " + "; ".join(bad or ["no answer"])


# Game-area sizes (vp, landscape; the page's whole screen, pages/Game.ets) the key layout is checked at: the four of the
# 2026-12-04 review (731x338 the phone's game area, then larger), a smaller and a taller phone, and a large one, all
# about 2.1-2.3:1 as phone screens are. Not a 16:9 area (a tablet): at 690x388 the second stick (dualStick, off by
# default) and R3 overlap 2.5 vp in both layouts, Kirby's placement as it was (StandardKeys.ets, PhoneControls.ets).
AREAS = [(731, 338), (800, 370), (900, 400), (1000, 450), (640, 300), (840, 388), (1200, 540)]


def key_specs(blk: str):
    """new KeySpec('label', 'icon', mask, x, y[, factor[, 'tint'[, pill]]]) -> [(label, x, y, factor, pill)]"""
    out = []
    for m in re.finditer(r"new KeySpec\('([^']*)',\s*'[^']*',\s*\d+,\s*([\d.]+),\s*([\d.]+)(?:,\s*([\d.]+))?(?:,\s*'[^']*')?(?:,\s*([\d.]+))?",
                         blk or ""):
        out.append((m.group(1), float(m.group(2)), float(m.group(3)), float(m.group(4) or 1), float(m.group(5) or 0)))
    return out


def layout_overlaps(t: dict):
    """PhoneControls.ets's placement, modelled from its own text (a form the patterns do not know fails closed): every
    key's and stick's frame (ArkUI hit-tests a Button or a Stack by its frame, not by the drawn circle) at every size of
    AREAS, for the standard pad (STANDARD_KEYS, its stick height) and the game's layout (ACTION_KEYS,
    GameProfile.customStickY), with the second stick (dualStick) too. -> (None or what could not be read, [overlaps])"""
    c = strip_comments(t["controls"])
    ks = re.search(r"private keySize\(\): number \{ return Math\.max\(([\d.]+), Math\.min\(([\d.]+), this\.areaHeight \* ([\d.]+)\)\); \}", c)
    ss = re.search(r"private stickSize\(\): number \{ return Math\.max\(([\d.]+), Math\.min\(([\d.]+), this\.areaHeight \* ([\d.]+)\)\); \}", c)
    clamp = {}
    for ax, area in (("x", "areaWidth"), ("y", "areaHeight")):
        m = re.search(r"private %s\(fraction: number, (\w+): number\): number \{\s*return Math\.max\(\1 \* ([\d.]+) \+ ([\d.]+), "
                      r"Math\.min\(this\.%s - \1 \* ([\d.]+) - ([\d.]+),\s*this\.%s \* fraction - \1 / 2\)\);\s*\}" % (ax, area, area), c)
        clamp[ax] = m and tuple(float(m.group(i)) for i in range(2, 6))
    left = re.search(r"TouchStick\(\{ side: 0,[^\n]*\}\)\n\s*\.position\(\{ x: this\.x\(([\d.]+), this\.stickSize\(\)\), "
                     r"y: this\.y\(this\.standard \? ([\d.]+) : GameProfile\.customStickY, this\.stickSize\(\)\) \}\)", c)
    right = re.search(r"TouchStick\(\{ side: 1,[^\n]*\}\)\n\s*\.position\(\{ x: this\.x\(([\d.]+), this\.stickSize\(\)\), "
                      r"y: this\.y\(([\d.]+), this\.stickSize\(\)\) \}\)", c)
    forms = ["buttonWidth: this.keySize() * k.pill",
             ".position({ x: this.x(k.x, this.keySize() * k.pill), y: this.y(k.y, this.keySize() * k.factor) })",
             ".position({ x: this.x(k.x, this.keySize() * k.factor), y: this.y(k.y, this.keySize() * k.factor) })",
             "ForEach(this.standard ? STANDARD_KEYS : ACTION_KEYS,"]
    cy = static(t["profile"], "customStickY")
    std, act = key_specs(block(t["std_keys"], "STANDARD_KEYS")), key_specs(block(t["profile"], "ACTION_KEYS"))
    unread = [n for n, v in (("keySize", ks), ("stickSize", ss), ("x()", clamp["x"]), ("y()", clamp["y"]), ("left stick", left),
                             ("right stick", right), ("customStickY", cy and re.fullmatch(r"[\d.]+", cy)),
                             ("STANDARD_KEYS", std), ("ACTION_KEYS", act)) if not v]
    unread += ["keyButton form " + f for f in forms if f not in c]
    if unread:
        return "not read from the files: " + ", ".join(unread), []

    def size(m, h):
        return max(float(m.group(1)), min(float(m.group(2)), h * float(m.group(3))))

    def pos(ax, frac, extent, area):
        a, b, cc, d = clamp[ax]
        return max(extent * a + b, min(area - extent * cc - d, area * frac - extent / 2))

    bad = []
    for name, keys, stick_y in (("standard", std, float(left.group(2))), ("custom", act, float(cy))):
        for w, h in AREAS:
            k, s = size(ks, h), size(ss, h)
            boxes = []
            for label, fx, fy, factor, pill in keys:
                bw, bh = (k * pill if pill > 0 else k * factor), k * factor
                x, y = pos("x", fx, bw, w), pos("y", fy, bh, h)
                boxes.append((label, x, y, x + bw, y + bh))
            for label, fx, fy in (("left stick", float(left.group(1)), stick_y), ("right stick", float(right.group(1)), float(right.group(2)))):
                x, y = pos("x", fx, s, w), pos("y", fy, s, h)
                boxes.append((label, x, y, x + s, y + s))
            for i in range(len(boxes)):
                for j in range(i + 1, len(boxes)):
                    a, b = boxes[i], boxes[j]
                    ox, oy = min(a[3], b[3]) - max(a[1], b[1]), min(a[4], b[4]) - max(a[2], b[2])
                    if ox > 0 and oy > 0:
                        bad.append("%s %dx%d: %s / %s overlap %.1f x %.1f vp" % (name, w, h, a[0], b[0], ox, oy))
    return None, bad


def check(t: dict, node: str = None) -> list:
    """[(item, ok, detail)]"""
    res = []

    def item(name, ok, detail=""):
        res.append((name, bool(ok), detail))

    m = re.search(r'"bundleName"\s*:\s*"([^"]+)"', t["app"])
    item("S1 app.json5 bundleName", m and m.group(1) == BUNDLE, m.group(1) if m else "not found")
    m = re.search(r"catch \(e\) \{\s*return '([^']+)';", t["crash"])
    item("S2 CrashDiagnostics fallback bundle", m and m.group(1) == BUNDLE, m.group(1) if m else "not found")
    m = re.search(r"else \{ '([^']+)' \}", t["env_ps1"])
    item("S3 ohos_env.ps1 default bundle", m and m.group(1) == BUNDLE, m.group(1) if m else "not found")
    m = re.search(r'BUNDLE = os\.environ\.get\("TOTK_OHOS_BUNDLE"\) or "([^"]+)"', t["env_py"])
    item("S4 ohos_env.py default bundle", m and m.group(1) == BUNDLE, m.group(1) if m else "not found")
    arm = napi_arm(t["napi"])
    gd = re.search(r'#define GAME_DIR "([^"]+)"', arm)
    gdd = re.search(r'#define GAME_DATA_DIR "([^"]+)"', arm)
    gp = re.search(r'#elif defined\(TOTK_GAME_SW5\)\n(?:(?!#elif|#else|#endif).)*?ohos_gameperf_start\(self\.bundleName \? self\.bundleName : "([^"]+)"',
                   t["napi"], re.S)
    gv = re.search(r'#elif defined\(TOTK_GAME_SW5\)\n\s*napi_create_string_utf8\(env, "([^"]+)"', t["napi"])
    item("S5 totk_napi.c SW5: GAME_DIR sw5196608, GAME_DATA_DIR game-sw5, game service bundle",
         gd and gdd and gp and gd.group(1) == "sw5196608" and gdd.group(1) == "game-sw5" and gp.group(1) == BUNDLE,
         f"{gd and gd.group(1)} {gdd and gdd.group(1)} {gp and gp.group(1)}")
    p = t["profile"]
    data_dir, seed, version = static(p, "dataDir"), static(p, "seed"), static(p, "version")
    item("S6 GameProfile.dataDir = the runtime's GAME_DATA_DIR", gdd and data_dir == f"'{gdd.group(1)}'", str(data_dir))
    item("S7 GameProfile.seed = android/shaders/<GAME_DIR>/seed.vkpack", gd and seed == f"'android/shaders/{gd.group(1)}/seed.vkpack'", str(seed))
    item("S8 GameProfile.version = the runtime's gameVersion() 1.03", gv and version == f"'{gv.group(1)}'" and gv.group(1) == "1.03",
         f"{version} / {gv and gv.group(1)}")
    title = static(p, "title")
    item("S9 title 战国无双5", title == f"'{TITLE}'", str(title))
    names = []
    for k in ("app_strings", "entry_strings"):
        for s in json.loads(t[k])["string"]:
            if s["name"] in ("app_name", "EntryAbility_label"):
                names.append(s["value"])
    item("S10 app_name / EntryAbility_label 战国无双5", names and all(n == TITLE for n in names), " | ".join(names))
    item("S11 saveSlot empty", static(p, "saveSlot") == "''", str(static(p, "saveSlot")))
    item("S12 swipe camera, sticks 移动 / 视角", static(p, "swipeLook") == "true" and static(p, "stickLabels") == "['移动', '视角']",
         f"{static(p, 'swipeLook')} {static(p, 'stickLabels')}")
    item("S13 scene rate 60 (S26)", static(p, "sceneFps") == "60", str(static(p, "sceneFps")))
    hidden_b = block(p, "HIDDEN_SETTINGS")
    hidden = set(re.findall(r"'(\w+)'", hidden_b or ""))
    item("S14 hidden: render_res, aspect, bc_half (S20); shown: upscaler, aa, bc_etc, look_speed, rumble, gyro, game_language",
         hidden_b is not None and {"render_res", "aspect", "bc_half"} <= hidden
         and not hidden & {"upscaler", "aa", "bc_etc", "look_speed", "rumble", "gyro", "game_language", "touch_layout"},
         " ".join(sorted(hidden)))
    shell = options(t["model"])
    over = options(block(p, "SETTING_OVERRIDES") or "")
    item("S15 every override is a shell option of the same group",
         over and all(k in shell and shell[k][0] == g for k, (g, _, _) in over.items()),
         " ".join(f"{k}:{g}/{shell.get(k, ('?',))[0]}" for k, (g, _, _) in over.items()))
    eff = {k: over.get(k, v) for k, v in shell.items()}

    def opt(k):
        return eff.get(k, ("?", None, []))

    g, d, ch = opt("upscaler")
    item("S16 超分辨率: default sgsr, no xeg", d == "sgsr" and "sgsr" in ch and "xeg" not in ch, f"{d} {ch}")
    g, d, ch = opt("bc_etc")
    item("S17 BC 贴图转 ETC2: no 关", "off" not in ch and d in ch and d != "off", f"{d} {ch}")
    g, d, ch = opt("game_language")
    item("S18 游戏语言: 繁體中文 and 日本語 only, 繁體中文 default", d == "zh-Hant" and sorted(ch) == ["ja", "zh-Hant"], f"{d} {ch}")
    g, d, ch = opt("fps_cap")
    item("S19 游戏帧率: 60 only", d == "60" and ch == ["60"], f"{d} {ch}")
    g, d, ch = opt("touch_layout")
    item("S20 触屏按键布局: standard pad by default", d == "standard" and "standard" in ch, f"{d} {ch}")
    item("S21 震动 mid, 体感 on (Kirby's shell defaults, C8)", opt("rumble")[1] == "mid" and opt("gyro")[1] == "on",
         f"{opt('rumble')[1]} {opt('gyro')[1]}")
    bad = []
    pre = block(p, "GAME_PRESETS")
    for m in re.finditer(r"new Preset\('([^']*)',\s*'[^']*',\s*\[([^\]]*)\],\s*\[([^\]]*)\]\)", pre or ""):
        keys, vals = re.findall(r"'([^']*)'", m.group(2)), re.findall(r"'([^']*)'", m.group(3))
        if len(keys) != len(vals):
            bad.append(f"{m.group(1)}: {len(keys)} keys, {len(vals)} values")
        for k, v in zip(keys, vals):
            if k in hidden or v not in opt(k)[2]:
                bad.append(f"{m.group(1)}: {k}={v}")
    item("S22 presets: shown options, valid choices", pre is not None and pre.count("new Preset(") >= 1 and not bad, "; ".join(bad))
    item("S23 Game.ets rewrites env.txt by envDiff (whole lines), not by one key or by keys only",
         "TotkSettings.envDiff(" in t["game"] and "indexOf('TOTK_ASPECT=')" not in t["game"] and "missingEnvKeys" not in t["game"], "")
    m = re.search(r"if \(-not \$Icon\) \{ \$Icon = '([^']+)' \}", t["build_hap"])
    item("S24 build_hap.ps1 default icon: the Traditional Chinese control icon",
         m and m.group(1) == r"prepared\sw5\control\icon_TraditionalChinese.dat", m.group(1) if m else "not found")
    if node:
        err = run_env_cases(t["model"], node)
        item("S25 envDiff on %d cases (node)" % len(ENV_CASES), err is None, err or "")
    else:
        item("S25 envDiff on cases (node)", False, "no node: set TOTK_NODE or TOTK_DEVECO")
    err, over = layout_overlaps(t)
    item("S26 on-screen keys: no key over another key or a stick, both layouts, %d game-area sizes" % len(AREAS),
         err is None and not over, err or "; ".join(over[:6]) + (" ... %d in all" % len(over) if len(over) > 6 else ""))
    return res


# reverse controls: (the item that must fail, file, old, new)
MUTATIONS = [
    ("S1", "app", '"nx2h.u000000.sw5"', '"nx2h.u000000.ksa"'),
    ("S2", "crash", "return 'nx2h.u000000.sw5';", "return 'nx2h.u000000.ksa';"),
    ("S3", "env_ps1", "else { 'nx2h.u000000.sw5' }", "else { 'nx2h.u000000.ksa' }"),
    ("S4", "env_py", 'or "nx2h.u000000.sw5"', 'or "nx2h.u000000.ksa"'),
    ("S5", "napi", 'self.bundleName : "nx2h.u000000.sw5"', 'self.bundleName : "nx2h.u000000.ksa"'),
    ("S6", "profile", "dataDir: string = 'game-sw5'", "dataDir: string = 'game-ksa'"),
    ("S7", "profile", "'android/shaders/sw5196608/seed.vkpack'", "'android/shaders/ksa327680/seed.vkpack'"),
    ("S9", "profile", "title: string = '战国无双5'", "title: string = '星之卡比 新星同盟'"),
    ("S10", "entry_strings", '"value": "战国无双5"\n    }\n  ]', '"value": "星之卡比 新星同盟"\n    }\n  ]'),
    ("S11", "profile", "saveSlot: string = ''", "saveSlot: string = 'savedata\\\\.dat'"),
    ("S12", "profile", "swipeLook: boolean = true", "swipeLook: boolean = false"),
    ("S13", "profile", "sceneFps: number = 60", "sceneFps: number = 30"),
    ("S14", "profile", "export const HIDDEN_SETTINGS: string[] = ['render_res', 'aspect', 'bc_half',",
     "export const HIDDEN_SETTINGS: string[] = ['render_res', 'aspect',"),
    ("S16", "profile", "[new Choice('off', '关'), new Choice('fsr', 'FSR'), new Choice('sgsr', 'SGSR')]",
     "[new Choice('off', '关'), new Choice('fsr', 'FSR'), new Choice('sgsr', 'SGSR'), new Choice('xeg', '鸿蒙空域超分')]"),
    ("S17", "profile", "[new Choice('fast', '快'), new Choice('quality', '高质量')]",
     "[new Choice('fast', '快'), new Choice('quality', '高质量'), new Choice('off', '关')]"),
    ("S18", "profile", "[new Choice('zh-Hant', '繁體中文'), new Choice('ja', '日本語')]",
     "[new Choice('zh-Hant', '繁體中文'), new Choice('ja', '日本語'), new Choice('en-US', 'English')]"),
    ("S19", "profile", "new SettingOption('fps_cap', '性能', '游戏帧率', '60', [new Choice('60', '60')],",
     "new SettingOption('fps_cap', '性能', '游戏帧率', '60', [new Choice('30', '30'), new Choice('60', '60')],"),
    ("S20", "profile", "'触屏按键布局', 'standard',", "'触屏按键布局', 'custom',"),
    ("S22", "profile", "['off', '1920', 'fxaa', 'fast']", "['off', '1920', 'fxaa', 'off']"),
    ("S23", "game", "TotkSettings.envDiff(", "TotkSettings.envDiffLines("),
    ("S24", "build_hap", r"{ $Icon = 'prepared\sw5\control\icon_TraditionalChinese.dat' }", r"{ $Icon = 'prepared\ksa\control\icon_SimplifiedChinese.dat' }"),
    ("S25", "model", "if (l.length > 0 && !l.startsWith('#')) have.push(l);", "if (l.length > 0) have.push(l);"),
    ("S25", "model", "if (w.length > 0 && !w.startsWith('#')) want.push(w);", "if (w.length > 0) want.push(w);"),
    ("S25", "model", "const l = raw.trim();", "const l = raw;"),
    ("S25", "model", "if (want.indexOf(h) < 0) diff.push('-' + h);", ""),
    ("S25", "model", "if (have.indexOf(w) < 0) diff.push('+' + w);", "if (have.indexOf(w) < 0 && have.join('\\n').indexOf(w.split('=')[0] + '=') < 0) diff.push('+' + w);"),
    # the review's finding: the game's layout with Kirby's stick height puts 十字键 下 over the stick
    ("S26", "profile", "customStickY: number = 0.79;", "customStickY: number = 0.66;"),
    ("S26", "controls", "this.standard ? 0.79 : GameProfile.customStickY", "this.standard ? 0.66 : GameProfile.customStickY"),
    ("S26", "profile", "new KeySpec('下', 'dpad_down', 32768, 0.13, 0.54, 0.9),", "new KeySpec('下', 'dpad_down', 32768, 0.13, 0.40, 0.9),"),
    ("S26", "std_keys", "new KeySpec('R3', '', 32, 0.70, 0.92, 0.8),", "new KeySpec('R3', '', 32, 0.62, 0.86, 0.8),"),
    ("S26", "controls", "private keySize(): number { return Math.max(42, Math.min(54, this.areaHeight * 0.137)); }",
     "private keySize(): number { return Math.max(42, Math.min(54, this.areaHeight * 0.137 + 1)); }"),
]


def main(argv) -> int:
    node = node_exe()
    texts = load(ROOT)
    if "--selftest" not in argv:
        res = check(texts, node)
        for name, ok, detail in res:
            print(("PASS " if ok else "FAIL ") + name + (f": {detail}" if detail and not ok else ""))
        n = sum(1 for _, ok, _ in res if not ok)
        print(f"shell check: {len(res) - n} of {len(res)} items pass" + (f", {n} fail" if n else ""))
        return 1 if n else 0
    fails = 0
    base = check(texts, node)
    if not all(ok for _, ok, _ in base):
        print("FAIL control 0: the unmutated files do not pass: " + ", ".join(n for n, ok, _ in base if not ok))
        fails += 1
    else:
        print(f"PASS control 0: the unmutated files pass all {len(base)} items")
    for i, (want, f, old, new) in enumerate(MUTATIONS, 1):
        if texts[f].count(old) != 1:
            print(f"FAIL control {i} ({want}): the text to mutate is not in {FILES[f]} exactly once")
            fails += 1
            continue
        t = dict(texts)
        t[f] = texts[f].replace(old, new)
        res = check(t, node)
        failed = [n.split(" ", 1)[0] for n, ok, _ in res if not ok]
        ok = want in failed and all(x == want for x in failed)
        print(("PASS" if ok else "FAIL") + f" control {i}: {FILES[f]} mutated -> fails {', '.join(failed) or 'nothing'} (want {want} only)")
        fails += not ok
    print(f"shell check selftest: {len(MUTATIONS) + 1 - fails} of {len(MUTATIONS) + 1} controls as expected")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
