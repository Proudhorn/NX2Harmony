"""Before a HAP is packed (build_hap.ps1): are the two native libraries in artifacts/harmonyos-native/lib-vk this shell's
game? build_ohos.py writes every --version to the same lib-<gpu> folder, so after a Kirby or Mario Kart World build an
SW5 HAP would carry another game's runtime or modules without a word (review of track p4a, 2026-12-04). Read from the
files, not run:
  libtotk_ohos.so   its data-folder strings "%s/game...\\0" (totk_napi.c GAME_DATA_DIR) and its seed paths
                    "%s/shaders/<GAME_DIR>/seed.vkpack" (GAME_DIR) are exactly the shell's: GameProfile.ets dataDir and
                    seed (shell_check_sw5.py S6, S7 tie those to totk_napi.c's TOTK_GAME_SW5 arm); one of another game's,
                    beside or instead, fails
  libtotk_guest.so  every .mng_<module>_<x0|w|x1> section (gen_embed_ohos.py's guest_images.S) hashes to the SHA-256
                    that <embed>/guest-manifest.json records for it, every module of the manifest is there and no other
                    .mng_ module: the rewritten modules are this game's prepared ones

    python -B native-harmonyos/sw5/hap_lib_check.py [--libs <dir>] [--embed <dir>]   default artifacts/harmonyos-native/lib-vk,
                                                                                    prepared/sw5/embed; exit 0 when both agree
    python -B native-harmonyos/sw5/hap_lib_check.py --selftest   made-up libraries: the right pair passes, each wrong one
                                                                 fails (reverse controls)

Every reading fails closed: a string, section or file that cannot be found fails instead of being skipped."""
from __future__ import annotations

import argparse
import hashlib
import json
import re
import struct
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PROFILE = ROOT / "entry/src/main/ets/common/GameProfile.ets"


def shell_game(profile_text: str):
    """GameProfile.ets -> (dataDir, GAME_DIR of the seed path) or None"""
    d = re.search(r"static readonly dataDir: string = '([^']+)'", profile_text)
    s = re.search(r"static readonly seed: string = 'android/shaders/([^/']+)/seed\.vkpack'", profile_text)
    return (d.group(1), s.group(1)) if d and s else None


def check_ohos(lib: bytes, data_dir: str, game_dir: str) -> list:
    dirs = sorted({m.decode() for m in re.findall(rb"%s/(game[A-Za-z0-9_-]*)\x00", lib)})
    seeds = sorted({m.decode() for m in re.findall(rb"%s/shaders/([A-Za-z0-9_]+)/seed\.vkpack", lib)})
    bad = []
    if dirs != [data_dir]:
        bad.append(f"libtotk_ohos.so data folders {dirs or 'none'}, the shell's is {data_dir}")
    if seeds != [game_dir]:
        bad.append(f"libtotk_ohos.so seed folders {seeds or 'none'}, the shell's is {game_dir}")
    return bad


def elf_sections(b: bytes) -> dict:
    """ELF64 little-endian section headers -> {name: (type, offset, size)}"""
    if len(b) < 64 or b[:4] != b"\x7fELF" or b[4] != 2 or b[5] != 1:
        raise ValueError("not a 64-bit little-endian ELF file")
    shoff, = struct.unpack_from("<Q", b, 0x28)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", b, 0x3A)
    if shentsize != 64 or not shnum or shstrndx >= shnum or shoff + shnum * 64 > len(b):
        raise ValueError("no usable section header table")
    hdr = [struct.unpack_from("<IIQQQQ", b, shoff + i * 64) for i in range(shnum)]
    stro = hdr[shstrndx][4]
    out = {}
    for name, typ, _flags, _addr, off, size in hdr:
        end = b.index(b"\0", stro + name)
        out[b[stro + name:end].decode("ascii", "replace")] = (typ, off, size)
    return out


def check_guest(lib: bytes, manifest: dict) -> list:
    try:
        secs = elf_sections(lib)
    except ValueError as e:
        return [f"libtotk_guest.so: {e}"]
    bad = []
    mods = set()
    for name, (typ, off, size) in secs.items():
        m = re.fullmatch(r"\.mng_(\w+)_(x0|w|x1|tail)", name)
        if not m:
            continue
        mods.add(m.group(1))
        if m.group(2) == "tail":
            continue
        want = manifest.get(m.group(1), {}).get("sha256", {}).get(m.group(2))
        if want is None:
            bad.append(f"libtotk_guest.so {name}: not in guest-manifest.json")
            continue
        if typ == 8 or off + size > len(lib) or hashlib.sha256(lib[off:off + size]).hexdigest() != want:
            bad.append(f"libtotk_guest.so {name}: not the module guest-manifest.json records")
    for mod, rec in manifest.items():
        for part in rec.get("sha256", {}):
            if f".mng_{mod}_{part}" not in secs:
                bad.append(f"libtotk_guest.so has no .mng_{mod}_{part} (guest-manifest.json has it)")
    if not mods:
        bad.append("libtotk_guest.so has no .mng_ sections")
    return bad


def check(libs: Path, embed: Path, profile_text: str) -> list:
    game = shell_game(profile_text)
    if not game:
        return ["GameProfile.ets: dataDir or seed not found"]
    bad = []
    try:
        bad += check_ohos((libs / "libtotk_ohos.so").read_bytes(), *game)
    except OSError as e:
        bad.append(f"libtotk_ohos.so: {e}")
    try:
        manifest = json.loads((embed / "guest-manifest.json").read_text(encoding="utf-8"))
        bad += check_guest((libs / "libtotk_guest.so").read_bytes(), manifest)
    except (OSError, ValueError) as e:
        bad.append(f"libtotk_guest.so / guest-manifest.json: {e}")
    return bad


def make_elf(sections: list) -> bytes:
    """a minimal ELF64 with these (name, type, data) sections and a section-name table, for the self-test"""
    names = b"\0"
    offs = []
    for n, _, _ in sections:
        offs.append(len(names))
        names += n.encode() + b"\0"
    shstr = len(names)
    names += b".shstrtab\0"
    body = bytearray(64)
    places = []
    for _, typ, data in sections:
        places.append((len(body), len(data)))
        body += data if typ != 8 else b""
    stro = len(body)
    body += names
    shoff = len(body)
    hdrs = [struct.pack("<IIQQQQIIQQ", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)]
    for (n, typ, _), (off, size), no in zip(sections, places, offs):
        hdrs.append(struct.pack("<IIQQQQIIQQ", no, typ, 0, 0, off, size, 0, 0, 1, 0))
    hdrs.append(struct.pack("<IIQQQQIIQQ", shstr, 3, 0, 0, stro, len(names), 0, 0, 1, 0))
    body += b"".join(hdrs)
    body[0:16] = b"\x7fELF\x02\x01\x01" + bytes(9)
    struct.pack_into("<Q", body, 0x28, shoff)
    struct.pack_into("<HHH", body, 0x3A, 64, len(hdrs), len(hdrs) - 1)
    return bytes(body)


def selftest() -> int:
    profile = "static readonly dataDir: string = 'game-sw5';\nstatic readonly seed: string = 'android/shaders/sw5196608/seed.vkpack';\n"
    good_ohos = b"\x00junk%s/game-sw5\x00x%s/game-sw5/fonts\x00%s/shaders/sw5196608/seed.vkpack\x00%s/shaders/sw5196608/sb-align.txt\x00"
    ksa_ohos = b"\x00%s/game-ksa\x00%s/game-ksa/fonts\x00%s/shaders/ksa327680/seed.vkpack\x00"
    parts = {("main", "x0"): b"X0" * 50, ("main", "w"): b"W" * 70, ("main", "x1"): b"X1" * 30, ("sdk", "x0"): b"S" * 40,
             ("sdk", "w"): b"s" * 20, ("sdk", "x1"): b"t" * 10}
    manifest = {}
    for (mod, part), data in parts.items():
        manifest.setdefault(mod, {"sha256": {}})["sha256"][part] = hashlib.sha256(data).hexdigest()

    def guest(change=None, drop=None, extra=False):
        secs = [(".text", 1, b"code")]
        for (mod, part), data in parts.items():
            if (mod, part) == drop:
                continue
            if (mod, part) == change:
                data = bytes([data[0] ^ 1]) + data[1:]
            secs.append((f".mng_{mod}_{part}", 1, data))
        secs.append((".mng_main_tail", 8, b"\0" * 16))
        if extra:
            secs.append((".mng_subsdk9_x0", 1, b"Z" * 8))
        return make_elf(secs)

    cases = [   # (name, libtotk_ohos.so, libtotk_guest.so, must pass)
        ("the right pair", good_ohos, guest(), True),
        ("another game's runtime (Kirby's data folder and seed)", ksa_ohos, guest(), False),
        ("both games' strings", good_ohos + ksa_ohos, guest(), False),
        ("no data-folder or seed string", b"\x00nothing here\x00", guest(), False),
        ("the data folder right, the seed another game's", b"%s/game-sw5\x00%s/shaders/ksa327680/seed.vkpack\x00", guest(), False),
        ("one byte of a module changed", good_ohos, guest(change=("main", "w")), False),
        ("a module of the manifest missing", good_ohos, guest(drop=("sdk", "x1")), False),
        ("a module the manifest does not have", good_ohos, guest(extra=True), False),
        ("not an ELF file", good_ohos, b"MZ" + bytes(100), False),
    ]
    fails = 0
    with tempfile.TemporaryDirectory() as d:
        libs, embed = Path(d) / "lib-vk", Path(d) / "embed"
        libs.mkdir()
        embed.mkdir()
        (embed / "guest-manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
        for name, ohos, gst, want in cases:
            (libs / "libtotk_ohos.so").write_bytes(ohos)
            (libs / "libtotk_guest.so").write_bytes(gst)
            bad = check(libs, embed, profile)
            ok = (not bad) == want
            fails += not ok
            print(("PASS" if ok else "FAIL") + f" {name}: {'passes' if not bad else 'fails: ' + '; '.join(bad)}")
        bad = check(libs, embed, "no profile here")
        ok = bool(bad)
        fails += not ok
        print(("PASS" if ok else "FAIL") + f" a GameProfile.ets without dataDir / seed: {'fails' if bad else 'passes'}")
    print(f"hap_lib_check selftest: {len(cases) + 1 - fails} of {len(cases) + 1} as expected")
    return 1 if fails else 0


def main(argv) -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--libs", type=Path, default=ROOT / "artifacts/harmonyos-native/lib-vk")
    ap.add_argument("--embed", type=Path, default=ROOT / "prepared/sw5/embed")
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args(argv)
    if a.selftest:
        return selftest()
    bad = check(a.libs, a.embed, PROFILE.read_text(encoding="utf-8"))
    game = shell_game(PROFILE.read_text(encoding="utf-8"))
    if bad:
        for b in bad:
            print("FAIL " + b)
        print(f"hap_lib_check: {a.libs} is not the native build of this shell's game ({game and game[0]}, {game and game[1]})")
        return 1
    print(f"hap_lib_check: {a.libs} is this shell's game: {game[0]}, {game[1]}; the guest modules are {a.embed / 'guest-manifest.json'}'s")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
