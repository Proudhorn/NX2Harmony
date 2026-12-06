"""Present intervals from frame recordings (TOTK_OHOS_FRAME_REC, ohos/anative_window_ohos.c frame_rec; boot.ps1 -Rec pulls
<run>/frame-rec.raw): per recording the frame count, p50 / p95 / p99 / longest interval and the intervals over a
threshold. Mario Kart World's mkw/flicker/recgaps.py (7313318) for Samurai Warriors 5: the runs and the threshold are
arguments instead of MKW's folder, and the times come from the recording's own 24-byte frame headers
({"FRM1", index, microseconds since its first frame, width, height}), so no oot/frame_rec.py step is needed; a
frame_rec.py stats table (<label>-stats.tsv: frame, ms, ...) or MKW's frame-rec.raw.tsv is read when there is no .raw.
docs/DESIGN-SW5.md 8.4: a recording's intervals are a record (P5, P6), not a verdict (P7 judges frame rates).

    python -B native-harmonyos/sw5/recgaps.py [--runs DIR] [--over MS] RUN-OR-FILE-OR-PATTERN ...
        RUN: a folder under --runs (default artifacts/runs) or any folder holding a recording; a glob such as 'sw5-p5*'
    python -B native-harmonyos/sw5/recgaps.py --selftest     made-up recordings with known intervals, and reverse controls
"""
from __future__ import annotations

import argparse
import glob
import os
import statistics
import struct
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
MAGIC = 0x314D5246   # "FRM1"


def raw_times_ms(path: Path) -> list:
    """the present time of every whole frame in a frame-rec.raw, in ms (a cut last frame is left out)"""
    out = []
    size = path.stat().st_size
    with open(path, "rb") as f:
        o = 0
        while o + 24 <= size:
            f.seek(o)
            magic, idx, t, w, h = struct.unpack("<IIQII", f.read(24))
            if magic != MAGIC:
                raise ValueError(f"{path}: no frame header at byte {o}")
            n = 24 + w * h * 3
            if o + n > size:
                break
            out.append(t / 1000.0)
            o += n
    return out


def tsv_times_ms(path: Path) -> list:
    """the ms column (the second) of a frame_rec.py stats table or MKW's frame-rec.raw.tsv, after its header"""
    lines = path.read_text(encoding="utf-8").splitlines()
    return [float(l.split("\t")[1]) for l in lines[1:] if l.strip()]


def recordings(target: str, runs: Path) -> list:
    """the recordings a target names: a file, a folder (its frame-rec.raw, else its stats tables), or a glob of folders
    under runs"""
    p = Path(target)
    cands = [p] if p.exists() else [Path(x) for x in sorted(glob.glob(str(runs / target)))]
    out = []
    for c in cands:
        if c.is_file():
            out.append(c)
        elif c.is_dir():
            raws = sorted(c.glob("*.raw"))
            out += raws if raws else sorted(c.glob("*-stats.tsv")) + sorted(c.glob("frame-rec.raw.tsv"))
    return out


def summary(times: list, over: float) -> dict:
    d = [b - a for a, b in zip(times, times[1:])]
    if not d:
        return {"frames": len(times)}
    s = sorted(d)
    pick = lambda q: s[min(len(s) - 1, int(len(s) * q))]
    return {"frames": len(times), "p50": statistics.median(d), "p95": pick(0.95), "p99": pick(0.99), "max": max(d),
            "over": [(i, round(x, 1)) for i, x in enumerate(d) if x > over], "span_s": (times[-1] - times[0]) / 1000.0}


def line(name: str, r: dict, over: float) -> str:
    if "p50" not in r:
        return f"{name}: {r['frames']} frame(s), no interval"
    fps = (r["frames"] - 1) / r["span_s"] if r["span_s"] > 0 else 0.0
    return (f"{name}: {r['frames']} frames over {r['span_s']:.2f} s ({fps:.1f} fps), interval p50 {r['p50']:.1f} p95 {r['p95']:.1f} "
            f"p99 {r['p99']:.1f} max {r['max']:.1f} ms; {len(r['over'])} over {over:g} ms {r['over'][:10]}")


def write_raw(path: Path, times_ms: list, w: int = 2, h: int = 2, cut_last: bool = False):
    with open(path, "wb") as f:
        for i, t in enumerate(times_ms):
            f.write(struct.pack("<IIQII", MAGIC, i, int(round(t * 1000)), w, h))
            px = bytes(w * h * 3)
            f.write(px[: len(px) // 2] if cut_last and i == len(times_ms) - 1 else px)


def selftest() -> int:
    fails = 0

    def check(ok, what):
        nonlocal fails
        print(("PASS " if ok else "FAIL ") + what)
        fails += not ok

    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        steady = [i * 33.3 for i in range(301)]
        hitch = steady[:150] + [t + 90 for t in steady[150:]]
        (d / "a").mkdir(); write_raw(d / "a" / "frame-rec.raw", steady)
        (d / "b").mkdir(); write_raw(d / "b" / "frame-rec.raw", hitch)
        r = summary(raw_times_ms(d / "a" / "frame-rec.raw"), 70)
        check(r["frames"] == 301 and abs(r["p50"] - 33.3) < 0.01 and not r["over"], "R1 a steady 30 fps raw recording: 301 frames, p50 33.3 ms, none over 70 ms")
        r = summary(raw_times_ms(d / "b" / "frame-rec.raw"), 70)
        check(len(r["over"]) == 1 and r["over"][0][0] == 149 and abs(r["max"] - 123.3) < 0.01, "R2 one 90 ms hitch: interval 149 is the only one over 70 ms (123.3 ms)")
        write_raw(d / "c.raw", steady[:10], cut_last=True)
        check(len(raw_times_ms(d / "c.raw")) == 9, "R3 a recording cut inside its last frame: that frame is left out")
        (d / "e").mkdir()
        (d / "e" / "frame-rec-stats.tsv").write_text("frame\tms\tmean_luma\tnear_white\tflash\n" + "".join(f"{i}\t{t:.1f}\t1\t0\t0\n" for i, t in enumerate(hitch)), encoding="utf-8")
        recs = recordings(str(d / "e"), d)
        check(len(recs) == 1 and len(summary(tsv_times_ms(recs[0]), 70)["over"]) == 1, "R4 a frame_rec.py stats table: the same hitch found")
        recs = recordings("[ab]", d)
        check([p.parent.name for p in recs] == ["a", "b"], "R5 a glob of run folders under --runs")
        bad = d / "bad.raw"; bad.write_bytes(b"\0" * 48)
        try:
            raw_times_ms(bad); ok = False
        except ValueError:
            ok = True
        check(ok, "R6 reverse control: a file without frame headers is refused, not read as zero intervals")
        r = summary([t * 2 for t in raw_times_ms(d / "a" / "frame-rec.raw")], 70)
        check(abs(r["p50"] - 66.6) < 0.01, "R7 reverse control: the same recording at half the rate reads p50 66.6 ms (the intervals are measured, not assumed)")
    print(f"recgaps selftest: {7 - fails} of 7 pass")
    return 1 if fails else 0


def main(argv) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("targets", nargs="*")
    ap.add_argument("--runs", default=os.environ.get("SW5_RUNS") or str(ROOT / "artifacts" / "runs"))
    ap.add_argument("--over", type=float, default=70.0, help="list the intervals longer than this, ms (default 70)")
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args(argv)
    if a.selftest:
        return selftest()
    if not a.targets:
        ap.error("give a run folder, a recording or a pattern")
    found = 0
    for t in a.targets:
        for rec in recordings(t, Path(a.runs)):
            times = raw_times_ms(rec) if rec.suffix == ".raw" else tsv_times_ms(rec)
            print(line(f"{rec.parent.name}/{rec.name}", summary(times, a.over), a.over))
            found += 1
    if not found:
        print("no recording found (frame-rec.raw, *-stats.tsv or frame-rec.raw.tsv)")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
