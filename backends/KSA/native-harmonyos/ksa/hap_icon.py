"""The game's own icon in the HAP, for this build only, as NX2Harmony does it (nx2h/backends/common.py hap, _swap_icon,
_restore_icon): the project keeps neutral pictures and never holds a game picture; build_hap.ps1 swaps the icon in
before the build and puts the project's pictures back afterwards. Mario Kart World's mkw/hap_icon.py for Kirby Star
Allies: its own stage folder, and the card's JPEG icon read by content as well (a control-NCA icon_<language>.dat has
no image suffix).

  python -B native-harmonyos/ksa/hap_icon.py swap <icon image>   the icon in place of each picture the app's icons
                                                                  come from (originals kept in prepared/ksa-icon-stage)
  python -B native-harmonyos/ksa/hap_icon.py restore              the project's pictures back (also after a stopped build)

The icon comes from the player's own files: the card's control NCA (ksa/inspect_xci_ksa.py writes
prepared/ksa/control/icon_<language>.dat, 256x256 JPEG), copied to prepared/ksa/icon/<title id>.jpg, which git ignores.
Targets: the media AppScope/app.json5 "icon" and the abilities' "icon" / "startWindowIcon" (entry/src/main/module.json5)
name, plus game_icon (the launcher, loading screen and game menu picture), in every media folder of AppScope and entry;
a layered icon gets the icon as its background and a clear foreground. When NX2Harmony has already swapped them (its
manifest in prepared/nx2h-stage/app_icon) this does nothing, so the two never stack."""
from __future__ import annotations

import json
import re
import shutil
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]   # the project root (native-harmonyos/ksa/hap_icon.py)
KEPT = ROOT / "prepared" / "ksa-icon-stage"
NX2_MANIFEST = ROOT / "prepared" / "nx2h-stage" / "app_icon" / "manifest.json"
IMAGES = (".png", ".jpg", ".jpeg", ".webp", ".svg", ".bmp")


def targets() -> list:
    """[(image file, role)] the app's icons come from; role is background, foreground or full."""
    names = set()
    for f, keys in ((ROOT / "AppScope" / "app.json5", ("icon",)),
                    (ROOT / "entry" / "src" / "main" / "module.json5", ("icon", "startWindowIcon"))):
        try:
            text = f.read_text(encoding="utf-8")
        except OSError:
            continue
        for k in keys:
            names.update(re.findall(rf'"{k}"\s*:\s*"\$media:([^"]+)"', text))
    names.add("game_icon")
    dirs = [d for top in (ROOT / "AppScope" / "resources", ROOT / "entry" / "src" / "main" / "resources")
            if top.is_dir() for d in sorted(top.glob("*/media")) if d.is_dir()]
    out = []
    for d in dirs:
        for n in sorted(names):
            layered = d / f"{n}.json"
            if layered.is_file():
                try:
                    spec = json.loads(layered.read_text(encoding="utf-8")).get("layered-image") or {}
                except ValueError:
                    spec = {}
                for role in ("background", "foreground"):
                    m = re.match(r"\$media:(.+)", str(spec.get(role) or ""))
                    if m:
                        out += [(f, role) for f in d.glob(m.group(1) + ".*") if f.suffix.lower() in IMAGES]
            out += [(f, "full") for f in d.glob(n + ".*") if f.suffix.lower() in IMAGES]
    seen, unique = set(), []
    for f, role in out:
        if f not in seen:
            seen.add(f)
            unique.append((f, role))
    return unique


def restore() -> None:
    manifest = KEPT / "manifest.json"
    if not manifest.is_file():
        return
    m = json.loads(manifest.read_text(encoding="utf-8"))
    for rel in m.get("written", []):
        (ROOT / rel).unlink(missing_ok=True)
    for rel in m.get("moved", []):
        src = KEPT / rel
        if src.is_file():
            (ROOT / rel).unlink(missing_ok=True)
            shutil.move(str(src), str(ROOT / rel))
    manifest.unlink()
    print("hap icon: the project's pictures are back")


def swap(icon: Path) -> int:
    restore()   # a build that was stopped left the icon in
    if NX2_MANIFEST.is_file():
        print("hap icon: NX2Harmony has already put the game's icon in; left as it is")
        return 0
    from PySide6.QtCore import Qt
    from PySide6.QtGui import QImage   # no window needed to convert a picture
    img = QImage(str(icon))
    if img.isNull():   # not told by its suffix (icon_<language>.dat): the card's icons are JPEG (ffd8)
        img = QImage(str(icon), "JPG")
    if img.isNull():
        print(f"hap icon: cannot read {icon}; the HAP keeps the project's pictures")
        return 0
    found = targets()
    if not found:
        print("hap icon: no icon pictures found in the project; the HAP keeps the project's pictures")
        return 0
    big = img.scaled(1024, 1024, Qt.IgnoreAspectRatio, Qt.SmoothTransformation)
    clear = QImage(1024, 1024, QImage.Format_ARGB32)
    clear.fill(Qt.transparent)
    KEPT.mkdir(parents=True, exist_ok=True)
    moved, written = [], []
    try:
        for f, role in found:
            rel = f.relative_to(ROOT)
            dst = KEPT / rel
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.move(str(f), str(dst))
            moved.append(rel.as_posix())
            new = f.with_suffix(".png")
            if not (clear if role == "foreground" else big).save(str(new), "PNG"):
                raise OSError(f"cannot write {new}")
            written.append(new.relative_to(ROOT).as_posix())
    finally:
        (KEPT / "manifest.json").write_text(json.dumps({"moved": moved, "written": written}), encoding="utf-8")
    print(f"hap icon: {icon.name} ({img.width()}x{img.height()}) -> " + ", ".join(written))
    return 0


def main(argv: list) -> int:
    if len(argv) == 3 and argv[1] == "swap":
        return swap(Path(argv[2]))
    if len(argv) == 2 and argv[1] == "restore":
        restore()
        return 0
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
