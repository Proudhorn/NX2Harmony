"""Samurai Warriors 5's probes Q1-Q5 (docs/DESIGN-SW5.md section 10 P4; ohos/sw5_probe*.inc): read one results folder and
say what each probe answered, as the design asks it (Q1: section 8.4 item 1; Q2: section 8.2, KIDS' 1 ms sleeps; Q3:
section 8.1, the resident-set limit and the seed's RssFile; Q4: the ETC2 transcode rate for O6; Q5: whether the host's own
present path makes a steady 30 fps producer run slower).

    python native-harmonyos/sw5/probe_sum_sw5.py <results folder> [--json-only]

The folder holds what native-harmonyos/sw5/probe_sw5.ps1 pulled back (or what tests/host/run_sw5_probe.py made on
lavapipe): q1a.json, q1b.json, q2.json, q3.json with q3a.json, q3b.json, q3c.json and their -progress files (only some of
them when the system killed the process in Q3: the summary says in which part from which files are there, and takes the
hidebug limit from the log line when q3b.json is missing), q4.json, q5.json (q5-D.json too when Q5 ran twice), the
launches' status-*.txt, totk-native-*.log, hilog-*.txt and any *.tmp a killed process left. A missing file is reported as
missing, not guessed. Writes summary.json (every verdict and the numbers behind it) and summary.md (the same in Chinese,
for docs/review/track-p4b.md and section 8 of the design) into the folder and prints summary.md. Exit status 0 when every
file that is there could be read; 1 otherwise (a missing probe is not an error by itself, see "missing")."""
import json, math, re, sys
from pathlib import Path

FAST = 0.5   # "fast": a median under half of the cold build's in the same process
HEADER_ONLY = 32   # VkPipelineCacheHeaderVersionOne: cache data of this size or less holds no pipeline
HIDEBUG_LINE = re.compile(r"q3b: app memory limit \(hidebug\): resident set (\d+) MiB, virtual (\d+) MiB")   # ohos/sw5_probe.inc q3b
Q5_LOGS = ("totk-native-D*.log", "totk-native-q5*.log")   # probe_sw5.ps1 names a launch's log by its tag (D, D2)


def load(folder, name):
    p = folder / name
    if not p.exists():
        return None, None
    try:
        return json.loads(p.read_text(encoding="utf-8")), None
    except Exception as e:   # noqa: BLE001 - reported, not raised
        return None, f"{name}: {e}"


def med(run):
    return (run or {}).get("create_ms", {}).get("p50")


def ratio(a, b):
    return a / b if a is not None and b else None


def fmt(v, nd=2):
    if v is None:
        return "—"
    if isinstance(v, float):
        if math.isnan(v):
            return "—"
        return f"{v:.{nd}f}"
    return str(v)


def q1(folder, out, md, errors):
    a, ea = load(folder, "q1a.json"); b, eb = load(folder, "q1b.json")
    errors += [e for e in (ea, eb) if e]
    res = {"present": bool(a), "phase_b": bool(b)}
    out["q1"] = res
    md.append("## Q1 管线缓存\n")
    if not a:
        md.append("没有 q1a.json（没跑或没写完）。\n"); return
    if a.get("error"):
        res["error"] = a["error"]; md.append(f"阶段 a 出错：`{a['error']}`。\n")
    vk = a.get("vulkan", {})
    md.append(f"设备：{vk.get('device_name')}，驱动 {vk.get('driver_name')} {vk.get('driver_info')}，Vulkan {vk.get('api')}，"
              f"pipelineCacheUUID {vk.get('pipeline_cache_uuid')}；每轮 {a.get('pipelines')} 条管线；三组互不相交的管线（各自的盐）：S1 {a.get('salt')}（不带数据），"
              f"S2 {a.get('salt_s2')}（带数据），S3 {(b or {}).get('salt_s3')}（只在阶段 b 冷编一次，作阶段 b 自己的基线）。\n")
    ra = {r["label"]: r for r in a.get("runs", [])}
    rb = {r["label"]: r for r in (b or {}).get("runs", [])}
    mismatch = False
    if b:
        if b.get("salt") != a.get("salt") or b.get("salt_s2") != a.get("salt_s2"):
            mismatch = res["salt_mismatch"] = True
            md.append(f"【注意】q1b 的盐（S1 {b.get('salt')}、S2 {b.get('salt_s2')}）和 q1a 的（{a.get('salt')}、{a.get('salt_s2')}）不同：两次不是同一组管线，阶段 b 的判断作废。\n")
        if a.get("run") and b.get("run") and a.get("run") == b.get("run"):
            md.append(f"【注意】q1a.json 和 q1b.json 的 run 都是 {a.get('run')}：不像两次启动写的。\n")
        if b.get("error"):
            md.append(f"阶段 b 出错：`{b['error']}`。\n")
    c1, c2, cb = med(ra.get("cold")), med(ra.get("cold_s2")), med(rb.get("cold_new_process"))
    # each run against the cold build of the same process: phase a against its own cold S1 / S2, phase b against S3
    base = {"no_data_same_process": ("冷启 S1", c1), "with_data_same_process": ("冷启 S2", c2),
            "no_data_new_process": ("阶段 b 冷启 S3", cb) if cb else ("冷启 S1", c1), "with_data_new_process": ("阶段 b 冷启 S3", cb) if cb else ("冷启 S2", c2)}
    saved = ra.get("cold_s2") or ra.get("cold") or {}
    sizes = saved.get("cache_bytes_after", [])
    first = sizes[0][1] if sizes else None
    end = saved.get("cache_bytes_end")
    grows = end is not None and first is not None and end > first + 1024
    res.update({"cold_p50_ms": c1, "cold_s2_p50_ms": c2, "cold_new_process_p50_ms": cb, "cache_bytes_start": first, "cache_bytes_end": end, "cache_grows": grows,
                "cache_file_bytes": a.get("cache_header", {}).get("data_bytes")})
    md.append("\n| 阶段 | 轮 | 组 | 初始数据 | 建成 | p50 ms | p90 ms | 最长 ms | 合计 ms | 基线 | 对基线 | 驱动报命中 |\n|---|---|---|---|---|---|---|---|---|---|---|---|\n")
    names = {"warmup": "热身（不计）", "cold": "冷启（空缓存）", "cold_s2": "冷启，存盘", "no_data_same_process": "同进程、空缓存", "with_data_same_process": "同进程、带数据",
             "no_data_new_process": "新进程、空缓存", "with_data_new_process": "新进程、带数据", "cold_new_process": "新进程冷启"}
    for ph, runs in (("a", ra), ("b", rb)):
        for k, r in runs.items():
            cm = r.get("create_ms", {}); fb = r.get("feedback", {})
            bn, bv = base.get(k, ("", None))
            rr = ratio(cm.get("p50"), bv)
            if k in base:
                res[k] = {"p50_ms": cm.get("p50"), "baseline": bn, "ratio": rr, "made": r.get("made"), "cache_hits": fb.get("cache_hits"),
                          "feedback_valid": fb.get("valid"), "initial_data_bytes": r.get("initial_data_bytes")}
            md.append(f"| {ph} | {names.get(k, k)} | {r.get('set')} | {r.get('initial_data_bytes')} B | {r.get('made')}/{r.get('pipelines')} | {fmt(cm.get('p50'))} | "
                      f"{fmt(cm.get('p90'))} | {fmt(cm.get('max'))} | {fmt(r.get('total_ms'), 0)} | {bn or '—'} | {fmt(rr)} | {fb.get('cache_hits')}/{fb.get('valid')} |\n")
    md.append(f"\n存盘那轮（{'cold_s2' if ra.get('cold_s2') else 'cold'}）的缓存数据：开始 {first} 字节，每 10 条 {[s[1] for s in sizes]}，结束 {end} 字节 → "
              f"{'**涨**' if grows else '**不涨**（只有头）'}。\n")

    def fast(k):
        v = res.get(k, {}).get("ratio")
        return None if v is None else v < FAST

    def data_used(k):   # (used, evidence): the driver's cache hits when it reports them for every pipeline, else the time
        r = (rb if k.endswith("new_process") else ra).get(k)
        if not r:
            return None, None
        if (r.get("initial_data_bytes") or 0) <= HEADER_ONLY:
            return None, "void"
        fb, made = r.get("feedback", {}), r.get("made") or 0
        fb_all = made > 0 and (fb.get("valid") or 0) >= made
        if fb_all:
            h = (fb.get("cache_hits") or 0) / made
            if h >= 0.9:
                return True, "feedback"
            if h <= 0.1:
                return False, "feedback"
        f = fast(k)
        return f, None if f is None else "timing"
    same_fast = fast("no_data_same_process")
    persistent = None if mismatch or not b else fast("no_data_new_process")
    in_proc = None if persistent is None or same_fast is None else bool(same_fast and not persistent)
    data_same, ev_same = data_used("with_data_same_process")
    data_new, ev_new = (None, None) if mismatch or not b else data_used("with_data_new_process")
    void = (ev_new if b else ev_same) == "void"
    res.update({"no_data_same_process_fast": same_fast, "in_process_cache": in_proc, "persistent_driver_cache": persistent,
                "data_helps_same_process": data_same, "data_helps_new_process": data_new, "data_evidence": ev_new if b else ev_same, "data_void": void})
    md.append(f"\n判断（“快”= p50 低于同进程冷启的 {FAST:.0%}；“数据有用”先看驱动报的缓存命中（每条都报时：≥90% 命中算有用，≤10% 算没用），驱动不报才看快不快；"
              f"初始数据不超过 {HEADER_ONLY} 字节（只有头）时“数据有用”作废）：\n"
              f"- 新进程不带数据也快（驱动自己的持久缓存）：{yn(persistent)}\n"
              f"- 驱动的进程内缓存（阶段 a 不带数据快、阶段 b 不带数据慢）：{yn(in_proc)}（阶段 a 不带数据快：{yn(same_fast)}）\n"
              f"- 新进程带数据有用：{yn(data_new)}（依据：{ev_new or '—'}）；同进程带数据有用：{yn(data_same)}（依据：{ev_same or '—'}；同进程这一轮还混着进程内缓存）\n")
    if void:
        md.append(f"- 带数据的轮次只拿到 {res.get('with_data_new_process' if b else 'with_data_same_process', {}).get('initial_data_bytes')} 字节（只有头）：驱动不往缓存里存东西，“数据有用”无从谈起。\n")
    if persistent is None:
        verdict = None
        md.append("\n**第 8.4 节第 1 条：定不了**（没有阶段 b 的数，或两阶段的盐对不上）。\n")
    else:
        # the stack saves its cache file only when the data grew (DESIGN-SW5 8.3; UPC:163-196 size-growth heuristic)
        cross = bool(persistent) or (bool(data_new) and grows)
        verdict = "cross_run" if cross else "cold_every_run"
        md.append("\n**第 8.4 节第 1 条：** " + (
            "有跨局缓存 → 新 HAP、新种子后的首局作废。" if cross else
            "没有跨局缓存（每次开机冷编）→ 每局按 `PSO_STATS` 的编译计数归零的窗口逐局剔除，不用固定 N。") + "\n")
        if data_new and not grows:
            md.append("（新进程带数据有用，但冷启时缓存数据不涨：栈的存盘按“大小有没有增长”判断（第 8.3 节），不会存，所以仍按没有跨局缓存算。）\n")
    res["verdict_8_4_1"] = verdict


def yn(v):
    return "—" if v is None else ("是" if v else "否")


def q2(folder, out, md, errors):
    d, e = load(folder, "q2.json")
    if e:
        errors.append(e)
    md.append("\n## Q2 睡眠精度（nanosleep，微秒）\n")
    res = {"present": bool(d)}
    out["q2"] = res
    if not d:
        md.append("没有 q2.json。\n"); return
    md.append(f"每档 {d.get('n')} 次。\n\n| 组 | QoS（设/读） | timer slack ns | 目标 µs | p50 | p90 | p99 | 最长 | 超出 >100 µs | 超出 >1 ms |\n|---|---|---|---|---|---|---|---|---|---|\n")
    groups = []
    for g in d.get("groups", []):
        for t in g.get("targets", []):
            a = t.get("actual_us", {}); o = t.get("overshoot", {})
            over100 = sum(o.get(k, 0) for k in ("le500us", "le1ms", "gt1ms"))
            groups.append({"group": g["name"], "qos_set_rc": g.get("qos_set_rc"), "qos_level": g.get("qos_level"), "slack_ns": g.get("timer_slack_ns"),
                           "target_us": t["target_us"], "p50_us": a.get("p50"), "p99_us": a.get("p99"), "max_us": a.get("max"),
                           "over_100us": over100, "over_1ms": o.get("gt1ms", 0)})
            md.append(f"| {g['name']} | {g.get('qos_set_rc')}/{g.get('qos_level')} | {g.get('timer_slack_ns')} | {t['target_us']} | {fmt(a.get('p50'), 1)} | "
                      f"{fmt(a.get('p90'), 1)} | {fmt(a.get('p99'), 1)} | {fmt(a.get('max'), 1)} | {over100} | {o.get('gt1ms', 0)} |\n")
    res["rows"] = groups
    kids = [r for r in groups if r["target_us"] == 1000 and r["group"] in ("normal", "qos5")]
    if kids:
        worst = max(r["p99_us"] or 0 for r in kids)
        res["kids_1ms_p99_us"] = worst
        md.append(f"\nKIDS 的 1 ms 睡眠里 OS 定时器这一层：p99 最多 {fmt(worst, 1)} µs（默认 slack）。剩余不足 1 ms 时游戏自己转去执行任务（第 8.2 节），"
                  f"所以只要 1 ms 的睡眠不超出到下一帧，帧起点就由游戏自己的计时定。这里量的只是 nanosleep：宿主的 SleepThread 睡前交出虚拟核、"
                  f"睡后在 core_take 里等核（`runtime/threads.c` case 0x0B），那段等待不在这里，要看 P5 暖机局的 `TOTK_SVC_PROFILE` 和 core-wait 统计。\n")
    qos = [r for r in groups if r["group"].startswith("qos5")]
    if qos and all(r["qos_set_rc"] not in (0,) for r in qos):
        md.append("\n【注意】QoS 5 组的 OH_QoS_SetThreadQoS 没成功（rc 不是 0）：QoS 组和普通组没有区别。\n")


def q3(folder, out, md, errors):
    parts = {}
    for k in ("q3", "q3a", "q3b", "q3c", "q3a-progress", "q3c-progress"):
        d, e = load(folder, f"{k}.json")
        if e:
            errors.append(e)
        parts[k] = d
    idx, qa, qb, qc, pa, pc = (parts[k] for k in ("q3", "q3a", "q3b", "q3c", "q3a-progress", "q3c-progress"))
    md.append("\n## Q3 内存\n")
    res = {"present": any(v for v in parts.values())}
    out["q3"] = res
    if not res["present"]:
        md.append("没有 Q3 的任何结果文件（q3.json、q3a/b/c.json、进度文件）。\n"); return
    # where the process ended: the parts are written b, a, c, then q3.json
    if idx:
        died, at = None, None
    elif qc:
        died, at = "end", "(c) 写完以后、q3.json 之前"
    else:
        died = "c" if qa else "a"
        if died == "a":
            at = (f"(a) {pa.get('state')}，已写 {pa.get('touched_mib')} MiB" + (f"（{pa.get('stopped')}）" if pa.get("stopped") not in (None, "done") else "")) if pa else "(a) 第一步之前"
        else:
            at = f"(c) {pc.get('step')}" + (f" {pc.get('rate_per_s')} 次/s" if pc and pc.get("rate_per_s") else "") if pc else "(c) 开头"
    res.update({"died_in": died, "died_at": at})
    runs = {k: v.get("run") for k, v in parts.items() if v}
    if len(set(runs.values())) > 1:
        res["mixed_runs"] = runs
        md.append(f"【注意】Q3 的文件来自不同的启动：{runs}。\n")
    tmps = sorted(p.name for p in folder.glob("*q3*.json.tmp"))
    if died:
        md.append(f"**进程在 {at} 时没了**（{'被系统杀了：' if died != 'end' else ''}看同一次的 hilog 的 Kill Reason）。"
                  f"已写完的部分照常列在下面" + (f"；没写完的 {', '.join(tmps)} 也拉回来了" if tmps else "") + "。\n\n")
    # (b): its own file, else the log line it writes first
    hd, src = qb, "q3b.json" if qb else None
    if not qb:
        for lg in sorted(folder.glob("totk-native-*.log")):
            m = HIDEBUG_LINE.search(lg.read_text(encoding="utf-8", errors="replace"))
            if m:
                hd, src = {"available": True, "rss_limit_kib": int(m.group(1)) << 10, "vss_limit_kib": int(m.group(2)) << 10}, lg.name
                break
    res["hidebug_source"] = src
    if hd:
        res["hidebug"] = hd
        if hd.get("available"):
            lim = hd.get("rss_limit_kib")
            md.append(f"(b) OH_HiDebug_GetAppMemoryLimit（{src}）：驻留上限 **{mib(lim)} MiB**，虚拟上限 {mib(hd.get('vss_limit_kib'))} MiB"
                      + (f"；系统 总 {mib(hd['system'].get('total_kib'))} / 空闲 {mib(hd['system'].get('free_kib'))} / 可用 {mib(hd['system'].get('available_kib'))} MiB" if hd.get("system") else "") + "。\n")
            if lim:
                res["rss_limit_mib"] = lim >> 10
                md.append(f"第 8.1 节的驻留线：RssShmem + RssAnon + RssFile ≤ {fmt((lim >> 10) * 0.8, 0)} MiB（上限 × 0.8）；(a) 碰到这条线就停。\n")
        else:
            md.append(f"(b) 没有 OH_HiDebug_GetAppMemoryLimit：{hd.get('why')}。\n")
    else:
        md.append("(b) 没有 q3b.json，日志里也没有 `q3b: app memory limit (hidebug)` 一行。\n")
    a = qa or pa
    if a:
        steps = a.get("steps", [])
        md.append(f"\n(a) {a.get('requested_mib')} MiB" + (f"（要的是 {a.get('requested_mib_asked')}，上限 4096）" if a.get("requested_mib_asked") else "")
                  + f" 的 {a.get('flags')}，逐 MiB 写页，每 {a.get('step_mib')} MiB 一行，每 {a.get('check_mib')} MiB 查一次护栏"
                  + (f"（MemAvailable < {a.get('floor_mib')} MiB" if a.get("floor_mib") else "（MemAvailable 护栏关（SW5_PROBE_Q3_UNSAFE）")
                  + (f"，要的 {a.get('floor_mib_refused')} 被拒" if a.get("floor_mib_refused") is not None else "")
                  + (f"；VmRSS ≥ {mib(a.get('rss_guard_kib'))} MiB" if a.get("rss_guard_kib") else "；没有驻留上限可用") + "）；"
                  f"写到 {a.get('touched_mib')} MiB，结束原因 **{a.get('stopped')}**，状态 {a.get('state')}，用时 {fmt(a.get('touch_seconds'), 1)} s"
                  + ("（来自进度文件）" if not qa else "") + "。\n\n")
        md.append("| 已写 MiB | t ms | MemAvailable MiB | MemFree MiB | SwapFree MiB | VmRSS MiB | RssShmem MiB | RssAnon MiB | RssFile MiB | VmSwap MiB |\n|---|---|---|---|---|---|---|---|---|---|\n")
        rows = [(s.get("mib"), s) for s in steps] + [(nm, a.get(k)) for k, nm in (("at_stop", "护栏停下时"), ("after_hold", "保持后"), ("after_unmap", "munmap 后")) if a.get(k)]
        for nm, s in rows:
            md.append(f"| {nm} | {fmt(s.get('t_ms'), 0)} | {mib(s.get('mem_available_kib'))} | {mib(s.get('mem_free_kib'))} | {mib(s.get('swap_free_kib'))} | "
                      f"{mib(s.get('vm_rss_kib'))} | {mib(s.get('rss_shmem_kib'))} | {mib(s.get('rss_anon_kib'))} | {mib(s.get('rss_file_kib'))} | {mib(s.get('vm_swap_kib'))} |\n")
        if a.get("hold_cut_by"):
            md.append(f"\n保持的 2 s 里护栏 {a['hold_cut_by']} 触发，提前 munmap。\n")
        samples = steps + [a[k] for k in ("at_stop",) if a.get(k)]
        avail = [s.get("mem_available_kib") for s in samples if s.get("mem_available_kib", -1) >= 0]
        last = samples[-1] if samples else {}
        res.update({"touched_mib": a.get("touched_mib"), "stopped": a.get("stopped"), "a_final": bool(qa),
                    "mem_available_start_mib": (avail[0] >> 10) if avail else None, "mem_available_min_mib": (min(avail) >> 10) if avail else None,
                    "rss_shmem_end_mib": (last.get("rss_shmem_kib", -1) >> 10) if last.get("rss_shmem_kib", -1) >= 0 else None})
        md.append(f"\nMemAvailable 从 {fmt(res['mem_available_start_mib'])} 降到最低 {fmt(res['mem_available_min_mib'])} MiB"
                  f"（设计目标：任何时候 ≥3.0 GB，第 8.1 节）；RssShmem 最后 {fmt(res['rss_shmem_end_mib'])} MiB。curBuf 告警看同一次的 hilog（probe_sw5.ps1 拉回）。\n")
    elif died != "a":
        md.append("\n(a) 没有结果。\n")
    if qc:
        if qc.get("skipped"):
            md.append(f"\n(c) 跳过：{qc['skipped']}。\n")
        else:
            md.append(f"\n(c) {qc.get('file_mib')} MiB 的文件，写入 {fmt(qc.get('write_mib_per_s'), 0)} MiB/s；随机读（速率 {qc.get('rates')} 次/s；"
                      "“涨”= 峰值减去这一档开始时的值）：\n\n"
                      "| 方式 | 次/s | 秒 | 每次 KiB | 读了 MiB | RssFile 开始 MiB | RssFile 峰值 MiB | RssFile 涨 MiB | 每 100 次/s 涨 MiB | Cached 涨 MiB | 每个丢页周期的峰值 MiB |\n"
                      "|---|---|---|---|---|---|---|---|---|---|---|\n")
            res["c"] = {}
            for m in qc.get("modes", []):
                per = m.get("periods", [])
                rise = (m.get("peak_rss_file_kib", 0) - m.get("rss_file_before_kib", 0)) >> 10
                crise = (m.get("peak_cached_kib", 0) - m.get("cached_before_kib", 0)) >> 10
                per100 = rise / (m.get("rate_per_s") / 100) if m.get("rate_per_s") else None
                res["c"][f"{m['mode']}@{m.get('rate_per_s')}"] = {"rss_file_rise_mib": rise, "rss_file_rise_per_100_mib": per100, "cached_rise_mib": crise,
                                                                 "peak_rss_file_mib": m.get("peak_rss_file_kib", 0) >> 10, "read_mib": m.get("read_mib"),
                                                                 "period_peaks_mib": [p.get("peak_rss_file_kib", 0) >> 10 for p in per]}
                md.append(f"| {m['mode']} | {m.get('rate_per_s')} | {m.get('seconds')} | {m.get('read_kib')} | {fmt(m.get('read_mib'), 0)} | {mib(m.get('rss_file_before_kib'))} | "
                          f"{mib(m.get('peak_rss_file_kib'))} | {rise} | {fmt(per100, 1)} | {crise} | {[p.get('peak_rss_file_kib', 0) >> 10 for p in per]} |\n")
            md.append("\n速率的由来：首战约 2 × 8,705 个程序的阶段模块（第 8.3 节）在 45 s（400 次/s）到 11 s（1600 次/s）内读完。"
                      "mmap 那几行是设计问的“mmap 进来的 RssFile”（每个丢页周期内大致随速率线性涨，所以给“每 100 次/s”）；"
                      "pread 那几行是栈现在的读法（vk_seed_io.c payload_read，只有索引经 mmap），内容进页缓存（Cached），不进本进程的 RssFile。\n")
    elif died == "c":
        md.append(f"\n(c) 没写完（{at}）。\n")


def mib(kib):
    return "—" if kib is None or kib < 0 else str(kib >> 10)


def q4(folder, out, md, errors):
    d, e = load(folder, "q4.json")
    if e:
        errors.append(e)
    md.append("\n## Q4 ETC2 转码吞吐（MiB/s，按 RGBA8 输入算）\n")
    res = {"present": bool(d)}
    out["q4"] = res
    if not d:
        md.append("没有 q4.json。\n"); return
    im = d.get("image", {})
    md.append(f"合成图 {im.get('w')}×{im.get('h')}，按 {im.get('band_rows')} 行一带；每档至少 {d.get('min_seconds')} s。\n\n"
              "| 输入 | 输出 | 质量 | 线程 | MiB/s | Mpx/s | 正常 |\n|---|---|---|---|---|---|---|\n")
    rows = []
    for r in d.get("encode", []):
        rows.append({"source": "RGBA8", "format": r["format"], "quality": r["quality"], "threads": r["threads"], "mib_per_s": r["mib_per_s"], "ok": r["ok"]})
        md.append(f"| RGBA8 | {r['format']} | {'高' if r['quality'] else '快'} | {r['threads']} | {fmt(r['mib_per_s'], 1)} | {fmt(r['mpx_per_s'], 1)} | {yn(r['ok'])} |\n")
    for r in d.get("transcode", []):
        fmt_name = "ETC2_RGBA8" if r["kind"] else "ETC2_RGB8"
        rows.append({"source": r["source"], "format": fmt_name, "quality": r["quality"], "threads": r["threads"], "mib_per_s": r["mib_per_s"], "ok": r["ok"]})
        md.append(f"| {r['source']} ({r['nvn_format']}) | {fmt_name} | {'高' if r['quality'] else '快'} | {r['threads']} | {fmt(r['mib_per_s'], 1)} | {fmt(r['mpx_per_s'], 1)} | {yn(r['ok'])} |\n")
    res["rows"] = rows
    res["all_ok"] = all(r["ok"] for r in rows)
    best = [r for r in rows if r["source"] != "RGBA8" and r["quality"] == 0 and r["threads"] == 4]
    if best:
        slow = min(r["mib_per_s"] for r in best)
        res["transcode_fast_4threads_min_mib_s"] = slow
        md.append(f"\n栈的默认（质量 0，调用者 + 3 个上传助手 = 4 线程）最慢的一种 {fmt(slow, 1)} MiB/s：换场景时每 100 MiB 的 BC 贴图（按 RGBA8 计）约 "
                  f"{fmt(100 / slow * 1000 if slow else None, 0)} ms 的转码（配 O6 估长帧，第 8.3 节）。\n")


def q5(folder, out, md, errors):
    d, e = load(folder, "q5.json")
    if e:
        errors.append(e)
    md.append("\n## Q5 出图节奏（合成 30 fps 生产者，经 hle_nvn.c 的出图路径）\n")
    res = {"present": bool(d)}
    out["q5"] = res
    first, _ = load(folder, "q5-D.json")   # the first launch's, when the script ran Q5 again without GPU work
    if first:
        md.append(f"第一次（D，GPU 工作 {yn(first.get('config', {}).get('gpu_work'))}）的结果另存在 q5-D.json：错误 `{first.get('error')}`，测了 {first.get('frames_measured')} 帧；下面是重跑（D2）的。\n\n")
        res["first_error"] = first.get("error")
    if not d:
        prog, _ = load(folder, "q5-progress.json")
        md.append("没有 q5.json。" + (f"q5-progress.json：测了 {prog.get('frames_measured')} 帧，卡在 {prog.get('step')}（{fmt(prog.get('step_ms'), 0)} ms）。" if prog else "") + "\n")
        return
    cfg = d.get("config", {})
    err = d.get("error")
    if err:
        res["error"] = err
        md.append(f"**出错：`{err}`**（生产者最后在 `{d.get('step')}` 这一步，{fmt(d.get('step_ms'), 0)} ms；看门狗写的就是到那时测到的帧）。\n\n")
    pi = d.get("present_interval_ms", {})
    res.update({"producer_fps": d.get("producer_fps"), "shown_fps": d.get("shown_fps"), "window": d.get("window"),
                "p50_ms": pi.get("p50"), "p95_ms": pi.get("p95"), "max_ms": pi.get("max"),
                "over_34ms": d.get("present_intervals_over_34ms"), "frames": d.get("frames_measured"), "gpu_work": cfg.get("gpu_work")})
    md.append(f"配置：{cfg.get('fps')} fps，{cfg.get('textures')} 张 {cfg.get('w')}×{cfg.get('h')} 窗口贴图，间隔 {cfg.get('present_interval')}，"
              f"GPU 工作 {yn(cfg.get('gpu_work'))}，帧末等待 {yn(cfg.get('frame_end_wait'))}，DM_PRESENT_HZ={cfg.get('DM_PRESENT_HZ')}；"
              f"窗口：{d.get('window')}（{fmt(d.get('window_after_s'), 1)} s 后出第一帧）。\n\n")
    md.append(f"测 {d.get('frames_measured')} 帧 / {fmt(d.get('seconds'), 1)} s：生产者 **{fmt(d.get('producer_fps'), 2)} fps**，presenter 上屏 {fmt(d.get('shown_fps'), 2)} fps"
              f"（{fmt(d.get('shown_frames'), 0)} 帧）；出图间隔 p50 {fmt(pi.get('p50'))} / p95 {fmt(pi.get('p95'))} / p99 {fmt(pi.get('p99'))} / 最长 {fmt(pi.get('max'))} ms；"
              f">34 ms {d.get('present_intervals_over_34ms')} 次，>50 ms {d.get('present_intervals_over_50ms')} 次。\n\n")
    bins = d.get("present_interval_bins", {})
    md.append("| 间隔 ms | " + " | ".join(bins.keys()) + " |\n|---|" + "---|" * len(bins) + "\n| 帧数 | " + " | ".join(str(v) for v in bins.values()) + " |\n\n")
    for k, nm in (("acquire_us", "取图（含等同步）"), ("submit_us", "录制 + 提交"), ("present_call_us", "出图调用"), ("frame_end_us", "帧末等上一帧")):
        s = d.get(k, {})
        md.append(f"- {nm}：p50 {fmt(s.get('p50'), 0)} µs，p99 {fmt(s.get('p99'), 0)} µs，最长 {fmt(s.get('max'), 0)} µs\n")
    fps = d.get("producer_fps") or 0
    over = d.get("present_intervals_over_34ms") or 0
    n = d.get("frames_measured") or 0
    window_shown = d.get("window") == "shown"
    if not n:
        ok, text = None, "没有测到帧，定不了。"
    elif err:
        ok, text = None, f"定不了：出图路径出错或卡住（`{err}`），这本身就是宿主的问题，先查这一步。"
    elif not window_shown:
        ok, text = None, f"定不了：窗口没有出帧（window = {d.get('window')}），presenter 的路径没被走到，只量了生产者一侧。"
    else:
        ok = fps >= 29.7 and over <= max(1, n // 100)
        text = ("出图路径（`hle_nvn.c` 的出图、后端和 presenter；不含宿主的虚拟核调度和 `ohos_sched.c`）没有把 30 fps 的生产者拖到 28-29 fps"
                "（生产者 ≥29.7 fps，>34 ms 的间隔 ≤1%）。" if ok else
                "出图路径让 30 fps 的生产者变慢了（生产者 <29.7 fps 或 >34 ms 的间隔超过 1%）：P5 看到的 28-29 fps 先查宿主（取图等待、出图调用、帧末等待哪一步长）。")
    res["present_path_ok"] = ok
    md.append("\n**判断：** " + text + "\n")
    md.append("\nQ5 只看出图路径。宿主的虚拟核这一层（guest 的 SleepThread 睡前 core_put、睡后在 core_take 里等核，YieldThread 可能把核让出去，"
              "`runtime/threads.c` case 0x0B）探针里没有，要靠 P5 暖机局的 `TOTK_SVC_PROFILE`（SleepThread、Yield 的耗时）和 core-wait 统计排除（第 8.2 节）。\n")
    logs = sorted({p for pat in Q5_LOGS for p in folder.glob(pat)})
    for lg in logs:
        text = lg.read_text(encoding="utf-8", errors="replace")
        lines = [l for l in text.splitlines() if re.search(r"fps over the last 300|window: \d+ frames shown|\[nvn\] 出图节拍", l)]
        if lines:
            res.setdefault("backend_lines", []).extend(l.strip()[-200:] for l in lines[-6:])
            md.append(f"\n{lg.name} 里后端自己的行（第二个独立读数）：\n\n```\n" + "\n".join(l.strip()[-200:] for l in lines[-6:]) + "\n```\n")


def logs(folder, out, md):
    md.append("\n## 各次启动\n")
    st = sorted(folder.glob("status-*.txt"))
    out["launches"] = []
    for s in st:
        text = s.read_text(encoding="utf-8", errors="replace")
        ends = re.findall(r"(q\d) end rc=(-?\d+) ([\d.]+) s", text)
        done = "end run=" in text
        out["launches"].append({"file": s.name, "ended": done, "probes": [{"probe": p, "rc": int(rc), "seconds": float(sec)} for p, rc, sec in ends]})
        md.append(f"- {s.name}：{'跑完' if done else '**没跑完**'}；" + "，".join(f"{p} rc={rc} {sec} s" for p, rc, sec in ends) + "\n")
    for h in sorted(folder.glob("hilog-*.txt")):
        text = h.read_text(encoding="utf-8", errors="replace")
        kills = re.findall(r"Kill Reason:[^\n]{0,160}", text)
        cur = [l for l in text.splitlines() if "curBuf" in l]
        if kills or cur:
            out.setdefault("hilog", {})[h.name] = {"kill": kills[:3], "curbuf": [c.strip()[-200:] for c in cur[:5]]}
            md.append(f"- {h.name}：" + ("；".join(kills[:2]) if kills else "") + (f"；curBuf 告警 {len(cur)} 行" if cur else "") + "\n")
    tmps = sorted(p for p in folder.glob("*.tmp"))
    if tmps:
        out["unfinished"] = [p.name for p in tmps]
        md.append("- 没写完（进程在写的时候没了）的文件：" + "，".join(f"{p.name}（{p.stat().st_size} 字节）" for p in tmps) + "\n")
    lt = folder / "launches.txt"
    if lt.exists():
        warn = [l for l in lt.read_text(encoding="utf-8", errors="replace").splitlines() if "WARNING" in l or "LEFT" in l]
        if warn:
            out["script_warnings"] = warn
            md.append("- 脚本的警告：\n" + "".join(f"  - {w}\n" for w in warn))


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    if len(args) != 1:
        sys.exit(__doc__)
    folder = Path(args[0])
    if not folder.is_dir():
        sys.exit(f"not a folder: {folder}")
    out, md, errors = {}, ["# SW5 单能力探针 Q1-Q5 结果\n\n", f"结果目录：`{folder.name}`。判断的口径见 `native-harmonyos/sw5/probe_sum_sw5.py`。\n\n"], []
    for f in (q1, q2, q3, q4, q5):
        f(folder, out, md, errors)
    logs(folder, out, md)
    out["missing"] = [k for k in ("q1", "q2", "q3", "q4", "q5") if not out.get(k, {}).get("present")]
    out["errors"] = errors
    if errors:
        md.append("\n## 读不了的文件\n\n" + "\n".join(f"- {e}" for e in errors) + "\n")
    (folder / "summary.json").write_text(json.dumps(out, ensure_ascii=False, indent=1), encoding="utf-8")
    text = "".join(md)
    (folder / "summary.md").write_text(text, encoding="utf-8")
    if "--json-only" not in sys.argv:
        sys.stdout.reconfigure(encoding="utf-8")
        print(text)
    sys.exit(1 if errors else 0)


if __name__ == "__main__":
    main()
