"""Reference for the SW5 BC pack contract (native-harmonyos/overlay/android/gfx/vk_bcpack.h): the slice key hash and the file
layout. Standard library only.
The pure-Python XXH64 is for checks and small tools (about 20 MB/s); a pack builder hashes in its native converter.

  key     (NVN format with sRGB folded to UNORM, w, h, hash) of one slice: ceil(h/4) block rows of ceil(w/4) * bpb bytes
          (bpb 8 for 0x41/0x42/0x45/0x46/0x49/0x4a, else 16); any pitch beyond that is not hashed
  hash    xxh64-tree-64k: XXH64 (seed 0) of each 64 KiB leaf of the packed rows, then XXH64 (seed 0) of the leaf digests
          as little-endian u64
  file    64-byte header | count x 32-byte entries sorted by (hash, w, h, fmt) | 16-aligned payloads (exact staging bytes)

    python -B bcpack_ref.py selftest
    python -B bcpack_ref.py mkcases <dir>     test pack + cases for src/check_pack.c (random bytes, no game data)
"""
import os, random, struct, sys

M = (1 << 64) - 1
P1, P2, P3, P4, P5 = 0x9E3779B185EBCA87, 0xC2B2AE3D27D4EB4F, 0x165667B19E3779F9, 0x85EBCA77C2B2AE63, 0x27D4EB2F165667C5
LEAF = 64 << 10


def _rotl(x, r): return ((x << r) | (x >> (64 - r))) & M
def _round(acc, v): return (_rotl((acc + v * P2) & M, 31) * P1) & M
def _merge(acc, v): return ((acc ^ _round(0, v)) * P1 + P4) & M


def xxh64(data, seed=0):
    n, p = len(data), 0
    if n >= 32:
        v = [(seed + P1 + P2) & M, (seed + P2) & M, seed, (seed - P1) & M]
        while p + 32 <= n:
            w = struct.unpack_from("<4Q", data, p)
            v = [_round(v[i], w[i]) for i in range(4)]
            p += 32
        h = (_rotl(v[0], 1) + _rotl(v[1], 7) + _rotl(v[2], 12) + _rotl(v[3], 18)) & M
        for x in v: h = _merge(h, x)
    else:
        h = (seed + P5) & M
    h = (h + n) & M
    while p + 8 <= n:
        h ^= _round(0, struct.unpack_from("<Q", data, p)[0]); h = (_rotl(h, 27) * P1 + P4) & M; p += 8
    if p + 4 <= n:
        h ^= (struct.unpack_from("<I", data, p)[0] * P1) & M; h = (_rotl(h, 23) * P2 + P3) & M; p += 4
    while p < n:
        h ^= (data[p] * P5) & M; h = (_rotl(h, 11) * P1) & M; p += 1
    h ^= h >> 33; h = (h * P2) & M; h ^= h >> 29; h = (h * P3) & M; h ^= h >> 32
    return h


def canon(f): return f - 4 if 0x45 <= f <= 0x48 else 0x4D if f == 0x4E else f
def bpb(f): return 8 if canon(f) in (0x41, 0x42, 0x49, 0x4A) else 16
ETC_RGB8, ETC_RGBA8, R8, RG8, RGBA8, RGBA16F, E5 = range(7)


def kind(f, etc=True, e5=True):
    """the output kind the phone makes (etc: colour BC -> ETC2; e5: BC6H_UFLOAT -> E5B9G9R9), vk_fmt.c"""
    f = canon(f)
    if etc and f in (0x41, 0x42, 0x43, 0x44, 0x4D): return ETC_RGB8 if f == 0x41 else ETC_RGBA8
    if e5 and f == 0x50: return E5
    return R8 if f in (0x49, 0x4A) else RG8 if f in (0x4B, 0x4C) else RGBA16F if f in (0x4F, 0x50) else RGBA8


def out_bytes(k, w, h):
    blocks, px = ((w + 3) // 4) * ((h + 3) // 4), w * h
    return {ETC_RGB8: blocks * 8, ETC_RGBA8: blocks * 16, R8: px, RG8: px * 2, RGBA8: px * 4, E5: px * 4, RGBA16F: px * 8}[k]


def packed_rows(src, f, w, h, pitch=None):
    """the canonical stream of a slice whose rows sit `pitch` apart in src"""
    rb, rows = ((w + 3) // 4) * bpb(f), (h + 3) // 4
    pitch = pitch or rb
    return b"".join(src[r * pitch:r * pitch + rb] for r in range(rows))


def slice_hash(stream):
    leaves = [xxh64(stream[i:i + LEAF]) for i in range(0, len(stream), LEAF)]
    return xxh64(b"".join(struct.pack("<Q", d) for d in leaves))


HDR = struct.Struct("<8sIIQQQQQII")      # magic, version, config, count, index_off, data_off, file_size, index_xxh, tool, pad
ENT = struct.Struct("<QHHBBHQII")        # hash, w, h, fmt, kind, flags, off, size, raw
CFG_ETC, CFG_E5 = 1, 2


def write_pack(path, items, etc=True, e5=True, quality=0, tool=1):
    """items: iterable of (hash, w, h, fmt, kind, payload); fmt is folded here; equal keys must carry equal payloads"""
    uniq = {}
    for hs, w, h, f, k, pl in items:
        key = (hs, w, h, canon(f))
        if key in uniq:
            if uniq[key][1] != pl: raise ValueError(f"key {key} with two payloads")
            continue
        if len(pl) != out_bytes(k, w, h): raise ValueError(f"key {key}: payload {len(pl)} bytes, kind {k} wants {out_bytes(k, w, h)}")
        uniq[key] = (k, pl)
    keys = sorted(uniq)
    index_off = HDR.size
    off = data_off = (index_off + len(keys) * ENT.size + 15) & ~15
    ents, blobs = [], []
    for key in keys:
        k, pl = uniq[key]
        ents.append(ENT.pack(key[0], key[1], key[2], key[3], k, 0, off, len(pl), len(pl)))
        pad = (-len(pl)) % 16
        blobs.append(pl + b"\0" * pad); off += len(pl) + pad
    index = b"".join(ents)
    config = (CFG_ETC if etc else 0) | (CFG_E5 if e5 else 0) | (quality & 0xFF) << 8 | 1 << 16
    hdr = HDR.pack(b"SW5BCPK1", 1, config, len(keys), index_off, data_off, off, xxh64(index), tool, 0)
    with open(path, "wb") as fo:
        fo.write(hdr); fo.write(index); fo.write(b"\0" * (data_off - index_off - len(index))); fo.write(b"".join(blobs))
    return len(keys)


def selftest():
    # published XXH64 values (seed 0)
    assert xxh64(b"") == 0xEF46DB3751D8E999, hex(xxh64(b""))
    assert xxh64(b"abc") == 0x44BC2CF5AD770999, hex(xxh64(b"abc"))
    r = random.Random(5)
    s = bytes(r.getrandbits(8) for _ in range(3 * LEAF + 77))
    assert slice_hash(s[:100]) == xxh64(struct.pack("<Q", xxh64(s[:100])))
    assert slice_hash(s) == xxh64(b"".join(struct.pack("<Q", xxh64(s[i:i + LEAF])) for i in range(0, len(s), LEAF)))
    print("selftest ok: XXH64 vectors, tree hash")


def mkcases(d):
    """a test pack and the cases src/check_pack.c checks it with: random block bytes (no game data), pitched sources"""
    os.makedirs(d, exist_ok=True)
    r = random.Random(1206)
    shapes = [(0x44, 512, 512), (0x42, 256, 128), (0x45, 64, 64), (0x4B, 128, 128), (0x49, 2, 2), (0x50, 32, 16), (0x4D, 1, 1),
              (0x4C, 300, 200), (0x4F, 8, 8), (0x47, 1024, 64)]
    cases, items = [], []
    for i, (f, w, h) in enumerate(shapes):
        rb, rows = ((w + 3) // 4) * bpb(f), (h + 3) // 4
        pitch = rb + (0 if i % 2 else 64 * (i + 1))   # some pitched, some packed
        src = bytes(r.getrandbits(8) for _ in range(pitch * rows))
        k = kind(f)
        hs = slice_hash(packed_rows(src, f, w, h, pitch))
        pl = bytes(r.getrandbits(8) for _ in range(out_bytes(k, w, h)))
        in_pack = i != 3                                # the BC5 128x128 case is left out: a miss
        if in_pack: items.append((hs, w, h, f, k, pl))
        cases.append((f, w, h, k, pitch, hs, in_pack, src, pl))
    n = write_pack(os.path.join(d, "test.bcpack"), items)
    with open(os.path.join(d, "cases.bin"), "wb") as fo:
        fo.write(struct.pack("<I", len(cases)))
        for f, w, h, k, pitch, hs, inp, src, pl in cases:
            fo.write(struct.pack("<IIIIIQIII", f, w, h, k, pitch, hs, inp, len(src), len(pl))); fo.write(src); fo.write(pl)
    print(f"mkcases: {len(cases)} cases, {n} in the pack -> {d}")


if __name__ == "__main__":
    if len(sys.argv) >= 2 and sys.argv[1] == "selftest": selftest()
    elif len(sys.argv) >= 3 and sys.argv[1] == "mkcases": mkcases(sys.argv[2])
    else: print(__doc__)
