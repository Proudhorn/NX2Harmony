"""Per-run medians of the runtime's 300-frame lines over a window of frames, one row per run: Mario Kart World's
mkw/flicker/p8sum2.py (7313318; its P8 batches) for Samurai Warriors 5's runs (boot.ps1 / watch.ps1 folders). Read from
<run>/<--log> (default totk-native.log, else MKW's race.log): fps ("frame N: X fps over the last 300"), the walker's CPU
and wall time a frame and its draws ("walker cpu frame"), GPU time ("per frame: recording ..., GPU ... ms"), the
recorder's join / scheduling lines and P8's [rec-p8] / [rec-verify] / [rec-m1] lines when the run has them (MKW's
switches; absent ones print nan), 【红】 lines, and for SW5: the frame-rate block's N changes ("[sw5] 帧率块 N a→b",
docs/DESIGN-SW5.md 8.2) and the last [pso-stats] totals (TOTK_OHOS_PSO_STATS, P6's record). Memory from <run>/mem.csv
(boot.ps1 / watch.ps1: GL peak, MemAvailable low, RssFile peak) and the GPU's MHz from <run>/perfdash-api.json when there.
The window: frames --from..--to with at least --min-draws draws a frame (MKW's race window was 4800-8400 with >= 1500;
SW5's is chosen per phase: P6 picks the battle and its threshold, docs/DESIGN-SW5.md P7). 8.4 item 2: P5 / P6 numbers are
a record, not a verdict.

    python -B native-harmonyos/sw5/p8sum2.py <run dir> ... [--log NAME] [--from F] [--to T] [--min-draws N] [--detail]
    python -B native-harmonyos/sw5/p8sum2.py --selftest      a made-up log with known medians, and reverse controls
"""
from __future__ import annotations

import argparse
import json
import os
import re
import statistics as st
import sys
import tempfile
from pathlib import Path


def med(x):
    return st.median(x) if x else float("nan")


def read_log(d: Path, name: str) -> list:
    for n in (name, "race.log"):
        p = d / n
        if p.is_file():
            return p.read_text(encoding="utf-8", errors="replace").split("\n")
    raise FileNotFoundError(f"no {name} (or race.log) in {d}")


def summ(d: Path, log: str, lo: int, hi: int, min_draws: float) -> dict:
    W, cur, rec_p8, verify, m1 = {}, {}, {}, [], {}
    red = n_changes = 0
    pso = ""
    for l in read_log(d, log):
        if "【红】" in l:
            red += 1
        if "[sw5] 帧率块 N" in l and "→" in l:
            n_changes += 1
        if l.startswith("[pso-stats] frame ") or " [pso-stats] frame " in l:
            m = re.search(r"since launch: (.*?); pipeline cache", l)
            if m:
                pso = m.group(1)
        m = re.search(r"walker cpu frame (\d+): cpu ([\d.]+) ms/frame, wall ([\d.]+) ms/frame, draws ([\d.]+)/frame", l)
        if m:
            W.setdefault(int(m.group(1)), {}).update(cpu=float(m.group(2)), wall=float(m.group(3)), draws=float(m.group(4)))
        m = re.search(r"frame (\d+): ([\d.]+) fps over the last 300", l)
        if m:
            W.setdefault(int(m.group(1)), {})["fps"] = float(m.group(2))
        m = re.search(r"walking publication join ([\d.]+) ms", l)
        if m:
            cur["join"] = float(m.group(1))
        m = re.search(r"recorder background assembly/frame: slots ([\d.]+) worker join ([\d.]+) ms", l)
        if m:
            cur["bgjoin"] = float(m.group(2))
        m = re.search(r"recorder scheduling/frame: jobs ([\d.]+) ready-delay/service ([\d.]+)/([\d.]+) ms.*?waited jobs/draws ([\d.]+)/([\d.]+) max chunk (\d+) waited-job resets ([\d.]+) ms", l)
        if m:
            cur.update(rdel=float(m.group(2)), svc=float(m.group(3)), wdraws=float(m.group(5)), wres=float(m.group(7)))
        m = re.search(r"frame (\d+), per frame: recording ([\d.]+) ms, waiting for the GPU [\d.]+ ms, GPU ([\d.]+) ms", l)
        if m:
            W.setdefault(int(m.group(1)), {}).update(rec=float(m.group(2)), gpu=float(m.group(3)), **cur)
            cur = {}
        m = re.search(r"\[rec-p8\] frame (\d+), per frame: pre-resets ([\d.]+) contexts", l)
        if m:
            rec_p8[int(m.group(1))] = float(m.group(2))
        m = re.search(r"\[rec-verify\] (?:\S+: )?frame (\d+): draws (\d+).*?mismatch(?:es)? (\d+)", l)
        if m:
            verify.append((int(m.group(1)), int(m.group(2)), int(m.group(3)), l.split("[rec-verify]")[1][:220]))
        m = re.search(r"\[rec-m1\] frame (\d+), (.*)", l)
        if m:
            m1.setdefault(re.sub(r"[\d.]+", "#", m.group(2))[:60], []).append((int(m.group(1)), m.group(2)))
    ks = [k for k in W if lo <= k <= hi and W[k].get("draws", 0) >= min_draws and "fps" in W[k]]
    g = lambda f: [W[k][f] for k in ks if f in W[k]]
    us = [W[k]["cpu"] * 1000 / W[k]["draws"] for k in ks if "cpu" in W[k] and W[k]["draws"]]
    r = {"n": len(ks), "fps": med(g("fps")), "wcpu": med(g("cpu")), "usd": med(us), "wwall": med(g("wall")), "rec": med(g("rec")),
         "join": med(g("join")), "bgj": med(g("bgjoin")), "rdel": med(g("rdel")), "svc": med(g("svc")), "wdrw": med(g("wdraws")),
         "wres": med(g("wres")), "gpu": med(g("gpu")), "red": red, "n_changes": n_changes, "pso": pso,
         "p8_pre": med([v for k, v in rec_p8.items() if lo <= k <= hi]), "verify_lines": len(verify),
         "verify_mm": sum(x[2] for x in verify), "verify": verify, "m1": m1, "mem": "", "gpu_mhz": ""}
    mem = d / "mem.csv"
    if mem.is_file():
        rows = [x.split(",") for x in mem.read_text(encoding="utf-8-sig").splitlines() if x.strip()]
        if len(rows) > 1:
            h = rows[0]
            col = lambda name: [int(x[h.index(name)]) for x in rows[1:] if name in h and len(x) == len(h) and re.fullmatch(r"-?\d+", x[h.index(name)]) and int(x[h.index(name)]) >= 0]
            gl, av, rf = col("gl_kb"), col("avail_kb"), col("rss_file_kb")
            r["mem"] = "GLmax %s avmin %s RssFile max %s" % tuple("%.2f GiB" % (f(v) / 1048576) if v else "-" for f, v in ((max, gl), (min, av), (max, rf)))
    p = d / "perfdash-api.json"
    if p.is_file():
        s = json.loads(p.read_text(encoding="utf-8-sig"))["samples"][-90:]
        gg = [int(x["gpu_mhz"] or 0) for x in s if (x.get("gpu_load") or 0) > 30]
        r["gpu_mhz"] = "gpu %d MHz" % med(gg) if gg else ""
    return r


HEAD = ("n", "fps", "wcpu", "usd", "wwall", "rec", "join", "bgj", "rdel", "svc", "wdrw", "wres", "gpu")


def row(name: str, r: dict) -> list:
    out = ["%-14s %3d " % (name[:14], r["n"]) + " ".join("%6.2f" % r[k] for k in HEAD[1:]) + ("  " + r["mem"] if r["mem"] else "") + ("  " + r["gpu_mhz"] if r["gpu_mhz"] else "")]
    out.append("   red %d, frame-rate block N changes %d, verify lines %d mismatches %d%s%s" % (
        r["red"], r["n_changes"], r["verify_lines"], r["verify_mm"], "" if r["p8_pre"] != r["p8_pre"] else ", p8 pre-resets %.2f" % r["p8_pre"],
        ", pso-stats since launch: " + r["pso"] if r["pso"] else ""))
    return out


def selftest() -> int:
    fails = 0

    def check(ok, what):
        nonlocal fails
        print(("PASS " if ok else "FAIL ") + what)
        fails += not ok

    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        lines = ["[sw5] 帧率块 N=1（fps 60），第一次出图时读到；强制 N=2 off"]
        for i, f in enumerate(range(300, 3301, 300)):
            draws = 400 if f < 1200 else 2000
            lines += [f"[gfx] frame {f}: {30 + i % 3}.0 fps over the last 300, {draws * 300} draws, 9 passes",
                      f"walker cpu frame {f}: cpu {10 + i}.000 ms/frame, wall {12 + i}.000 ms/frame, draws {draws}.000/frame, cpu 5.000 us/draw, offcpu 1.000 ms/frame",
                      f"frame {f}, per frame: recording {8 + i}.0 ms, waiting for the GPU 1.0 ms, GPU {20 + i}.0 ms, 12.0 submissions; descriptor sets 1 written, 2 reused"]
        lines += ["【红】[mem-guard] MemAvailable 1500 MiB", "[sw5] 帧率块 N 1→2（fps 60→30），第 900 次出图，第 1 次变化",
                  "[pso-stats] frame 3300, last 300 frames: probes ...; since launch: probes 5 hit 7 miss (hit bit 0 of 5 valid), builds 9 (valid 9, hit bit 0), new keys 16 (plain 16, 100%); pipeline cache data 10 KiB at frame 3300; verdict"]
        (d / "r1").mkdir()
        (d / "r1" / "totk-native.log").write_text("\n".join(lines) + "\n", encoding="utf-8")
        (d / "r1" / "mem.csv").write_text("t,gl_kb,graph_kb,rss_anon_kb,rss_file_kb,rss_shmem_kb,avail_kb,line_kb\n2,1048576,1,1,2097152,1,4194304,6000000\n4,2097152,1,1,1048576,1,3145728,6000000\n6,-1,-1,-1,-1,-1,-1,6000000\n", encoding="utf-8")
        r = summ(d / "r1", "totk-native.log", 0, 10 ** 9, 0)
        check(r["n"] == 11 and r["fps"] == 31.0 and r["wcpu"] == 15.0 and r["gpu"] == 25.0 and r["rec"] == 13.0, "P1 all 11 windows: fps 31.0, walker cpu 15.0 ms, GPU 25.0 ms, recording 13.0 ms (medians)")
        r = summ(d / "r1", "totk-native.log", 1200, 3300, 1500)
        check(r["n"] == 8 and r["wcpu"] == 16.5, "P2 the window: frames 1200-3300 with >= 1500 draws: 8 windows, walker cpu 16.5 ms")
        check(r["red"] == 1 and r["n_changes"] == 1 and r["pso"].startswith("probes 5 hit 7 miss"), "P3 red lines 1, frame-rate block changes 1 (the first-present line is not a change), the last pso-stats totals")
        check(r["mem"] == "GLmax 2.00 GiB avmin 3.00 GiB RssFile max 2.00 GiB", "P4 mem.csv by its header: GL peak, MemAvailable low, RssFile peak; -1 rows left out")
        r0 = summ(d / "r1", "totk-native.log", 1200, 3300, 99999)
        check(r0["n"] == 0 and r0["fps"] != r0["fps"], "P5 reverse control: a draw threshold above every window leaves none (nan, not 0)")
        (d / "r2").mkdir()
        try:
            summ(d / "r2", "totk-native.log", 0, 1, 0); ok = False
        except FileNotFoundError:
            ok = True
        check(ok, "P6 reverse control: a run folder without the log is an error, not an empty row")
    print(f"p8sum2 selftest: {6 - fails} of 6 pass")
    return 1 if fails else 0


def main(argv) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("runs", nargs="*")
    ap.add_argument("--log", default="totk-native.log")
    ap.add_argument("--from", dest="lo", type=int, default=0)
    ap.add_argument("--to", dest="hi", type=int, default=10 ** 12)
    ap.add_argument("--min-draws", type=float, default=0.0)
    ap.add_argument("--detail", action="store_true")
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args(argv)
    if a.selftest:
        return selftest()
    if not a.runs:
        ap.error("give one or more run folders")
    print("%-14s %3s " % ("run", "n") + " ".join("%6s" % k for k in HEAD[1:]))
    for run in a.runs:
        r = summ(Path(run), a.log, a.lo, a.hi, a.min_draws)
        print("\n".join(row(os.path.basename(run.rstrip("/\\")), r)))
        if a.detail:
            for x in r["verify"][-3:]:
                print("     verify", x[3])
            for key, rows in r["m1"].items():
                mid = [t for t in rows if a.lo <= t[0] <= a.hi]
                if mid:
                    print("     m1", mid[len(mid) // 2][0], mid[len(mid) // 2][1][:400])
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
