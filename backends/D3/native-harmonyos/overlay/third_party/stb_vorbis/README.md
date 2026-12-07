stb_vorbis 1.22 (Sean Barrett, MIT or public domain, your choice: LICENSE, and the same text ends the source file).

Copied unchanged from nxnative (MIT) `dm/third_party/stb_vorbis/` at its commit 028a263, as git stores it (LF line ends):
`stb_vorbis.c` sha256 `fb84b37852e9c46a8479bb06216982262ba0e5cafc79da6a61e5ebb1d6f83a7f`, `LICENSE` sha256
`bebfe904b14301657e4e5d655c811d51fd31b97c455b9cc2d8600d6bac6cff63`. nxnative took it from https://github.com/nothings/stb
at commit 1ee679c and changed one thing (its README: GitHub PR #60; upstream nothings/stb issues #879 and #1594): a type-2
residue interleaves every channel of its submap, so `decode_residue` reads up to n times the submap's channel count values
(not n times 2), and `start_decoder`'s temporary-memory estimate counts every channel for type-2 residues; 5.1 tracks
from libvorbis came out distorted without it.

Use here: Samurai Warriors 5's movie sound (Vorbis in WebM; docs/DESIGN-SW5.md S11, 5.11). `runtime/sw5_movie_be.c`
includes this file (push-data API only: `STB_VORBIS_NO_STDIO`, `STB_VORBIS_NO_PULLDATA_API`,
`STB_VORBIS_NO_INTEGER_CONVERSION`) and feeds each raw packet in as an Ogg page of its own, as nxnative's
`dm/host/hle_movie.c` md_vorbis does. Nothing else compiles it: it is not a unit of build_ohos.py or oot_same.py.
