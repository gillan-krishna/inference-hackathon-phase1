#!/usr/bin/env python3
"""Analyze one hill-climbing iteration directory and update history/best tracking."""

import argparse
import datetime
import json
import os
import re
import sys
from pathlib import Path

SLO_P99_US_BY_CORES = {1: 100_000, 2: 75_000, 4: 50_000}
QUALIFY_BAR = 1.20
ERROR_RATE_LIMIT = 0.001
SLOW_RATIO_LIMIT = 0.90


def read_json(path):
    if not path.is_file():
        return None
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None


def read_text(path):
    if not path.is_file():
        return ""
    try:
        return path.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return ""


def parse_kv_file(path):
    out = {}
    for line in read_text(path).splitlines():
        line = line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        k, v = line.split("=", 1)
        out[k.strip()] = v.strip()
    return out


def parse_status_file(path):
    text = read_text(path).strip()
    if not text:
        return None
    upper = text.upper()
    if re.search(r"(?:^|\b)(SKIP|SKIPPED)(?:\b|$)", upper):
        return None
    if re.search(r"(?:^|\b)(FAIL|FAILED|ERROR)(?:\b|$)", upper):
        return False
    if re.search(r"(?:^|\b)(PASS|PASSED|OK)(?:\b|$)", upper):
        return True
    return None


def parse_rulecheck(run_dir):
    data = read_json(run_dir / "rulecheck.json")
    if data is not None:
        status = data.get("status", {})
        if not status:
            return False, data
        failed = any(v == "FAIL" for v in status.values())
        return (not failed), data
    txt = read_text(run_dir / "rulecheck.txt")
    if not txt:
        return None, None
    if "rulecheck: PASSED" in txt:
        return True, {"text_status": "PASSED"}
    if "rulecheck: FAILED" in txt:
        return False, {"text_status": "FAILED"}
    return False, {"text_status": "UNKNOWN"}


def parse_conformance(run_dir):
    data = read_json(run_dir / "conformance.json")
    if data is None:
        return None, 0, 0, []
    must_fail = data.get("must_fail", [])
    should_passed = int(data.get("should_passed", 0))
    results = data.get("results", [])
    should_total = sum(1 for r in results if r.get("level") == "SHOULD")
    return (len(must_fail) == 0), should_passed, should_total, must_fail


def parse_slow_compare(run_dir):
    data = read_json(run_dir / "slow_compare.json")
    if data is None:
        return None, None
    if "ratio" in data and data["ratio"] is not None:
        ratio = float(data["ratio"])
        return (ratio >= SLOW_RATIO_LIMIT), ratio
    no_slow = data.get("no_slow") or {}
    with_slow = data.get("with_slow") or {}
    b = float(no_slow.get("throughput_rps", 0.0) or 0.0)
    w = float(with_slow.get("throughput_rps", 0.0) or 0.0)
    ratio = (w / b) if b > 0.0 else 0.0
    return (ratio >= SLOW_RATIO_LIMIT), ratio


def parse_sigkill(run_dir):
    data = read_json(run_dir / "sigkill_sinkcheck.json")
    if data is None:
        return None, None
    errors = int(data.get("errors", 1))
    return (errors == 0), data


def parse_strace(run_dir):
    txt = read_text(run_dir / "strace_summary.txt")
    lg = read_json(run_dir / "strace_loadgen.json")
    if not txt or not lg:
        return None
    req_ok = int(lg.get("requests_ok", 0) or 0)
    if req_ok <= 0:
        return None

    counts = {}
    by_time = []
    total_calls = 0
    pat = re.compile(
        r"^\s*([\d.]+)\s+([\d.]+)\s+([\d.]+)\s+(\d+)\s+(?:(\d+)\s+)?([A-Za-z0-9_]+)\s*$"
    )
    for line in txt.splitlines():
        m = pat.match(line)
        if not m:
            continue
        time_pct = float(m.group(1))
        seconds = float(m.group(2))
        us_per_call = round(float(m.group(3)))
        calls = int(m.group(4))
        errors = int(m.group(5) or 0)
        name = m.group(6)
        if name == "total":
            total_calls = calls
        else:
            counts[name] = counts.get(name, 0) + calls
            by_time.append(
                {
                    "syscall": name,
                    "time_pct": time_pct,
                    "seconds": seconds,
                    "us_per_call": us_per_call,
                    "calls": calls,
                    "errors": errors,
                    "calls_per_req": round(calls / req_ok, 4),
                }
            )
    if total_calls == 0:
        total_calls = sum(counts.values())
    by_time.sort(key=lambda r: r["time_pct"], reverse=True)

    def rate(name):
        return round(counts.get(name, 0) / req_ok, 4)

    epoll_calls = counts.get("epoll_wait", 0) + counts.get("epoll_pwait", 0) + counts.get("epoll_pwait2", 0)

    return {
        "requests_ok": req_ok,
        "total_calls": total_calls,
        "total_syscalls_per_req": round(total_calls / req_ok, 4),
        "recvmmsg_per_req": rate("recvmmsg"),
        "sendmmsg_per_req": rate("sendmmsg"),
        "recvmsg_per_req": rate("recvmsg"),
        "sendmsg_per_req": rate("sendmsg"),
        "recvfrom_per_req": rate("recvfrom"),
        "sendto_per_req": rate("sendto"),
        "pread64_per_req": rate("pread64"),
        "io_uring_enter_per_req": rate("io_uring_enter"),
        "write_per_req": rate("write"),
        "writev_per_req": rate("writev"),
        "futex_per_req": rate("futex"),
        "epoll_wait_per_req": round(epoll_calls / req_ok, 4),
        "raw_counts": counts,
        "by_time": by_time,
    }


def parse_perf_hotspots(run_dir):
    txt = read_text(run_dir / "perf_hotspots.txt")
    if not txt or "perf_unavailable=1" in txt:
        return []
    hotspots = []
    pat = re.compile(r"^\s*([\d.]+)%\s+\S+\s+\S+\s+\[[^\]]+\]\s+(.+?)\s*$")
    for line in txt.splitlines():
        m = pat.match(line)
        if not m:
            continue
        hotspots.append({"pct": float(m.group(1)), "symbol": m.group(2)})
        if len(hotspots) >= 15:
            break
    return hotspots


def parse_perf_stat(run_dir):
    txt = read_text(run_dir / "perf_stat.txt")
    if not txt or "perf_unavailable=1" in txt:
        return {}
    metrics = {}
    pat = re.compile(r"^\s*([\d,]+(?:\.\d+)?)\s+(?:msec\s+)?([A-Za-z0-9_-]+)")
    for line in txt.splitlines():
        m = pat.match(line)
        if not m:
            continue
        val_str = m.group(1).replace(",", "")
        key = m.group(2)
        try:
            metrics[key] = float(val_str)
        except ValueError:
            pass
    return metrics


def parse_proc_status_kb(text, field_name):
    m = re.search(rf"^{re.escape(field_name)}:\s+(\d+)\s+kB", text, re.MULTILINE)
    return int(m.group(1)) if m else None


def parse_keyed_int(text):
    out = {}
    for line in text.splitlines():
        parts = line.strip().replace(":", " ").split()
        if len(parts) >= 2:
            try:
                out[parts[0]] = int(parts[1])
            except ValueError:
                pass
    return out


def parse_threads(path):
    out = {}
    for line in read_text(path).splitlines():
        kv = {}
        for token in line.split():
            if "=" in token:
                k, v = token.split("=", 1)
                kv[k] = v
        if "tid" in kv:
            try:
                out[int(kv["tid"])] = {
                    "comm": kv.get("comm", ""),
                    "utime": int(kv.get("utime", 0)),
                    "stime": int(kv.get("stime", 0)),
                    "majflt": int(kv.get("majflt", 0)),
                }
            except ValueError:
                pass
    return out


def parse_telemetry_raw(run_dir):
    raw_dir = run_dir / "telemetry_raw"
    if not raw_dir.is_dir():
        return {}

    proc_meta = parse_kv_file(raw_dir / "proc_meta.txt")
    srv_pid = int(proc_meta["srv_pid"]) if proc_meta.get("srv_pid", "").isdigit() else None

    after_status = read_text(raw_dir / "after_status.txt")
    rss_kb = parse_proc_status_kb(after_status, "VmRSS")
    if rss_kb is None:
        rss_kb = parse_proc_status_kb(after_status, "VmHWM")
    rss_mib = round(rss_kb / 1024.0, 2) if rss_kb is not None else None

    def read_int_file(p):
        t = read_text(p).strip()
        return int(t) if t.isdigit() else None

    cg_cur = read_int_file(raw_dir / "after_cgroup_memory_current.txt")
    cg_peak = read_int_file(raw_dir / "after_cgroup_memory_peak.txt")
    before_cg_stat = parse_keyed_int(read_text(raw_dir / "before_cgroup_memory_stat.txt"))
    after_cg_stat = parse_keyed_int(read_text(raw_dir / "after_cgroup_memory_stat.txt"))

    cg_anon = after_cg_stat.get("anon")
    cg_file = after_cg_stat.get("file")

    before_threads = parse_threads(raw_dir / "before_threads.txt")
    after_threads = parse_threads(raw_dir / "after_threads.txt")

    if "pgmajfault" in after_cg_stat and "pgmajfault" in before_cg_stat:
        pgmajfault_delta = after_cg_stat["pgmajfault"] - before_cg_stat["pgmajfault"]
    elif after_threads:
        b_maj = sum(v["majflt"] for v in before_threads.values())
        a_maj = sum(v["majflt"] for v in after_threads.values())
        pgmajfault_delta = max(0, a_maj - b_maj)
    else:
        pgmajfault_delta = None

    before_io = parse_keyed_int(read_text(raw_dir / "before_io.txt"))
    after_io = parse_keyed_int(read_text(raw_dir / "after_io.txt"))
    perf_lg = read_json(run_dir / "perf_loadgen.json") or {}
    perf_reqs = int(perf_lg.get("requests_ok", 0) or 0)
    phys_read_bytes_per_req = None
    if "read_bytes" in after_io and "read_bytes" in before_io and perf_reqs > 0:
        delta_read = max(0, after_io["read_bytes"] - before_io["read_bytes"])
        phys_read_bytes_per_req = round(delta_read / perf_reqs, 2)

    worker_cpu_skew_ratio = None
    if after_threads:
        deltas = []
        for tid, a in after_threads.items():
            b = before_threads.get(tid, {"utime": 0, "stime": 0})
            d = max(0, (a["utime"] + a["stime"]) - (b["utime"] + b["stime"]))
            deltas.append((tid, str(a.get("comm", "")), d))
        if len(deltas) == 1:
            worker_cpu_skew_ratio = 1.0
        elif len(deltas) >= 2:
            named_workers = [d for _, comm, d in deltas if comm.startswith("worker-")]
            if len(named_workers) >= 2:
                active = named_workers
            else:
                worker_deltas = [d for tid, comm, d in deltas if tid != srv_pid and not comm.startswith("sink-")]
                if worker_deltas and max(worker_deltas) > 20:
                    main_delta = next((d for tid, _, d in deltas if tid == srv_pid), None)
                    if main_delta is not None and main_delta <= 2:
                        active = worker_deltas
                    else:
                        active = [d for _, _, d in deltas]
                else:
                    active = [d for _, _, d in deltas]
            max_d = max(active)
            min_d = min(active)
            if max_d == 0:
                worker_cpu_skew_ratio = 1.0
            elif min_d == 0:
                worker_cpu_skew_ratio = float(max_d)
            else:
                worker_cpu_skew_ratio = round(max_d / min_d, 3)

    prof_status = parse_kv_file(raw_dir / "profiler_status.txt")

    return {
        "rss_mib": rss_mib,
        "cgroup_current_mib": round(cg_cur / (1024.0 * 1024.0), 2) if cg_cur is not None else None,
        "cgroup_peak_mib": round(cg_peak / (1024.0 * 1024.0), 2) if cg_peak is not None else None,
        "cgroup_anon_mib": round(cg_anon / (1024.0 * 1024.0), 2) if cg_anon is not None else None,
        "cgroup_file_mib": round(cg_file / (1024.0 * 1024.0), 2) if cg_file is not None else None,
        "pgmajfault_delta": pgmajfault_delta,
        "phys_read_bytes_per_req": phys_read_bytes_per_req,
        "worker_cpu_skew_ratio": worker_cpu_skew_ratio,
        "profiler_status": prof_status,
    }


def compute_core_metrics(run_dir):
    cores_tested = []
    cand_by_core = {}
    base_by_core = {}
    ratios_by_core = {}
    cap_ratios = []

    for c in (1, 2, 4):
        cand = read_json(run_dir / f"candidate-{c}c.json")
        base = read_json(run_dir / f"baseline-{c}c.json")
        if cand is not None:
            cand_by_core[c] = cand
        if base is not None:
            base_by_core[c] = base
        if cand is not None and base is not None:
            cores_tested.append(c)
            b_rps = float(base.get("throughput_rps", 0.0) or 0.0)
            c_rps = float(cand.get("throughput_rps", 0.0) or 0.0)
            b_p50 = float(base.get("latency_us", {}).get("p50", 0) or 0)
            c_p50 = float(cand.get("latency_us", {}).get("p50", 0) or 0)
            b_p99 = float(base.get("latency_us", {}).get("p99", 0) or 0)
            c_p99 = float(cand.get("latency_us", {}).get("p99", 0) or 0)

            thr_r = (c_rps / b_rps) if b_rps > 0.0 else 0.0
            p50_r = (b_p50 / c_p50) if c_p50 > 0.0 else 0.0
            p99_r = (b_p99 / c_p99) if c_p99 > 0.0 else 0.0

            ratios_by_core[str(c)] = {
                "thr_ratio": round(thr_r, 4),
                "p50_ratio": round(p50_r, 4),
                "p99_ratio": round(p99_r, 4),
                "cand_rps": round(c_rps, 1),
                "base_rps": round(b_rps, 1),
                "cand_p50_us": int(c_p50),
                "base_p50_us": int(b_p50),
                "cand_p99_us": int(c_p99),
                "base_p99_us": int(b_p99),
                "gate_pass": (thr_r >= QUALIFY_BAR and p50_r >= QUALIFY_BAR and p99_r >= QUALIFY_BAR),
            }

            cand_cap = read_json(run_dir / f"candidate-cap-{c}c.json")
            base_cap = read_json(run_dir / f"baseline-cap-{c}c.json")
            if cand_cap and base_cap:
                bu = float(base_cap.get("capacity_users", 0) or 0)
                cu = float(cand_cap.get("capacity_users", 0) or 0)
                if bu > 0:
                    cap_ratios.append(cu / bu)

    return cores_tested, cand_by_core, base_by_core, ratios_by_core, cap_ratios


STAGE_CHILDREN = {
    "rx_quic_h3": ("req_total",),
    "req_total": (
        "json_parse",
        "store_hit",
        "store_precomp",
        "store_cold_pread",
        "gbdt_infer",
        "resp_format",
        "sink_stage",
    ),
    "sink_flush": ("sink_write_io", "sink_writev_io", "sink_futex_wait"),
}
TOP_LEVEL_ACTIVE_STAGES = (
    "rx_recvmmsg",
    "rx_quic_h3",
    "sink_flush",
    "tx_flush_dirty",
    "timer_expire",
)


def compute_stage_breakdown(trace_summary):
    """Compute non-double-counted Exclusive (Self) vs Inclusive wall-clock breakdown."""
    if not trace_summary or not isinstance(trace_summary.get("stages"), list):
        return None
    stages = [s for s in trace_summary["stages"] if int(s.get("count", 0)) > 0]
    by_name = {str(s.get("name", "")): s for s in stages}
    startup = [s for s in stages if str(s.get("cat", "")) == "startup"]
    idle = by_name.get("epoll_wait")
    idle_us = float(idle.get("total_us", 0.0)) if idle else 0.0

    active_total_us = sum(
        float(by_name[n].get("total_us", 0.0)) for n in TOP_LEVEL_ACTIVE_STAGES if n in by_name
    )
    if active_total_us <= 0.0:
        active_total_us = sum(
            float(s.get("total_us", 0.0))
            for s in stages
            if str(s.get("cat", "")) != "startup" and str(s.get("name", "")) != "epoll_wait"
        ) or 1.0

    steady = []
    for name, s in by_name.items():
        if str(s.get("cat", "")) == "startup" or name == "epoll_wait":
            continue
        incl_us = float(s.get("total_us", 0.0))
        children = STAGE_CHILDREN.get(name, ())
        child_us = sum(float(by_name[c].get("total_us", 0.0)) for c in children if c in by_name)
        excl_us = max(0.0, incl_us - child_us)
        steady.append(
            {
                "name": name,
                "cat": str(s.get("cat", "")),
                "count": int(s.get("count", 0)),
                "incl_us": round(incl_us, 3),
                "excl_us": round(excl_us, 3),
                "excl_share_pct": round(100.0 * excl_us / active_total_us, 2),
                "incl_share_pct": round(100.0 * incl_us / active_total_us, 2),
                "avg_us": round(float(s.get("avg_us", 0.0)), 3),
                "p50_us": round(float(s.get("p50_us", 0.0)), 3),
                "p95_us": round(float(s.get("p95_us", 0.0)), 3),
                "p99_us": round(float(s.get("p99_us", 0.0)), 3),
                "max_us": round(float(s.get("max_us", 0.0)), 3),
                "arg_avg": s.get("arg_avg"),
                "arg_max": s.get("arg_max"),
            }
        )
    steady.sort(key=lambda r: (r["excl_us"], r["incl_us"]), reverse=True)
    tot_wall_us = active_total_us + idle_us
    return {
        "active_total_us": round(active_total_us, 3),
        "idle_total_us": round(idle_us, 3),
        "active_pct_of_wall": round((100.0 * active_total_us / tot_wall_us), 2) if tot_wall_us > 0 else 0.0,
        "startup_total_us": round(sum(float(s.get("total_us", 0.0)) for s in startup), 3),
        "startup": startup,
        "idle": idle,
        "steady": steady,
    }


def compute_profile_summary(perf_lg, trace_lg, perf_stat, trace_summary, stage_breakdown):
    """Compute CPU utilization, workload throughput, and Client-vs-Server Latency Gap."""
    out = {}
    if perf_lg:
        lat = perf_lg.get("latency_us") or {}
        out["perf_loadgen"] = {
            "connections": int(perf_lg.get("connections", 0) or 0),
            "requests_ok": int(perf_lg.get("requests_ok", 0) or 0),
            "throughput_rps": round(float(perf_lg.get("throughput_rps", 0.0) or 0.0), 1),
            "p50_us": int(lat.get("p50", 0) or 0),
            "p99_us": int(lat.get("p99", 0) or 0),
            "max_us": int(lat.get("max", 0) or 0),
            "error_rate": float(perf_lg.get("error_rate", 0.0) or 0.0),
        }
    if trace_lg:
        lat = trace_lg.get("latency_us") or {}
        out["trace_loadgen"] = {
            "connections": int(trace_lg.get("connections", 0) or 0),
            "requests_ok": int(trace_lg.get("requests_ok", 0) or 0),
            "throughput_rps": round(float(trace_lg.get("throughput_rps", 0.0) or 0.0), 1),
            "p50_us": int(lat.get("p50", 0) or 0),
            "p99_us": int(lat.get("p99", 0) or 0),
            "max_us": int(lat.get("max", 0) or 0),
            "error_rate": float(trace_lg.get("error_rate", 0.0) or 0.0),
        }

    if perf_stat:
        tc_ms = perf_stat.get("task-clock", 0.0)
        secs = perf_stat.get("seconds", 0.0)
        cpus_used = (tc_ms / (secs * 1000.0)) if secs > 0 else 0.0
        n_workers = max(1, len((trace_summary or {}).get("workers", [])) or 4)
        cpu_eff = {
            "cpus_utilized": round(cpus_used, 3),
            "worker_cores": n_workers,
            "cpu_util_pct": round((100.0 * cpus_used / n_workers), 2) if n_workers > 0 else 0.0,
            "ctx_switches_per_sec": round((perf_stat.get("context-switches", 0.0) / secs), 1) if secs > 0 else 0.0,
        }
        if perf_stat.get("cycles", 0.0) > 0 and perf_stat.get("instructions", 0.0) > 0:
            cpu_eff["ipc"] = round(perf_stat["instructions"] / perf_stat["cycles"], 3)
        if perf_stat.get("branches", 0.0) > 0 and "branch-misses" in perf_stat:
            cpu_eff["branch_miss_pct"] = round(100.0 * perf_stat["branch-misses"] / perf_stat["branches"], 3)
        if perf_stat.get("LLC-loads", 0.0) > 0 and "LLC-load-misses" in perf_stat:
            cpu_eff["llc_miss_pct"] = round(100.0 * perf_stat["LLC-load-misses"] / perf_stat["LLC-loads"], 3)
        out["cpu_efficiency"] = cpu_eff

    if trace_lg and trace_summary and isinstance(trace_summary.get("stages"), list):
        by_name = {str(s.get("name", "")): s for s in trace_summary["stages"]}
        c_p50 = float((trace_lg.get("latency_us") or {}).get("p50", 0.0) or 0.0)
        c_p99 = float((trace_lg.get("latency_us") or {}).get("p99", 0.0) or 0.0)
        req_p50 = float((by_name.get("req_total") or {}).get("p50_us", 0.0))
        sf_p50 = float((by_name.get("sink_flush") or {}).get("p50_us", 0.0))
        rx_p50 = float((by_name.get("rx_quic_h3") or {}).get("p50_us", 0.0))
        tx_p50 = float((by_name.get("tx_flush_dirty") or {}).get("p50_us", 0.0))
        srv_pipe_p50 = req_p50 + sf_p50 + rx_p50 + tx_p50
        gap_p50_us = max(0.0, c_p50 - srv_pipe_p50)
        gap_p50_pct = (100.0 * gap_p50_us / c_p50) if c_p50 > 0 else 0.0
        out["latency_gap"] = {
            "client_p50_us": round(c_p50, 1),
            "client_p99_us": round(c_p99, 1),
            "server_req_p50_us": round(req_p50, 2),
            "server_sink_flush_p50_us": round(sf_p50, 2),
            "server_pipeline_p50_us": round(srv_pipe_p50, 2),
            "wire_queue_gap_p50_us": round(gap_p50_us, 1),
            "wire_queue_gap_p50_pct": round(gap_p50_pct, 1),
        }

    return out


def build_diagnostic_flags(
    nginx_gate,
    ratios_by_core,
    cand_by_core,
    syscalls,
    telemetry,
    hotspots,
    profile_summary=None,
    stage_breakdown=None,
    trace_summary=None,
):
    flags = []
    if nginx_gate is False:
        flags.append("GATE_BELOW_1_20X")

    if syscalls:
        if (syscalls["write_per_req"] + syscalls["writev_per_req"]) > 0.35:
            flags.append("UNBATCHED_SINK_WRITES")
        unbatched_udp = syscalls["recvmsg_per_req"] + syscalls["sendmsg_per_req"] + syscalls["recvfrom_per_req"] + syscalls["sendto_per_req"]
        batched_udp = syscalls["recvmmsg_per_req"] + syscalls["sendmmsg_per_req"]
        if unbatched_udp > 0.5 and batched_udp < 0.05:
            flags.append("UNBATCHED_UDP_IO")
        if syscalls["futex_per_req"] > 0.05:
            flags.append("LOCK_CONTENTION_FUTEX")

    if "LOCK_CONTENTION_FUTEX" not in flags and hotspots:
        for h in hotspots:
            sym = h["symbol"].lower()
            if ("futex" in sym or "pthread_mutex" in sym or "__lll_lock" in sym) and h["pct"] >= 5.0:
                flags.append("LOCK_CONTENTION_FUTEX")
                break

    skew = telemetry.get("worker_cpu_skew_ratio")
    if skew is not None and skew > 1.35:
        flags.append("WORKER_CPU_SKEW")

    pgmaj = telemetry.get("pgmajfault_delta")
    phys_r = telemetry.get("phys_read_bytes_per_req")
    if (pgmaj is not None and pgmaj > 100) or (phys_r is not None and phys_r > 4096):
        flags.append("PAGE_CACHE_THRASHING")

    for c, cand in cand_by_core.items():
        lat = cand.get("latency_us", {})
        p50 = float(lat.get("p50", 0) or 0)
        p99 = float(lat.get("p99", 0) or 0)
        slo = SLO_P99_US_BY_CORES.get(c, 50_000)
        if p99 > slo or (p50 > 0 and p99 > 10.0 * p50):
            flags.append("HIGH_TAIL_P99")
            break

    if profile_summary:
        cpu_eff = profile_summary.get("cpu_efficiency") or {}
        if cpu_eff.get("cpu_util_pct") is not None and cpu_eff["cpu_util_pct"] < 50.0:
            flags.append("LOW_CPU_UTIL_OFFCPU_STALL")
        lgap = profile_summary.get("latency_gap") or {}
        if (
            lgap.get("wire_queue_gap_p50_pct", 0.0) >= 30.0
            and lgap.get("wire_queue_gap_p50_us", 0.0) >= 1000.0
        ):
            flags.append("WIRE_QUEUE_GAP_CHECK_QLOG")

    if stage_breakdown and stage_breakdown.get("steady"):
        by_st = {s["name"]: s for s in stage_breakdown["steady"]}
        sink_io_pct = (
            by_st.get("sink_write_io", {}).get("excl_share_pct", 0.0)
            + by_st.get("sink_writev_io", {}).get("excl_share_pct", 0.0)
        )
        if sink_io_pct >= 35.0:
            flags.append("SINK_IO_DOMINATED")

    if trace_summary and isinstance(trace_summary.get("models"), list):
        p99s = sorted(float(m.get("p99_us", 0.0)) for m in trace_summary["models"] if int(m.get("count", 0)) > 0)
        if len(p99s) >= 2 and p99s[len(p99s) // 2] > 0.0 and p99s[-1] > 5.0 * p99s[len(p99s) // 2]:
            flags.append("MODEL_TAIL_SKEW")

    return flags


def format_pct_delta(curr, prev):
    if curr is None or prev is None or prev == 0:
        return "n/a"
    delta = ((curr - prev) / abs(prev)) * 100.0
    return f"{delta:+.2f}%"


def render_markdown(report):
    meta = report["meta"]
    gates = report["gates"]
    scores = report["scores"]
    lines = []
    lines.append(f"# Hill-Climb Iteration Report ({meta.get('mode', 'unknown')})")
    lines.append("")
    lines.append(f"- **Run Dir**: `{report['run_dir']}`")
    lines.append(f"- **Timestamp**: `{report['timestamp']}`")
    if meta.get("git_sha"):
        lines.append(f"- **Git**: `{meta['git_sha']}` (dirty={meta.get('git_dirty', 'unknown')})")
    lines.append(f"- **Verdict**: **{report['verdict']}**")
    if report["comparison"].get("previous_best_score") is not None:
        lines.append(
            f"- **vs Best ({meta.get('mode', 'fast')})**: "
            f"Phase 1 score `{scores['phase1_composite']:.4f}` vs `{report['comparison']['previous_best_score']:.4f}` "
            f"(`{report['comparison']['score_delta_pct']}`)"
        )
    lines.append("")
    lines.append("## Hard Gates")
    lines.append("")
    lines.append("| Gate | Status |")
    lines.append("|---|---|")
    for k, v in gates.items():
        s = "SKIP" if v is None else ("PASS" if v else "FAIL")
        lines.append(f"| {k} | {s} |")
    lines.append("")

    if report["per_core"]:
        lines.append("## A/B Performance vs Stock Nginx")
        lines.append("")
        lines.append("| Cores | Base RPS | Cand RPS | Thr Ratio | Base p50 (us) | Cand p50 (us) | p50 Ratio | Base p99 (us) | Cand p99 (us) | p99 Ratio | >=1.20x |")
        lines.append("|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|")
        for c in sorted(report["per_core"], key=int):
            r = report["per_core"][c]
            lines.append(
                f"| {c} | {r['base_rps']:.1f} | {r['cand_rps']:.1f} | {r['thr_ratio']:.2f}x | "
                f"{r['base_p50_us']} | {r['cand_p50_us']} | {r['p50_ratio']:.2f}x | "
                f"{r['base_p99_us']} | {r['cand_p99_us']} | {r['p99_ratio']:.2f}x | "
                f"{'PASS' if r['gate_pass'] else 'FAIL'} |"
            )
        lines.append("")
        lines.append(
            f"- **Phase 1 Composite**: `{scores['phase1_composite']:.4f}` | "
            f"**Phase 2 Estimate**: `{scores['phase2_estimate']:.4f}` | "
            f"**Scaling 2c**: `{scores.get('scaling_2c')}` | **Scaling 4c**: `{scores.get('scaling_4c')}`"
        )
        lines.append("")

    prof_sum = report.get("profile_summary") or {}
    if prof_sum:
        lines.append("## Profiling Workload, CPU Efficiency & Latency Gap")
        lines.append("")
        plg = prof_sum.get("perf_loadgen")
        tlg = prof_sum.get("trace_loadgen")
        if plg:
            lines.append(
                f"- **`server-prof` loadgen** ({plg['connections']} conns): **{plg['throughput_rps']:.1f} RPS**, "
                f"p50={plg['p50_us']} us, p99={plg['p99_us']} us, max={plg['max_us']} us, err={plg['error_rate']:.4%}"
            )
        if tlg:
            lines.append(
                f"- **`server-trace` loadgen** ({tlg['connections']} conns): **{tlg['throughput_rps']:.1f} RPS**, "
                f"p50={tlg['p50_us']} us, p99={tlg['p99_us']} us, max={tlg['max_us']} us, err={tlg['error_rate']:.4%}"
            )
        ce = prof_sum.get("cpu_efficiency")
        if ce:
            pmu_str = ""
            if "ipc" in ce:
                pmu_str += f", IPC={ce['ipc']:.3f}"
            if "branch_miss_pct" in ce:
                pmu_str += f", branch_miss={ce['branch_miss_pct']:.2f}%"
            if "llc_miss_pct" in ce:
                pmu_str += f", llc_miss={ce['llc_miss_pct']:.2f}%"
            lines.append(
                f"- **CPU Efficiency (`perf stat`)**: **{ce['cpus_utilized']:.2f} / {ce['worker_cores']} CPUs "
                f"({ce['cpu_util_pct']:.1f}%)**, ctx_switches={ce['ctx_switches_per_sec']:.0f}/s{pmu_str}"
            )
        lgap = prof_sum.get("latency_gap")
        if lgap:
            lines.append(
                f"- **Client-vs-Server Latency Gap**: client p50={lgap['client_p50_us']:.0f} us vs "
                f"server pipeline p50={lgap['server_pipeline_p50_us']:.0f} us "
                f"(req={lgap['server_req_p50_us']:.1f} us, sink_flush={lgap['server_sink_flush_p50_us']:.0f} us) "
                f"-> **gap={lgap['wire_queue_gap_p50_us']:.0f} us ({lgap['wire_queue_gap_p50_pct']:.1f}%)**"
            )
        lines.append("")

    if report["syscalls"]:
        sc = report["syscalls"]
        lines.append("## Syscall Rates & Latency (from `strace`)")
        lines.append("")
        lines.append(
            f"total={sc['total_syscalls_per_req']}/req, recvmmsg={sc['recvmmsg_per_req']}, "
            f"sendmmsg={sc['sendmmsg_per_req']}, pread64={sc['pread64_per_req']}, "
            f"io_uring_enter={sc['io_uring_enter_per_req']}, write={sc['write_per_req']}, "
            f"writev={sc['writev_per_req']}, futex={sc['futex_per_req']}, epoll_wait={sc['epoll_wait_per_req']}"
        )
        by_time = sc.get("by_time") or []
        if by_time:
            lines.append("")
            lines.append("| Syscall | % Time | Total (s) | Avg (us/call) | Calls | Calls/Req | Errors |")
            lines.append("|---|---:|---:|---:|---:|---:|---:|")
            for r in by_time[:10]:
                lines.append(
                    f"| `{r['syscall']}` | {r['time_pct']:.1f}% | {r['seconds']:.3f} | "
                    f"{r['us_per_call']} | {r['calls']} | {r['calls_per_req']:.4f} | {r['errors']} |"
                )
        lines.append("")

    tel = report["telemetry"]
    if tel:
        lines.append("## Memory, I/O & Worker Skew")
        lines.append("")
        lines.append(
            f"rss_mib={tel.get('rss_mib')}, cgroup_current_mib={tel.get('cgroup_current_mib')}, "
            f"cgroup_peak_mib={tel.get('cgroup_peak_mib')}, cgroup_anon_mib={tel.get('cgroup_anon_mib')}, "
            f"cgroup_file_mib={tel.get('cgroup_file_mib')}, pgmajfault_delta={tel.get('pgmajfault_delta')}, "
            f"phys_read_bytes_per_req={tel.get('phys_read_bytes_per_req')}, "
            f"worker_cpu_skew_ratio={tel.get('worker_cpu_skew_ratio')}"
        )
        lines.append("")

    if report["hotspots"]:
        lines.append("## Top CPU Hotspots")
        lines.append("")
        lines.append("| CPU % | Symbol |")
        lines.append("|---:|---|")
        for h in report["hotspots"]:
            lines.append(f"| {h['pct']:.2f}% | `{h['symbol']}` |")
        lines.append("")

    sb = report.get("stage_breakdown")
    trace_sum = report.get("trace_summary")
    if sb and sb.get("steady"):
        lines.append("## Wall-Clock Stage Latency & Off-CPU Breakdown (`server-trace`, Exclusive vs Inclusive)")
        lines.append("")
        lines.append(
            f"- Disjoint Worker Wall Time: active=**{sb['active_total_us'] / 1000.0:.1f} ms ({sb['active_pct_of_wall']:.1f}%)**, "
            f"idle (`epoll_wait`)=**{sb['idle_total_us'] / 1000.0:.1f} ms**, "
            f"startup=**{sb['startup_total_us'] / 1000.0:.1f} ms**"
        )
        lines.append("")
        lines.append(
            "| Stage | Cat | Count | Avg/Max Arg | Incl (ms) | Excl (ms) | Active Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |"
        )
        lines.append("|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|")
        for s in sb["steady"]:
            arg_str = f"{s['arg_avg']:.1f}/{int(s['arg_max'])}" if s.get("arg_avg") is not None else "-"
            lines.append(
                f"| `{s['name']}` | {s['cat']} | {s['count']} | {arg_str} | "
                f"{s['incl_us'] / 1000.0:.2f} | {s['excl_us'] / 1000.0:.2f} | {s['excl_share_pct']:.1f}% | "
                f"{s['avg_us']:.2f} | {s['p50_us']:.2f} | {s['p99_us']:.2f} | {s['max_us']:.2f} |"
            )
        lines.append("")
        if sb.get("startup"):
            lines.append("### Startup Breakdown")
            lines.append("")
            lines.append("| Startup Stage | Count | Total (ms) | p50 (ms) | Max (ms) |")
            lines.append("|---|---:|---:|---:|---:|")
            for st in sorted(sb["startup"], key=lambda x: float(x.get("total_us", 0.0)), reverse=True):
                lines.append(
                    f"| `{st.get('name', '')}` | {int(st.get('count', 0))} | "
                    f"{float(st.get('total_us', 0.0)) / 1000.0:.2f} | "
                    f"{float(st.get('p50_us', 0.0)) / 1000.0:.2f} | "
                    f"{float(st.get('max_us', 0.0)) / 1000.0:.2f} |"
                )
            lines.append("")

    if trace_sum and trace_sum.get("workers"):
        lines.append("### Per-Worker Utilization & Skew (`server-trace`)")
        lines.append("")
        lines.append("| Worker | Requests | Active (ms) | Idle (ms) | Active % | Sink Flush (ms) | RX QUIC/H3 (ms) | TX Flush (ms) |")
        lines.append("|---|---:|---:|---:|---:|---:|---:|---:|")
        for w in trace_sum["workers"]:
            lines.append(
                f"| `{w.get('name', '')}` | {int(w.get('req_count', 0))} | "
                f"{float(w.get('active_us', 0.0)) / 1000.0:.1f} | {float(w.get('idle_us', 0.0)) / 1000.0:.1f} | "
                f"{float(w.get('active_pct', 0.0)):.1f}% | {float(w.get('sink_flush_us', 0.0)) / 1000.0:.1f} | "
                f"{float(w.get('rx_quic_us', 0.0)) / 1000.0:.1f} | {float(w.get('tx_flush_us', 0.0)) / 1000.0:.1f} |"
            )
        lines.append("")

    if trace_sum and trace_sum.get("models"):
        models = sorted(trace_sum["models"], key=lambda m: float(m.get("total_us", 0.0)), reverse=True)
        tot_m = sum(float(m.get("total_us", 0.0)) for m in models) or 1.0
        lines.append("### Per-Model Latency Attribution")
        lines.append("")
        lines.append("| Model | Count | Total (ms) | Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |")
        lines.append("|---|---:|---:|---:|---:|---:|---:|---:|")
        for m in models:
            m_us = float(m.get("total_us", 0.0))
            lines.append(
                f"| `{m.get('name', '')}` | {int(m.get('count', 0))} | {m_us / 1000.0:.2f} | "
                f"{100.0 * m_us / tot_m:.1f}% | {float(m.get('avg_us', 0.0)):.2f} | "
                f"{float(m.get('p50_us', 0.0)):.2f} | {float(m.get('p99_us', 0.0)):.2f} | "
                f"{float(m.get('max_us', 0.0)):.2f} |"
            )
        lines.append("")

    visuals = report.get("visual_profiles") or {}
    if visuals:
        lines.append("## Visual Profile Artifacts")
        lines.append("")
        for label, rel_p in visuals.items():
            lines.append(f"- **{label}**: `{rel_p}`")
        lines.append("")

    lines.append("## Diagnostic Flags")
    lines.append("")
    lines.append(", ".join(f"`{f}`" for f in report["diagnostic_flags"]) if report["diagnostic_flags"] else "`NONE`")
    lines.append("")
    return "\n".join(lines) + "\n"


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--run-dir", required=True, help="Iteration output directory")
    ap.add_argument("--history", default="results/hillclimb/history.jsonl", help="Append-only history JSONL")
    ap.add_argument("--best-dir", default="results/hillclimb", help="Directory holding best-<mode>.json")
    args = ap.parse_args()

    run_dir = Path(args.run_dir)
    if not run_dir.is_dir():
        print(f"ERROR: run-dir does not exist: {run_dir}", file=sys.stderr)
        return 2

    meta = read_json(run_dir / "meta.json") or {}
    mode = meta.get("mode", "fast")

    rulecheck_pass, rulecheck_detail = parse_rulecheck(run_dir)
    fanalyzer_pass = parse_status_file(run_dir / "fanalyzer_status.txt")
    asan_pass = parse_status_file(run_dir / "asan_status.txt")
    conf_must_pass, should_passed, should_total, must_fail = parse_conformance(run_dir)
    slow_pass, slow_ratio = parse_slow_compare(run_dir)
    sigkill_pass, sigkill_detail = parse_sigkill(run_dir)

    cores_tested, cand_by_core, base_by_core, ratios_by_core, cap_ratios = compute_core_metrics(run_dir)
    perf_lg = read_json(run_dir / "perf_loadgen.json")

    eval_runs = list(cand_by_core.values())
    if not eval_runs and perf_lg is not None:
        eval_runs = [perf_lg]

    error_rate_pass = None
    legacy_pass = None
    if eval_runs:
        error_rate_pass = all(float(r.get("error_rate", 1.0)) <= ERROR_RATE_LIMIT for r in eval_runs)
        legacy_pass = all(int(r.get("failures", {}).get("legacy_accepted", 0)) == 0 for r in eval_runs)

    nginx_20pct_gate = None
    if ratios_by_core:
        nginx_20pct_gate = all(v["gate_pass"] for v in ratios_by_core.values())

    if ratios_by_core:
        n_c = len(ratios_by_core)
        avg_thr = sum(v["thr_ratio"] for v in ratios_by_core.values()) / n_c
        avg_p50 = sum(v["p50_ratio"] for v in ratios_by_core.values()) / n_c
        avg_p99 = sum(v["p99_ratio"] for v in ratios_by_core.values()) / n_c
        avg_cap = (sum(cap_ratios) / len(cap_ratios)) if cap_ratios else 1.0
        phase1_score = round(0.45 * avg_thr + 0.25 * avg_cap + 0.20 * avg_p99 + 0.10 * avg_p50, 6)
        phase2_score = round(0.60 * avg_thr + 0.25 * avg_p99 + 0.15 * avg_p50, 6)
        min_ratio = min(
            min(v["thr_ratio"], v["p50_ratio"], v["p99_ratio"]) for v in ratios_by_core.values()
        )
    else:
        avg_thr = avg_p50 = avg_p99 = avg_cap = 0.0
        phase1_score = 0.0
        phase2_score = 0.0
        min_ratio = 0.0

    rps_1c = ratios_by_core.get("1", {}).get("cand_rps") or (
        cand_by_core[1].get("throughput_rps") if 1 in cand_by_core else None
    )
    rps_2c = ratios_by_core.get("2", {}).get("cand_rps") or (
        cand_by_core[2].get("throughput_rps") if 2 in cand_by_core else None
    )
    rps_4c = ratios_by_core.get("4", {}).get("cand_rps") or (
        cand_by_core[4].get("throughput_rps") if 4 in cand_by_core else None
    )
    scaling_2c = round(rps_2c / (2.0 * rps_1c), 4) if (rps_1c and rps_2c) else None
    scaling_4c = round(rps_4c / (4.0 * rps_1c), 4) if (rps_1c and rps_4c) else None

    syscalls = parse_strace(run_dir)
    hotspots = parse_perf_hotspots(run_dir)
    perf_stat = parse_perf_stat(run_dir)
    telemetry = parse_telemetry_raw(run_dir)
    trace_summary = read_json(run_dir / "trace_summary.json")
    trace_lg = read_json(run_dir / "trace_loadgen.json")
    stage_breakdown = compute_stage_breakdown(trace_summary)
    profile_summary = compute_profile_summary(perf_lg, trace_lg, perf_stat, trace_summary, stage_breakdown)

    visual_profiles = {}
    prof_dir = run_dir / "profiles"
    if prof_dir.is_dir():
        for label, fname in (
            ("Unified Bottleneck Dashboard (open in browser)", "bottleneck_view.html"),
            ("On-CPU FlameGraph SVG", "cpu_flamegraph.svg"),
            ("Differential FlameGraph SVG (vs baseline)", "cpu_diff.svg"),
            ("Firefox Profiler Capture (drag to profiler.firefox.com)", "firefox_profile.perf.gz"),
            ("Perfetto Timeline Trace (drag to ui.perfetto.dev)", "trace_perfetto.json"),
        ):
            if (prof_dir / fname).is_file():
                visual_profiles[label] = f"profiles/{fname}"

    diag_flags = build_diagnostic_flags(
        nginx_20pct_gate,
        ratios_by_core,
        cand_by_core,
        syscalls,
        telemetry,
        hotspots,
        profile_summary=profile_summary,
        stage_breakdown=stage_breakdown,
        trace_summary=trace_summary,
    )

    gates = {
        "rulecheck_pass": rulecheck_pass,
        "fanalyzer_pass": fanalyzer_pass,
        "asan_pass": asan_pass,
        "conformance_must_pass": conf_must_pass,
        "error_rate_pass": error_rate_pass,
        "legacy_pass": legacy_pass,
        "slow_pass": slow_pass,
        "sigkill_pass": sigkill_pass,
        "nginx_20pct_gate": nginx_20pct_gate,
    }

    safety_gates = (
        rulecheck_pass,
        fanalyzer_pass,
        asan_pass,
        conf_must_pass,
        error_rate_pass,
        legacy_pass,
        slow_pass,
        sigkill_pass,
    )
    if mode == "profile-only":
        safety_ok = (error_rate_pass is not False) and (legacy_pass is not False)
    elif mode == "sanitize":
        safety_ok = (
            (rulecheck_pass is True)
            and (fanalyzer_pass is not False)
            and (asan_pass is not False)
            and (conf_must_pass is True)
        )
    else:
        safety_ok = (
            all(g is not False for g in safety_gates)
            and (rulecheck_pass is True)
            and (conf_must_pass is True)
            and (error_rate_pass is True)
            and (legacy_pass is True)
        )

    best_dir = Path(args.best_dir)
    best_path = best_dir / f"best-{mode}.json"
    prev_best = read_json(best_path)
    prev_score = prev_best.get("scores", {}).get("phase1_composite") if prev_best else None
    prev_gate = prev_best.get("gates", {}).get("nginx_20pct_gate") if prev_best else None
    prev_min_ratio = prev_best.get("scores", {}).get("min_ratio") if prev_best else None
    prev_should = prev_best.get("conformance", {}).get("should_passed", 0) if prev_best else 0

    update_best = False
    if not safety_ok:
        verdict = "REJECT (Safety/Gate Failure)"
    elif mode in ("sanitize", "profile-only") or not ratios_by_core:
        verdict = "KEEP (Gate Progress)"
    elif prev_best is None or prev_score is None:
        verdict = "KEEP (New Best)"
        update_best = True
    elif phase1_score > prev_score:
        verdict = "KEEP (New Best)"
        update_best = True
    elif (nginx_20pct_gate and not prev_gate) or (
        prev_min_ratio is not None and min_ratio > prev_min_ratio and phase1_score >= prev_score * 0.99
    ) or (should_passed > prev_should and phase1_score >= prev_score * 0.995):
        verdict = "KEEP (Gate Progress)"
    else:
        verdict = "REVERT (Regression)"

    timestamp = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    report = {
        "timestamp": timestamp,
        "run_dir": str(run_dir).replace("\\", "/"),
        "meta": meta,
        "verdict": verdict,
        "gates": gates,
        "conformance": {
            "must_fail": must_fail,
            "should_passed": should_passed,
            "should_total": should_total,
        },
        "slow_client_ratio": slow_ratio,
        "sigkill_sinkcheck": sigkill_detail,
        "per_core": ratios_by_core,
        "scores": {
            "avg_thr_ratio": round(avg_thr, 4),
            "avg_p50_ratio": round(avg_p50, 4),
            "avg_p99_ratio": round(avg_p99, 4),
            "avg_cap_ratio": round(avg_cap, 4),
            "min_ratio": round(min_ratio, 4),
            "phase1_composite": phase1_score,
            "phase2_estimate": phase2_score,
            "scaling_2c": scaling_2c,
            "scaling_4c": scaling_4c,
        },
        "syscalls": syscalls,
        "telemetry": telemetry,
        "perf_stat": perf_stat,
        "profile_summary": profile_summary,
        "hotspots": hotspots,
        "trace_summary": trace_summary,
        "stage_breakdown": stage_breakdown,
        "visual_profiles": visual_profiles,
        "diagnostic_flags": diag_flags,
        "comparison": {
            "best_file": str(best_path).replace("\\", "/"),
            "previous_best_score": prev_score,
            "score_delta_pct": format_pct_delta(phase1_score, prev_score) if ratios_by_core else "n/a",
        },
        "rulecheck": rulecheck_detail,
    }

    (run_dir / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    (run_dir / "report.md").write_text(render_markdown(report), encoding="utf-8")

    if update_best:
        best_dir.mkdir(parents=True, exist_ok=True)
        best_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")

    history_path = Path(args.history)
    history_path.parent.mkdir(parents=True, exist_ok=True)
    history_entry = {
        "timestamp": timestamp,
        "run_dir": report["run_dir"],
        "mode": mode,
        "git_sha": meta.get("git_sha", ""),
        "verdict": verdict,
        "nginx_20pct_gate": nginx_20pct_gate,
        "phase1_composite": phase1_score,
        "phase2_estimate": phase2_score,
        "min_ratio": round(min_ratio, 4),
        "should_passed": should_passed,
        "diagnostic_flags": diag_flags,
    }
    with history_path.open("a", encoding="utf-8") as fh:
        fh.write(json.dumps(history_entry) + "\n")

    return 0 if safety_ok else 1


if __name__ == "__main__":
    sys.exit(main())
