"""sync_check.py -- is the pack builder's converter still the phone's code? (standard library; bcpack.py runs it before every
build and in the self-test, or: python -B native-harmonyos/sw5/bcpack/sync_check.py [--upstream DIR] [--pin])

  1. every BEGIN/END block of src/phone_glue.c equals the function of the same name in this tree's
     native-harmonyos/overlay/android/gfx/vk_res.c / vk_fmt.c (whitespace-normalised): the phone's BC conversion glue
     (etc_band, e5_half, e5_pack, bc6_to_e5, vk_fmt_bc_etc), copied because the phone's versions are static
  2. the lines of vk_res.c / vk_fmt.c that phone_glue.c's own code assumes (32-row bands, quality 0 by default, the decode
     pitch, BC6H_UFLOAT to E5B9G9R9, BC unpacked when the device has no BC)
  3. the encoder and decoder sources still have the SHA-256 (CR stripped) they had when the libraries were checked
     byte-identical to the phone (SW5 80d51f7, 2026-12-06; xcode/tools/crosscheck.py against the phone's aarch64 objects):
     etcpak, ohos/etc_encode.cpp, and from the Android port checkout (TOTK_UPSTREAM, overlay first) nvn_bcdec.c / .h and
     bcdec.h. A change here means the pack may no longer be the phone's bytes: re-run that cross-check, then --pin.
Exit 0 when all hold."""
import argparse
import hashlib
import re
import sys
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
NH = HERE.parents[1]
REPO = NH.parent
GFX = NH / 'overlay' / 'android' / 'gfx'
TREE_PINNED = {   # path under the repository: sha256 of the content with CR removed
    'native-harmonyos/third_party/etcpak/ProcessRGB.cpp': '590fd7d34ab1764ce3dcab69beed10bb05645a88ce02fccde792cc377cf0057c',
    'native-harmonyos/third_party/etcpak/Tables.cpp': '630b96a4136b483f924e25871ce39c7bbb3eae259942f5ae0c7cd391458fc351',
    'native-harmonyos/third_party/etcpak/Dither.cpp': '3eca6c36ba6543e3a566dc384e94fc62add0e7a31ee480eb0dcab1a03e3029dd',
    'native-harmonyos/third_party/etcpak/ProcessRGB.hpp': 'c291ca8fa1478ff02b5a28645eae6a493a5351bc33416764236a86074568dce2',
    'native-harmonyos/third_party/etcpak/ProcessCommon.hpp': '1be53784d85d2b0e2846e7a1c2ed7c66f46a2523f266316582ca0d92c4ee37d8',
    'native-harmonyos/third_party/etcpak/Tables.hpp': '1d1c28b19a67ae071e0a927a770ee55e24df5c9aba806fef119c003026fe7e18',
    'native-harmonyos/third_party/etcpak/Vector.hpp': '8adbe77c4a33c500395fa2802b2c144128e4704c349c02b914bee3d195ad9d42',
    'native-harmonyos/third_party/etcpak/Math.hpp': '6bffd0fedf9ca1cc621750e94e5e69bd332c76309c0181ce689a708a3ef4ea3b',
    'native-harmonyos/third_party/etcpak/ForceInline.hpp': '7a1b318b27670c71d78d593373802d106fe658d643951ac7836a553537c033ea',
    'native-harmonyos/third_party/etcpak/Dither.hpp': '731f74b3b15fa15ecd9bfc0bd4220a2b1fd3b66152ea200304f7d728a5e171b4',
    'native-harmonyos/ohos/etc_encode.cpp': '8edf34256d51f6b661a32b497ff2c2d7d4f5025619c6cf687ee7d62d649276f0',
}
UPSTREAM_PINNED = {   # path under games/totk of the Android port (a native-harmonyos/overlay/ file of that path wins)
    'third_party/d2r_gfx/gfx/tex/nvn_bcdec.c': '6760286c7d5ff3a38aeceee70155d86945ccdd15811a36e23c2f26fabbdb1d00',
    'third_party/d2r_gfx/gfx/tex/nvn_bcdec.h': 'e83efd39966eeae2d6b34de5b916b25f674bee7d1f5c4b7abd50d47b72e0c5aa',
    'third_party/d2r_gfx/third_party/bcdec/bcdec.h': 'ac03ea22dbe24074dc4152cb6a899e6ea548e84c58496c9b1c09dc68f9174143',
}
NEED = [   # (file, what, a line that must be there)
    ('vk_res.c', 'vk_res.c bc_to_etc: 32-row bands', 'etc_job j = {fmt, kind, blocks, pitch, w, h, pw, 32, out, kind == 0 ? 8 : 16, 0};'),
    ('vk_res.c', 'vk_res.c bc_to_etc: band count', 'unsigned bands = (ph + j.band - 1) / j.band;'),
    ('vk_res.c', 'vk_res.c etc_quality: default 0', 'q = e && *e ? atoi(e) : 0;'),
    ('vk_fmt.c', 'vk_fmt.c bc_unpacked: BC6H_UFLOAT to E5B9G9R9', 'case 0x50: return g_bc6_e5 ? VK_FORMAT_E5B9G9R9_UFLOAT_PACK32 : VK_FORMAT_R16G16B16A16_SFLOAT;'),
    ('vk_fmt.c', 'vk_fmt.c: BC formats 0x41-0x50 unpacked', 'int vk_fmt_bc_unpacked(int f) { return !g_has_bc && f >= 0x41 && f <= 0x50; }'),
]


def func_text(src, name):
    """the definition of `name` (a function or the etc_job typedef) from its first line to its closing brace"""
    if name == 'etc_job':
        m = re.search(r'^typedef struct \{[^\n]*\} etc_job;', src, re.M)
        return m.group(0) if m else None
    m = re.search(r'^[^\n;]*\b%s\([^\n;]*\)\s*\{[^\n]*$' % re.escape(name), src, re.M)
    if not m:
        return None
    depth = 0
    for k in range(m.start(), len(src)):
        if src[k] == '{':
            depth += 1
        elif src[k] == '}':
            depth -= 1
            if depth == 0:
                return src[m.start():k + 1]
    return None


def norm(t):
    return re.sub(r'\s+', ' ', t).strip()


def sha_nocr(p):
    return hashlib.sha256(Path(p).read_bytes().replace(b'\r', b'')).hexdigest()


def upstream_file(up, rel):
    """build_ohos.py's staging rule: the overlay's file when it has one, else the Android port's"""
    o = NH / 'overlay' / rel
    return o if o.is_file() else (Path(up) / rel if up else None)


def check(up, say=print):
    """(number of changes, lines). up: games/totk of the Android port checkout (or a staged tree), or None"""
    bad = 0
    files = {'vk_res.c': (GFX / 'vk_res.c').read_text(encoding='utf-8'), 'vk_fmt.c': (GFX / 'vk_fmt.c').read_text(encoding='utf-8')}
    glue = (HERE / 'src' / 'phone_glue.c').read_text(encoding='utf-8').replace('\r', '')
    n = 0
    for m in re.finditer(r'/\* BEGIN (\S+):(\S+) \*/\n(.*?)/\* END \1:\2 \*/', glue, re.S):
        n += 1
        fname, name, mine = m.group(1), m.group(2), m.group(3)
        theirs = func_text(files[fname].replace('\r', ''), name)
        ok = theirs is not None and norm(theirs) == norm(mine)
        bad += not ok
        say(('same     ' if ok else 'CHANGED  ') + f'{fname} {name}')
    if n < 6:
        bad += 1
        say(f'CHANGED  src/phone_glue.c: {n} BEGIN/END blocks (6 expected)')
    for fname, what, line in NEED:
        ok = line in files[fname]
        bad += not ok
        say(('same     ' if ok else 'CHANGED  ') + what)
    for rel, want in TREE_PINNED.items():
        p = REPO / rel
        ok = p.is_file() and sha_nocr(p) == want
        bad += not ok
        say(('same     ' if ok else 'CHANGED  ') + rel)
    for rel, want in UPSTREAM_PINNED.items():
        p = upstream_file(up, rel)
        ok = p is not None and p.is_file() and sha_nocr(p) == want
        bad += not ok
        say(('same     ' if ok else 'CHANGED  ' if p is not None and p.is_file() else 'MISSING  ') + f'{rel} ({p})')
    say("the converter matches the phone's code" if not bad else
        f'{bad} change(s): the pack may no longer be the phone\'s bytes; re-check (see README.md, "When the phone\'s code changes")')
    return bad


def default_upstream():
    sys.path.insert(0, str(NH))
    try:
        from ohos_env import UPSTREAM   # TOTK_UPSTREAM, local.ohos.ps1 / local.ohos.env, else ../totk-android
    finally:
        sys.path.pop(0)
    for c in (Path(UPSTREAM) / 'games' / 'totk', REPO / 'artifacts' / 'harmonyos-native' / 'src' / 'games' / 'totk'):
        if (c / 'third_party' / 'd2r_gfx').is_dir():
            return c
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--upstream', default='', help='games/totk of the Android port checkout (default: TOTK_UPSTREAM)')
    ap.add_argument('--pin', action='store_true', help='print the current hashes (to refresh the pins after a re-check)')
    a = ap.parse_args()
    up = Path(a.upstream) if a.upstream else default_upstream()
    if a.pin:
        for rel in TREE_PINNED:
            print(f"    '{rel}': '{sha_nocr(REPO / rel)}',")
        for rel in UPSTREAM_PINNED:
            print(f"    '{rel}': '{sha_nocr(upstream_file(up, rel))}',")
        return 0
    return 1 if check(up) else 0


if __name__ == '__main__':
    sys.exit(main())
