#!/usr/bin/env python3
"""Live visual progress logger & HTML dashboard for iterative hill-climbing.

Reads each hillclimb run directory (`report.json`, `trace_summary.json`,
`perf_loadgen.json`, `trace_loadgen.json`, `perf_stat.txt`, `strace_summary.txt`,
and optional `clean_tmpfs_{1,2,4}c.json`), appends/upserts structured records into
`results/hillclimb/progress_log.jsonl`, and renders a self-contained interactive
SVG + HTML dashboard at `results/hillclimb/progress_dashboard.html`.
"""

from __future__ import annotations

import argparse
import html
import json
import math
import re
import sys
from pathlib import Path
from typing import Any


def read_json(path: Path) -> dict[str, Any] | None:
    if not path.is_file():
        return None
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None


def parse_perf_stat(path: Path) -> dict[str, float]:
    if not path.is_file():
        return {}
    txt = path.read_text(encoding="utf-8", errors="replace")
    if "perf_unavailable=1" in txt:
        return {}
    metrics: dict[str, float] = {}
    pat = re.compile(r"^\s*([\d,]+(?:\.\d+)?)\s+(?:msec\s+)?([A-Za-z0-9_-]+)")
    for line in txt.splitlines():
        m = pat.match(line)
        if not m:
            continue
        try:
            metrics[m.group(2)] = float(m.group(1).replace(",", ""))
        except ValueError:
            pass
    return metrics


def extract_run_metrics(
    run_dir: Path,
    iter_id: str,
    label: str,
    summary: str,
    status: str,
    tmpfs_dir: Path | None = None,
) -> dict[str, Any]:
    report = read_json(run_dir / "report.json") or {}
    trace_sum = read_json(run_dir / "trace_summary.json") or {}
    perf_lg = read_json(run_dir / "perf_loadgen.json") or {}
    trace_lg = read_json(run_dir / "trace_loadgen.json") or {}
    perf_stat = parse_perf_stat(run_dir / "perf_stat.txt")

    lg = trace_lg if trace_lg else perf_lg
    lg_lat = lg.get("latency_us") or {}
    perf_lat = perf_lg.get("latency_us") or {}

    prof_rps = float(lg.get("throughput_rps", 0.0) or 0.0)
    perf_rps = float(perf_lg.get("throughput_rps", 0.0) or 0.0)
    p50_us = float(lg_lat.get("p50", 0.0) or 0.0)
    p99_us = float(lg_lat.get("p99", 0.0) or 0.0)
    max_us = float(lg_lat.get("max", 0.0) or 0.0)
    err_rate = float(lg.get("error_rate", 0.0) or 0.0)

    # Trace stage breakdown
    stages = {str(s.get("name", "")): s for s in (trace_sum.get("stages") or []) if isinstance(s, dict)}
    req_s = stages.get("req_total") or {}
    sf_s = stages.get("sink_flush") or {}
    jp_s = stages.get("json_parse") or {}
    rx_s = stages.get("rx_quic_h3") or {}
    tx_s = stages.get("tx_flush_dirty") or {}
    sw_s = stages.get("sink_write_io") or {}
    swv_s = stages.get("sink_writev_io") or {}
    sfut_s = stages.get("sink_futex_wait") or {}

    req_p50_us = float(req_s.get("p50_us", 0.0) or 0.0)
    req_p99_us = float(req_s.get("p99_us", 0.0) or 0.0)
    json_p50_us = float(jp_s.get("p50_us", 0.0) or 0.0)
    sink_flush_p50_us = float(sf_s.get("p50_us", 0.0) or 0.0)
    sink_flush_ms = float(sf_s.get("total_us", 0.0) or 0.0) / 1000.0
    sink_write_ms = (float(sw_s.get("total_us", 0.0) or 0.0) + float(swv_s.get("total_us", 0.0) or 0.0)) / 1000.0
    sink_futex_ms = float(sfut_s.get("total_us", 0.0) or 0.0) / 1000.0

    top_active_names = ("rx_recvmmsg", "rx_quic_h3", "sink_flush", "tx_flush_dirty", "timer_expire")
    active_ms = sum(float((stages.get(n) or {}).get("total_us", 0.0) or 0.0) for n in top_active_names) / 1000.0
    sink_share_pct = (100.0 * sink_flush_ms / active_ms) if active_ms > 0 else 0.0

    srv_pipe_p50 = (
        req_p50_us
        + sink_flush_p50_us
        + float(rx_s.get("p50_us", 0.0) or 0.0)
        + float(tx_s.get("p50_us", 0.0) or 0.0)
    )
    gap_us = max(0.0, p50_us - srv_pipe_p50) if p50_us > 0 else 0.0

    # CPU util from perf_stat
    tc_ms = perf_stat.get("task-clock", 0.0)
    secs = perf_stat.get("seconds", 0.0)
    cpus_used = (tc_ms / (secs * 1000.0)) if secs > 0 else 0.0
    ctx_rate = (perf_stat.get("context-switches", 0.0) / secs) if secs > 0 else 0.0

    # Syscalls from report.json
    sysc = report.get("syscalls") or {}
    total_sys_per_req = float(sysc.get("total_syscalls_per_req", 0.0) or 0.0)
    write_per_req = float(sysc.get("write_per_req", 0.0) or 0.0)
    writev_per_req = float(sysc.get("writev_per_req", 0.0) or 0.0)
    futex_per_req = float(sysc.get("futex_per_req", 0.0) or 0.0)
    sendmmsg_per_req = float(sysc.get("sendmmsg_per_req", 0.0) or 0.0)
    recvmmsg_per_req = float(sysc.get("recvmmsg_per_req", 0.0) or 0.0)

    # Multi-core fast metrics if present
    per_core = report.get("per_core") or {}
    fast_1c = float((per_core.get("1") or {}).get("cand_rps", 0.0) or 0.0) or None
    fast_2c = float((per_core.get("2") or {}).get("cand_rps", 0.0) or 0.0) or None
    fast_4c = float((per_core.get("4") or {}).get("cand_rps", 0.0) or 0.0) or None
    fast_4c_p50 = float((per_core.get("4") or {}).get("cand_p50_us", 0.0) or 0.0) or None
    fast_4c_p99 = float((per_core.get("4") or {}).get("cand_p99_us", 0.0) or 0.0) or None
    composite = float((report.get("scores") or {}).get("phase1_composite", 0.0) or 0.0) or None

    # Clean tmpfs metrics if present
    tdir = tmpfs_dir or run_dir
    tmpfs_1c = tmpfs_2c = tmpfs_4c = None
    for c in (1, 2, 4):
        tj = read_json(tdir / f"clean_tmpfs_{c}c.json")
        if tj:
            val = float(tj.get("throughput_rps", 0.0) or 0.0)
            if c == 1:
                tmpfs_1c = val
            elif c == 2:
                tmpfs_2c = val
            else:
                tmpfs_4c = val

    meta = report.get("meta") or {}
    return {
        "iter_id": iter_id,
        "label": label,
        "summary": summary,
        "status": status.upper(),
        "run_name": run_dir.name,
        "mode": str(meta.get("mode", "profile-only")),
        "timestamp": str(report.get("timestamp", "")),
        "git_sha": str(meta.get("git_sha", "")),
        "prof_rps": round(prof_rps, 1),
        "perf_rps": round(perf_rps, 1),
        "p50_us": round(p50_us, 1),
        "p99_us": round(p99_us, 1),
        "max_us": round(max_us, 1),
        "err_rate": round(err_rate, 6),
        "req_p50_us": round(req_p50_us, 2),
        "req_p99_us": round(req_p99_us, 2),
        "json_p50_us": round(json_p50_us, 2),
        "sink_flush_p50_us": round(sink_flush_p50_us, 1),
        "sink_share_pct": round(sink_share_pct, 1),
        "sink_write_ms": round(sink_write_ms, 1),
        "sink_futex_ms": round(sink_futex_ms, 1),
        "gap_us": round(gap_us, 1),
        "cpus_used": round(cpus_used, 2),
        "ctx_rate": round(ctx_rate, 0),
        "total_sys_per_req": round(total_sys_per_req, 4),
        "write_per_req": round(write_per_req + writev_per_req, 4),
        "futex_per_req": round(futex_per_req, 4),
        "sendmmsg_per_req": round(sendmmsg_per_req, 4),
        "recvmmsg_per_req": round(recvmmsg_per_req, 4),
        "fast_1c_rps": round(fast_1c, 1) if fast_1c else None,
        "fast_2c_rps": round(fast_2c, 1) if fast_2c else None,
        "fast_4c_rps": round(fast_4c, 1) if fast_4c else None,
        "fast_4c_p50_us": round(fast_4c_p50, 1) if fast_4c_p50 else None,
        "fast_4c_p99_us": round(fast_4c_p99, 1) if fast_4c_p99 else None,
        "composite": round(composite, 2) if composite else None,
        "tmpfs_1c_rps": round(tmpfs_1c, 1) if tmpfs_1c else None,
        "tmpfs_2c_rps": round(tmpfs_2c, 1) if tmpfs_2c else None,
        "tmpfs_4c_rps": round(tmpfs_4c, 1) if tmpfs_4c else None,
        "has_bottleneck_html": (run_dir / "profiles" / "bottleneck_view.html").is_file(),
        "has_flamegraph": (run_dir / "profiles" / "cpu_flamegraph.svg").is_file(),
        "has_diff": (run_dir / "profiles" / "cpu_diff.svg").is_file(),
    }


def upsert_records(jsonl_path: Path, rec: dict[str, Any]) -> list[dict[str, Any]]:
    records: list[dict[str, Any]] = []
    if jsonl_path.is_file():
        for line in jsonl_path.read_text(encoding="utf-8").splitlines():
            line = line.strip()
            if not line:
                continue
            try:
                records.append(json.loads(line))
            except ValueError:
                pass
    replaced = False
    for i, existing in enumerate(records):
        if existing.get("iter_id") == rec["iter_id"]:
            records[i] = rec
            replaced = True
            break
    if not replaced:
        records.append(rec)
    jsonl_path.parent.mkdir(parents=True, exist_ok=True)
    with jsonl_path.open("w", encoding="utf-8", newline="\n") as fh:
        for r in records:
            fh.write(json.dumps(r, separators=(",", ":")) + "\n")
    return records


def fmt_delta(cur: float | None, base: float | None, lower_better: bool = False) -> str:
    if cur is None or base is None or base == 0:
        return ""
    pct = 100.0 * (cur - base) / base
    good = (pct < -0.5) if lower_better else (pct > 0.5)
    bad = (pct > 0.5) if lower_better else (pct < -0.5)
    cls = "delta-good" if good else ("delta-bad" if bad else "delta-flat")
    sign = "+" if pct > 0 else ""
    return f"<span class='{cls}'>{sign}{pct:.1f}%</span>"


def render_svg_line_chart(
    title: str,
    records: list[dict[str, Any]],
    series: list[tuple[str, str, str]],
    unit: str,
    width: int = 580,
    height: int = 240,
) -> str:
    """Render a crisp zero-dependency inline SVG chart for multiple series."""
    pad_l, pad_r, pad_t, pad_b = 58, 22, 34, 48
    plot_w = width - pad_l - pad_r
    plot_h = height - pad_t - pad_b

    all_vals: list[float] = []
    for r in records:
        for key, _, _ in series:
            v = r.get(key)
            if isinstance(v, (int, float)) and not math.isnan(v):
                all_vals.append(float(v))
    ymax = max(all_vals) if all_vals else 10.0
    if ymax <= 0:
        ymax = 10.0
    # Nice rounded ceiling
    mag = 10 ** math.floor(math.log10(ymax)) if ymax > 0 else 1
    ymax = math.ceil((ymax * 1.15) / (mag * 0.5)) * (mag * 0.5)

    n = max(1, len(records))
    def x_pos(idx: int) -> float:
        if n == 1:
            return pad_l + plot_w * 0.5
        return pad_l + (idx / (n - 1)) * plot_w

    def y_pos(val: float) -> float:
        return pad_t + plot_h - (val / ymax) * plot_h

    parts = [
        f"<svg viewBox='0 0 {width} {height}' class='chart-svg' xmlns='http://www.w3.org/2000/svg'>",
        f"<rect x='0' y='0' width='{width}' height='{height}' rx='8' fill='#ffffff'/>",
        f"<text x='{pad_l}' y='21' class='ctitle'>{html.escape(title)}</text>",
    ]

    # Gridlines & Y labels
    for step in range(5):
        frac = step / 4.0
        yv = ymax * frac
        yy = y_pos(yv)
        lbl = f"{yv:,.0f}" if ymax >= 20 else f"{yv:.2f}"
        parts.append(f"<line x1='{pad_l}' y1='{yy:.1f}' x2='{width - pad_r}' y2='{yy:.1f}' stroke='#e8edf3' stroke-width='1'/>")
        parts.append(f"<text x='{pad_l - 8}' y='{yy + 4:.1f}' text-anchor='end' class='caxis'>{lbl}</text>")

    # X labels
    for i, r in enumerate(records):
        xx = x_pos(i)
        lbl = str(r.get("iter_id", i))
        parts.append(f"<text x='{xx:.1f}' y='{height - 26}' text-anchor='middle' class='caxis'>{html.escape(lbl)}</text>")
        short_lbl = str(r.get("label", ""))[:14]
        parts.append(f"<text x='{xx:.1f}' y='{height - 12}' text-anchor='middle' class='csub'>{html.escape(short_lbl)}</text>")

    # Series lines & dots
    for key, sname, color in series:
        pts: list[tuple[float, float, float, str]] = []
        for i, r in enumerate(records):
            v = r.get(key)
            if isinstance(v, (int, float)) and not math.isnan(v):
                pts.append((x_pos(i), y_pos(float(v)), float(v), str(r.get("iter_id", i))))
        if not pts:
            continue
        if len(pts) >= 2:
            poly = " ".join(f"{x:.1f},{y:.1f}" for x, y, _, _ in pts)
            parts.append(f"<polyline fill='none' stroke='{color}' stroke-width='2.5' points='{poly}'/>")
        for x, y, v, iid in pts:
            v_str = f"{v:,.1f}" if abs(v) >= 10 else f"{v:.3f}"
            parts.append(
                f"<circle cx='{x:.1f}' cy='{y:.1f}' r='4.2' fill='{color}' stroke='#fff' stroke-width='1.4'>"
                f"<title>{html.escape(iid)} — {html.escape(sname)}: {v_str} {html.escape(unit)}</title></circle>"
            )
            # Value label on first & last point (and best point)
            if (x, y) == (pts[0][0], pts[0][1]) or (x, y) == (pts[-1][0], pts[-1][1]):
                parts.append(
                    f"<text x='{x:.1f}' y='{max(pad_t + 10, y - 8):.1f}' text-anchor='middle' "
                    f"class='cval' fill='{color}'>{v_str}</text>"
                )

    # Legend top-right
    lx = width - pad_r
    for key, sname, color in reversed(series):
        w_est = len(sname) * 6.2 + 20
        lx -= w_est
        parts.append(f"<rect x='{lx:.1f}' y='12' width='10' height='10' rx='2' fill='{color}'/>")
        parts.append(f"<text x='{lx + 14:.1f}' y='21' class='cleg'>{html.escape(sname)}</text>")

    parts.append("</svg>")
    return "\n".join(parts)


def render_dashboard(records: list[dict[str, Any]], out_html: Path) -> None:
    if not records:
        return
    base = records[0]
    kept = [r for r in records if r.get("status") in ("BASELINE", "KEEP")]
    best = max(kept, key=lambda r: float(r.get("prof_rps", 0.0) or 0.0)) if kept else records[-1]
    latest = records[-1]

    # Hero KPIs comparing Best Kept vs Baseline
    kpis = [
        (
            "4c Profile Throughput",
            f"{best['prof_rps']:,.1f} <span class='unit'>RPS</span>",
            f"Baseline: {base['prof_rps']:,.1f} RPS {fmt_delta(best['prof_rps'], base['prof_rps'], False)}",
            "good" if best["prof_rps"] > base["prof_rps"] * 1.05 else "",
        ),
        (
            "Client Latency (p50 / p99)",
            f"{best['p50_us']:,.0f} <span class='unit'>&micro;s p50</span>",
            f"p99 = {best['p99_us']:,.0f} &micro;s | Base p50={base['p50_us']:,.0f} {fmt_delta(best['p50_us'], base['p50_us'], True)}",
            "good" if best["p50_us"] < base["p50_us"] * 0.9 else "",
        ),
        (
            "Server sink_flush p50",
            f"{best['sink_flush_p50_us']:,.1f} <span class='unit'>&micro;s</span>",
            f"Active share: {best['sink_share_pct']:.1f}% (Base {base['sink_share_pct']:.1f}%) {fmt_delta(best['sink_flush_p50_us'], base['sink_flush_p50_us'], True)}",
            "good" if best["sink_flush_p50_us"] < base["sink_flush_p50_us"] * 0.8 else "",
        ),
        (
            "Server req_total / json_parse p50",
            f"{best['req_p50_us']:.2f} <span class='unit'>&micro;s</span>",
            f"json_parse = {best['json_p50_us']:.2f} &micro;s (Base {base['json_p50_us']:.2f}) {fmt_delta(best['req_p50_us'], base['req_p50_us'], True)}",
            "good" if best["req_p50_us"] < base["req_p50_us"] * 0.92 else "",
        ),
        (
            "CPU Utilization (4 cores)",
            f"{best['cpus_used']:.2f} <span class='unit'>/ 4 CPUs</span>",
            f"{100.0 * best['cpus_used'] / 4.0:.1f}% util | ctx-sw={best['ctx_rate']:,.0f}/s (Base {base['cpus_used']:.2f})",
            "good" if best["cpus_used"] > base["cpus_used"] * 1.15 else "",
        ),
        (
            "Syscalls / Request",
            f"{best['total_sys_per_req']:.4f}",
            f"write+v={best['write_per_req']:.4f} | futex={best['futex_per_req']:.4f} {fmt_delta(best['total_sys_per_req'], base['total_sys_per_req'], True)}",
            "good" if best["total_sys_per_req"] < base["total_sys_per_req"] * 0.9 else "",
        ),
    ]

    kpi_html = "".join(
        f"<div class='kpi {cls}'><div class='kpi-lbl'>{lbl}</div>"
        f"<div class='kpi-val'>{val}</div><div class='kpi-sub'>{sub}</div></div>"
        for lbl, val, sub, cls in kpis
    )

    chart_rps = render_svg_line_chart(
        "Throughput Progression (RPS — higher is better)",
        records,
        [
            ("prof_rps", "4c Trace RPS", "#174ea6"),
            ("fast_4c_rps", "4c Fast RPS", "#16a34a"),
            ("fast_2c_rps", "2c Fast RPS", "#ea580c"),
            ("fast_1c_rps", "1c Fast RPS", "#9333ea"),
        ],
        "RPS",
    )
    chart_lat = render_svg_line_chart(
        "Latency Reduction (µs — lower is better)",
        records,
        [
            ("p99_us", "Client p99", "#dc2626"),
            ("p50_us", "Client p50", "#2563eb"),
            ("sink_flush_p50_us", "sink_flush p50", "#d97706"),
            ("gap_us", "Client-Srv Gap", "#7c3aed"),
        ],
        "µs",
    )
    chart_cpu = render_svg_line_chart(
        "Server Hot-Path Latency & CPU Utilization",
        records,
        [
            ("req_p50_us", "req_total p50 (µs)", "#0284c7"),
            ("json_p50_us", "json_parse p50 (µs)", "#ea580c"),
            ("cpus_used", "CPUs Utilized (/4)", "#16a34a"),
        ],
        "",
    )
    chart_sys = render_svg_line_chart(
        "Syscalls per Request (lower is better)",
        records,
        [
            ("total_sys_per_req", "Total sys/req", "#334155"),
            ("write_per_req", "write+v/req", "#d97706"),
            ("futex_per_req", "futex/req", "#dc2626"),
            ("sendmmsg_per_req", "sendmmsg/req", "#2563eb"),
        ],
        "calls/req",
    )

    # Check if we have any tmpfs sweep records
    has_tmpfs = any(r.get("tmpfs_1c_rps") or r.get("tmpfs_2c_rps") for r in records)
    chart_tmpfs = ""
    if has_tmpfs:
        tmpfs_recs = [r for r in records if r.get("tmpfs_1c_rps") or r.get("tmpfs_2c_rps") or r.get("tmpfs_4c_rps")]
        chart_tmpfs = (
            "<div class='chart-card'>"
            + render_svg_line_chart(
                "Fast-FS (tmpfs /sinks) Clean 256-Conn RPS",
                tmpfs_recs,
                [
                    ("tmpfs_2c_rps", "2c tmpfs RPS", "#16a34a"),
                    ("tmpfs_4c_rps", "4c tmpfs RPS", "#174ea6"),
                    ("tmpfs_1c_rps", "1c tmpfs RPS", "#9333ea"),
                ],
                "RPS",
            )
            + "</div>"
        )

    rows_html = []
    for r in records:
        st = r.get("status", "KEEP")
        st_cls = "st-keep" if st == "KEEP" else ("st-base" if st == "BASELINE" else "st-rev")
        run_name = r.get("run_name", "")
        links = []
        if r.get("has_bottleneck_html"):
            links.append(f"<a href='runs/{html.escape(run_name)}/profiles/bottleneck_view.html' target='_blank'>Dashboard</a>")
        if r.get("has_flamegraph"):
            links.append(f"<a href='runs/{html.escape(run_name)}/profiles/cpu_flamegraph.svg' target='_blank'>FlameGraph</a>")
        if r.get("has_diff"):
            links.append(f"<a href='runs/{html.escape(run_name)}/profiles/cpu_diff.svg' target='_blank'>Diff</a>")
        fast_str = (
            f"{r['fast_1c_rps']:,.0f} / {r['fast_2c_rps']:,.0f} / {r['fast_4c_rps']:,.0f}"
            if r.get("fast_1c_rps") and r.get("fast_2c_rps") and r.get("fast_4c_rps")
            else "—"
        )
        tmpfs_str = (
            f"{r['tmpfs_1c_rps']:,.0f} / {r['tmpfs_2c_rps']:,.0f} / {r['tmpfs_4c_rps']:,.0f}"
            if r.get("tmpfs_1c_rps") and r.get("tmpfs_2c_rps") and r.get("tmpfs_4c_rps")
            else "—"
        )
        rows_html.append(
            "<tr>"
            f"<td><strong><code>{html.escape(str(r['iter_id']))}</code></strong></td>"
            f"<td><span class='badge {st_cls}'>{html.escape(st)}</span></td>"
            f"<td><strong>{html.escape(str(r['label']))}</strong><div class='desc'>{html.escape(str(r['summary']))}</div></td>"
            f"<td class='num'><strong>{r['prof_rps']:,.1f}</strong><br/>{fmt_delta(r['prof_rps'], base['prof_rps'], False)}</td>"
            f"<td class='num'>{r['p50_us']:,.0f} / {r['p99_us']:,.0f}<br/>{fmt_delta(r['p50_us'], base['p50_us'], True)}</td>"
            f"<td class='num'>{r['sink_flush_p50_us']:,.1f} &micro;s<br/><span class='muted'>{r['sink_share_pct']:.1f}% wall</span></td>"
            f"<td class='num'>{r['req_p50_us']:.2f} / {r['json_p50_us']:.2f} &micro;s</td>"
            f"<td class='num'>{r['cpus_used']:.2f}/4<br/><span class='muted'>{r['total_sys_per_req']:.3f} sys</span></td>"
            f"<td class='num'>{fast_str}</td>"
            f"<td class='num'>{tmpfs_str}</td>"
            f"<td>{' &middot; '.join(links) if links else '—'}</td>"
            "</tr>"
        )

    doc = f"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8"/>
<title>Optimization Hill-Climb Progress Dashboard</title>
<style>
  body {{ font-family: 'Segoe UI', system-ui, -apple-system, sans-serif; margin: 24px; background: #f1f5f9; color: #0f172a; }}
  header {{ display: flex; justify-content: space-between; align-items: baseline; flex-wrap: wrap; gap: 12px; margin-bottom: 18px; }}
  h1 {{ margin: 0; font-size: 24px; }}
  .meta {{ font-size: 13px; color: #475569; }}
  .kpi-grid {{ display: grid; grid-template-columns: repeat(auto-fit, minmax(215px, 1fr)); gap: 12px; margin-bottom: 18px; }}
  .kpi {{ background: #fff; border-radius: 10px; padding: 14px 16px; box-shadow: 0 2px 8px rgba(15,23,42,0.06); border-left: 4px solid #174ea6; }}
  .kpi.good {{ border-left-color: #16a34a; background: #f8fff9; }}
  .kpi-lbl {{ font-size: 11px; text-transform: uppercase; letter-spacing: 0.04em; color: #64748b; font-weight: 700; }}
  .kpi-val {{ font-size: 22px; font-weight: 800; margin: 4px 0 2px; font-variant-numeric: tabular-nums; }}
  .kpi-val .unit {{ font-size: 13px; font-weight: 500; color: #64748b; }}
  .kpi-sub {{ font-size: 12px; color: #475569; }}
  .charts-grid {{ display: grid; grid-template-columns: repeat(auto-fit, minmax(520px, 1fr)); gap: 16px; margin-bottom: 18px; }}
  .chart-card {{ background: #fff; border-radius: 10px; padding: 10px 12px; box-shadow: 0 2px 8px rgba(15,23,42,0.06); }}
  .chart-svg {{ width: 100%; height: auto; display: block; }}
  .ctitle {{ font-size: 13px; font-weight: 700; fill: #0f172a; }}
  .caxis {{ font-size: 10.5px; fill: #64748b; font-weight: 600; }}
  .csub {{ font-size: 9px; fill: #94a3b8; }}
  .cval {{ font-size: 10px; font-weight: 700; }}
  .cleg {{ font-size: 10.5px; fill: #334155; font-weight: 600; }}
  .card {{ background: #fff; border-radius: 10px; padding: 18px 20px; box-shadow: 0 2px 8px rgba(15,23,42,0.06); margin-bottom: 18px; overflow-x: auto; }}
  h2 {{ margin-top: 0; font-size: 16px; }}
  table {{ width: 100%; border-collapse: collapse; font-size: 13px; }}
  th, td {{ padding: 8px 10px; border-bottom: 1px solid #e2e8f0; text-align: left; vertical-align: top; }}
  th {{ background: #f8fafc; font-weight: 700; font-size: 12px; color: #334155; white-space: nowrap; }}
  .num {{ text-align: right; font-variant-numeric: tabular-nums; white-space: nowrap; }}
  .desc {{ font-size: 11.5px; color: #475569; margin-top: 3px; max-width: 380px; }}
  .muted {{ font-size: 11px; color: #64748b; }}
  .badge {{ display: inline-block; padding: 2px 8px; border-radius: 999px; font-size: 11px; font-weight: 700; }}
  .st-base {{ background: #e2e8f0; color: #334155; }}
  .st-keep {{ background: #dcfce7; color: #166534; }}
  .st-rev {{ background: #fee2e2; color: #991b1b; }}
  .delta-good {{ color: #15803d; font-weight: 700; font-size: 11.5px; }}
  .delta-bad {{ color: #dc2626; font-weight: 700; font-size: 11.5px; }}
  .delta-flat {{ color: #64748b; font-size: 11.5px; }}
  a {{ color: #174ea6; text-decoration: none; font-weight: 600; }}
  a:hover {{ text-decoration: underline; }}
</style>
</head>
<body>
  <header>
    <h1>Optimization Hill-Climb — Live Visual Progress</h1>
    <div class="meta">Iterations logged: <strong>{len(records)}</strong> &middot; Latest: <code>{html.escape(str(latest['iter_id']))}</code> ({html.escape(str(latest['timestamp']))}) &middot; Best: <strong>{best['prof_rps']:,.1f} RPS</strong></div>
  </header>
  <div class="kpi-grid">{kpi_html}</div>
  <div class="charts-grid">
    <div class="chart-card">{chart_rps}</div>
    <div class="chart-card">{chart_lat}</div>
    <div class="chart-card">{chart_cpu}</div>
    <div class="chart-card">{chart_sys}</div>
    {chart_tmpfs}
  </div>
  <section class="card">
    <h2>Iteration-by-Iteration Telemetry &amp; Visual Drill-Down</h2>
    <table>
      <thead>
        <tr>
          <th>Iter</th>
          <th>Status</th>
          <th>Optimization Hypothesis &amp; Changes</th>
          <th class="num">4c Profile RPS</th>
          <th class="num">Client p50 / p99 (&micro;s)</th>
          <th class="num">sink_flush p50</th>
          <th class="num">req / json p50</th>
          <th class="num">CPU / sys</th>
          <th class="num">Fast 1c/2c/4c</th>
          <th class="num">Tmpfs 1c/2c/4c</th>
          <th>Visuals</th>
        </tr>
      </thead>
      <tbody>{''.join(rows_html)}</tbody>
    </table>
  </section>
</body>
</html>
"""
    out_html.parent.mkdir(parents=True, exist_ok=True)
    out_html.write_text(doc, encoding="utf-8")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--run-dir", type=Path, required=True)
    ap.add_argument("--iter-id", required=True)
    ap.add_argument("--label", required=True)
    ap.add_argument("--summary", required=True)
    ap.add_argument("--status", default="KEEP", choices=["BASELINE", "KEEP", "REVERT"])
    ap.add_argument("--tmpfs-dir", type=Path, default=None)
    ap.add_argument("--log-jsonl", type=Path, default=Path("results/hillclimb/progress_log.jsonl"))
    ap.add_argument("--out-html", type=Path, default=Path("results/hillclimb/progress_dashboard.html"))
    args = ap.parse_args()

    rec = extract_run_metrics(
        args.run_dir,
        iter_id=args.iter_id,
        label=args.label,
        summary=args.summary,
        status=args.status,
        tmpfs_dir=args.tmpfs_dir,
    )
    records = upsert_records(args.log_jsonl, rec)
    render_dashboard(records, args.out_html)
    print(
        f"Logged {rec['iter_id']} ({rec['status']}): {rec['prof_rps']:,.1f} RPS, "
        f"p50={rec['p50_us']:,.0f} us, p99={rec['p99_us']:,.0f} us, "
        f"sink_flush_p50={rec['sink_flush_p50_us']:,.1f} us, "
        f"req_p50={rec['req_p50_us']:.2f} us -> {args.out_html}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
