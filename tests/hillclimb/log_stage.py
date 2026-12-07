#!/usr/bin/env python3
"""Log competition optimization stage metrics and generate graphable logs.

Reads a hillclimb run directory (`report.json`, `baseline-{1,2,4}c.json`, and
optional `clean_{1,2,4}c.json`), upserts stage records into
`results/stages/stage_metrics.jsonl` and `results/stages/stage_metrics.csv`,
and regenerates `docs/optimization-stages-log.md` with Mermaid `xychart-beta`
charts, deltas tables, and per-stage change details.
"""

from __future__ import annotations

import argparse
import csv
import json
import math
import re
import sys
from pathlib import Path
from typing import Any


CSV_FIELDS = [
    "stage_id",
    "stage_slug",
    "stage_title",
    "timestamp",
    "git_sha",
    "run_id",
    "mode",
    "phase1_composite",
    "should_passed",
    "all_gates_pass",
    "fast_1c_rps",
    "fast_1c_p50_ms",
    "fast_1c_p99_ms",
    "fast_2c_rps",
    "fast_2c_p50_ms",
    "fast_2c_p99_ms",
    "fast_4c_rps",
    "fast_4c_p50_ms",
    "fast_4c_p99_ms",
    "clean_1c_rps",
    "clean_1c_p50_ms",
    "clean_1c_p99_ms",
    "clean_2c_rps",
    "clean_2c_p50_ms",
    "clean_2c_p99_ms",
    "clean_4c_rps",
    "clean_4c_p50_ms",
    "clean_4c_p99_ms",
    "proj_8c_rps",
    "syscalls_per_req",
    "rng_syscalls_per_req",
    "write_per_req",
    "pread64_per_req",
    "mprotect_calls",
    "worker_cpu_skew_ratio",
    "rss_mib",
    "cgroup_peak_mib",
    "binary_size_bytes",
    "modified",
    "modified_files",
]


def stage_sort_key(stage_id: str) -> tuple[int, int, str]:
    match = re.match(r"^[Ss](\d+)(.*)$", stage_id.strip())
    if match:
        return (0, int(match.group(1)), match.group(2))
    return (1, 0, stage_id)


def load_json(path: Path) -> dict[str, Any] | None:
    if not path.is_file():
        return None
    with path.open("r", encoding="utf-8") as fh:
        return json.load(fh)


def rround(val: Any, digits: int = 2) -> float | None:
    if val is None or isinstance(val, bool):
        return None
    try:
        num = float(val)
    except (TypeError, ValueError):
        return None
    if math.isnan(num) or math.isinf(num):
        return None
    return round(num, digits)


def us_to_ms(us: Any) -> float | None:
    if us is None:
        return None
    try:
        return round(float(us) / 1000.0, 2)
    except (TypeError, ValueError):
        return None


def compute_all_gates_pass(gates: dict[str, Any]) -> bool | None:
    if not gates:
        return None
    required_keys = (
        "rulecheck_pass",
        "fanalyzer_pass",
        "asan_pass",
        "conformance_must_pass",
        "error_rate_pass",
        "nginx_20pct_gate",
    )
    for key in required_keys:
        if gates.get(key) is False:
            return False
    for opt_key in ("legacy_pass", "slow_pass", "sigkill_pass"):
        if gates.get(opt_key) is False:
            return False
    return all(gates.get(key) is True for key in required_keys)


def infer_mode(run_dir: Path, report: dict[str, Any]) -> str:
    meta = report.get("meta") or {}
    if meta.get("mode"):
        return str(meta["mode"])
    name = run_dir.name
    for suffix in ("full-gate", "cold-io", "fast", "sanitize", "profile-only"):
        if name.endswith(f"-{suffix}"):
            return suffix
    return "unknown"


def load_clean_metrics(run_dir: Path) -> dict[str, Any]:
    out: dict[str, Any] = {
        "clean_1c_rps": None,
        "clean_1c_p50_ms": None,
        "clean_1c_p99_ms": None,
        "clean_2c_rps": None,
        "clean_2c_p50_ms": None,
        "clean_2c_p99_ms": None,
        "clean_4c_rps": None,
        "clean_4c_p50_ms": None,
        "clean_4c_p99_ms": None,
        "proj_8c_rps": None,
    }
    per_core_proj: list[float] = []
    for cores in (1, 2, 4):
        data = load_json(run_dir / f"clean_{cores}c.json")
        if not data:
            continue
        rps = rround(data.get("throughput_rps"), 1)
        lat = data.get("latency_us") or {}
        out[f"clean_{cores}c_rps"] = rps
        out[f"clean_{cores}c_p50_ms"] = us_to_ms(lat.get("p50"))
        out[f"clean_{cores}c_p99_ms"] = us_to_ms(lat.get("p99"))
        if rps is not None:
            per_core_proj.append((rps / float(cores)) * 8.0)
    if per_core_proj:
        out["proj_8c_rps"] = round(max(per_core_proj), 1)
    return out


def build_baseline_record(run_dir: Path, report: dict[str, Any]) -> dict[str, Any]:
    per_core = report.get("per_core") or {}
    rec: dict[str, Any] = {field: None for field in CSV_FIELDS}
    rec["stage_id"] = "S0"
    rec["stage_slug"] = "S0-nginx"
    rec["stage_title"] = "Stock nginx HTTP/3 baseline"
    rec["timestamp"] = report.get("timestamp", "")
    rec["git_sha"] = (report.get("meta") or {}).get("git_sha", "")
    rec["run_id"] = run_dir.name
    rec["mode"] = infer_mode(run_dir, report)
    rec["phase1_composite"] = 1.0
    rec["modified"] = "Stock nginx HTTP/3 baseline container (starter-baseline-nginx:h3)"
    rec["modified_files"] = "nginx/ (reference image)"

    for cores in ("1", "2", "4"):
        base_json = load_json(run_dir / f"baseline-{cores}c.json")
        if base_json:
            lat = base_json.get("latency_us") or {}
            rec[f"fast_{cores}c_rps"] = rround(base_json.get("throughput_rps"), 1)
            rec[f"fast_{cores}c_p50_ms"] = us_to_ms(lat.get("p50"))
            rec[f"fast_{cores}c_p99_ms"] = us_to_ms(lat.get("p99"))
        elif cores in per_core:
            pc = per_core[cores] or {}
            rec[f"fast_{cores}c_rps"] = rround(pc.get("base_rps"), 1)
            rec[f"fast_{cores}c_p50_ms"] = us_to_ms(pc.get("base_p50_us"))
            rec[f"fast_{cores}c_p99_ms"] = us_to_ms(pc.get("base_p99_us"))
    return rec


def build_candidate_record(
    run_dir: Path,
    report: dict[str, Any],
    args: argparse.Namespace,
) -> dict[str, Any]:
    per_core = report.get("per_core") or {}
    syscalls = report.get("syscalls") or {}
    raw_counts = syscalls.get("raw_counts") or {}
    telemetry = report.get("telemetry") or {}
    gates = report.get("gates") or {}
    conf = report.get("conformance") or {}
    scores = report.get("scores") or {}

    requests_ok = syscalls.get("requests_ok") or 0
    getpid_cnt = int(raw_counts.get("getpid", 0) or 0)
    getrandom_cnt = int(raw_counts.get("getrandom", 0) or 0)
    rng_per_req: float | None = None
    mprotect_cnt: int | None = None
    if requests_ok:
        rng_per_req = round(float(getpid_cnt + getrandom_cnt) / float(requests_ok), 4)
        mprotect_cnt = int(raw_counts.get("mprotect", 0) or 0)

    binary_size: int | None = None
    if args.binary:
        bin_path = Path(args.binary)
        if bin_path.is_file():
            binary_size = bin_path.stat().st_size

    git_sha = args.git_sha or (report.get("meta") or {}).get("git_sha", "")
    stage_title = args.stage_title or args.stage_slug

    rec: dict[str, Any] = {
        "stage_id": args.stage_id,
        "stage_slug": args.stage_slug,
        "stage_title": stage_title,
        "timestamp": report.get("timestamp", ""),
        "git_sha": git_sha,
        "run_id": run_dir.name,
        "mode": infer_mode(run_dir, report),
        "phase1_composite": rround(scores.get("phase1_composite"), 5),
        "should_passed": conf.get("should_passed"),
        "all_gates_pass": compute_all_gates_pass(gates),
        "fast_1c_rps": None,
        "fast_1c_p50_ms": None,
        "fast_1c_p99_ms": None,
        "fast_2c_rps": None,
        "fast_2c_p50_ms": None,
        "fast_2c_p99_ms": None,
        "fast_4c_rps": None,
        "fast_4c_p50_ms": None,
        "fast_4c_p99_ms": None,
        "syscalls_per_req": rround(syscalls.get("total_syscalls_per_req"), 4),
        "rng_syscalls_per_req": rng_per_req,
        "write_per_req": rround(syscalls.get("write_per_req"), 4),
        "pread64_per_req": rround(syscalls.get("pread64_per_req"), 4),
        "mprotect_calls": mprotect_cnt,
        "worker_cpu_skew_ratio": rround(telemetry.get("worker_cpu_skew_ratio"), 2),
        "rss_mib": rround(telemetry.get("rss_mib"), 2),
        "cgroup_peak_mib": rround(telemetry.get("cgroup_peak_mib"), 2),
        "binary_size_bytes": binary_size,
        "modified": args.stage_modified or "",
        "modified_files": args.stage_files or "",
    }

    for cores in ("1", "2", "4"):
        pc = per_core.get(cores) or {}
        rec[f"fast_{cores}c_rps"] = rround(pc.get("cand_rps"), 1)
        rec[f"fast_{cores}c_p50_ms"] = us_to_ms(pc.get("cand_p50_us"))
        rec[f"fast_{cores}c_p99_ms"] = us_to_ms(pc.get("cand_p99_us"))

    rec.update(load_clean_metrics(run_dir))
    return rec


def upsert_jsonl(jsonl_path: Path, new_records: list[dict[str, Any]]) -> list[dict[str, Any]]:
    by_id: dict[str, dict[str, Any]] = {}
    if jsonl_path.is_file():
        with jsonl_path.open("r", encoding="utf-8") as fh:
            for line in fh:
                stripped = line.strip()
                if not stripped:
                    continue
                obj = json.loads(stripped)
                sid = str(obj.get("stage_id", "")).strip()
                if sid:
                    by_id[sid] = obj

    for rec in new_records:
        by_id[str(rec["stage_id"])] = rec

    ordered = sorted(by_id.values(), key=lambda r: stage_sort_key(str(r["stage_id"])))
    jsonl_path.parent.mkdir(parents=True, exist_ok=True)
    with jsonl_path.open("w", encoding="utf-8", newline="\n") as fh:
        for rec in ordered:
            fh.write(json.dumps(rec, separators=(",", ":")) + "\n")
    return ordered


def write_csv(csv_path: Path, records: list[dict[str, Any]]) -> None:
    csv_path.parent.mkdir(parents=True, exist_ok=True)
    with csv_path.open("w", encoding="utf-8", newline="\n") as fh:
        writer = csv.DictWriter(fh, fieldnames=CSV_FIELDS, lineterminator="\n")
        writer.writeheader()
        for rec in records:
            row = {k: ("" if rec.get(k) is None else rec.get(k)) for k in CSV_FIELDS}
            writer.writerow(row)


def fmt_num(val: Any, suffix: str = "", digits: int = 1) -> str:
    if val is None or val == "":
        return "—"
    if isinstance(val, int):
        return f"{val:,}{suffix}"
    try:
        num = float(val)
    except (TypeError, ValueError):
        return str(val)
    if digits == 0:
        return f"{int(round(num)):,}{suffix}"
    return f"{num:,.{digits}f}{suffix}"


def fmt_delta_pct(curr: Any, prev: Any, lower_is_better: bool = False) -> str:
    if curr is None or prev is None:
        return "—"
    try:
        c = float(curr)
        p = float(prev)
    except (TypeError, ValueError):
        return "—"
    if p == 0.0:
        return "—"
    pct = ((c - p) / p) * 100.0
    sign = "+" if pct > 0 else ""
    if lower_is_better:
        tag = "better" if pct < 0 else ("worse" if pct > 0 else "flat")
    else:
        tag = "better" if pct > 0 else ("worse" if pct < 0 else "flat")
    return f"{sign}{pct:.1f}% ({tag})"


def chart_upper_bound(values: list[float], floor: float = 10.0) -> float:
    peak = max([v for v in values if v is not None] or [0.0])
    if peak <= 0.0:
        return floor
    padded = peak * 1.15
    if padded >= 10000:
        return float(math.ceil(padded / 5000.0) * 5000)
    if padded >= 1000:
        return float(math.ceil(padded / 500.0) * 500)
    if padded >= 100:
        return float(math.ceil(padded / 25.0) * 25)
    if padded >= 10:
        return float(math.ceil(padded / 5.0) * 5)
    return round(math.ceil(padded * 10.0) / 10.0, 1)


def mermaid_x_labels(records: list[dict[str, Any]]) -> str:
    return ", ".join(f'"{r["stage_slug"]}"' for r in records)


def mermaid_series(records: list[dict[str, Any]], key: str, default: float = 0.0) -> str:
    vals: list[str] = []
    for r in records:
        v = r.get(key)
        vals.append(str(default if v is None else v))
    return ", ".join(vals)


def render_stages_markdown(records: list[dict[str, Any]]) -> str:
    lines: list[str] = [
        "# Optimization Stages Log & Performance Graphs",
        "",
        "Auto-generated by `tests/hillclimb/log_stage.py` from `results/stages/stage_metrics.jsonl`.",
        "Raw tabular exports live in `results/stages/stage_metrics.csv` and `results/stages/stage_metrics.jsonl`.",
        "",
        "---",
        "",
        "## 1. Stage Progression Summary Table",
        "",
        "| Stage | Title / Slug | Git SHA | Mode | 1c Fast RPS | 2c Fast RPS | 4c Fast RPS | 4c Clean RPS | 8c Proj RPS | 4c p50 (ms) | 4c p99 (ms) | Composite | Gates |",
        "|---|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---|",
    ]

    for r in records:
        gates_str = "ref" if r["stage_id"] == "S0" else ("PASS" if r.get("all_gates_pass") else "FAIL")
        sha = (r.get("git_sha") or "—")[:7]
        lines.append(
            f"| `{r['stage_id']}` | `{r['stage_slug']}` | `{sha}` | `{r.get('mode', '—')}` "
            f"| {fmt_num(r.get('fast_1c_rps'))} | {fmt_num(r.get('fast_2c_rps'))} | {fmt_num(r.get('fast_4c_rps'))} "
            f"| {fmt_num(r.get('clean_4c_rps'))} | {fmt_num(r.get('proj_8c_rps'))} "
            f"| {fmt_num(r.get('fast_4c_p50_ms'), digits=2)} | {fmt_num(r.get('fast_4c_p99_ms'), digits=2)} "
            f"| {fmt_num(r.get('phase1_composite'), digits=2)}x | {gates_str} |"
        )

    lines.extend([
        "",
        "---",
        "",
        "## 2. Stage-over-Stage Deltas & Syscall Profile",
        "",
        "| Stage | Delta 4c Fast RPS (vs prev) | Delta 4c p99 (vs prev) | Syscalls/req | RNG/req | `write`/req | `pread64`/req | `mprotect` | Worker Skew | Peak cgroup (MiB) |",
        "|---|---|---|---:|---:|---:|---:|---:|---:|---:|",
    ])

    prev_rec: dict[str, Any] | None = None
    for r in records:
        d_rps = fmt_delta_pct(r.get("fast_4c_rps"), prev_rec.get("fast_4c_rps") if prev_rec else None, lower_is_better=False)
        d_p99 = fmt_delta_pct(r.get("fast_4c_p99_ms"), prev_rec.get("fast_4c_p99_ms") if prev_rec else None, lower_is_better=True)
        lines.append(
            f"| `{r['stage_id']}` | {d_rps} | {d_p99} "
            f"| {fmt_num(r.get('syscalls_per_req'), digits=4)} | {fmt_num(r.get('rng_syscalls_per_req'), digits=4)} "
            f"| {fmt_num(r.get('write_per_req'), digits=4)} | {fmt_num(r.get('pread64_per_req'), digits=4)} "
            f"| {fmt_num(r.get('mprotect_calls'), digits=0)} | {fmt_num(r.get('worker_cpu_skew_ratio'), digits=1)}x "
            f"| {fmt_num(r.get('cgroup_peak_mib'), digits=2)} |"
        )
        prev_rec = r

    cand_records = [r for r in records if r["stage_id"] != "S0"]
    all_fast_vals = [
        float(r[k])
        for r in records
        for k in ("fast_1c_rps", "fast_2c_rps", "fast_4c_rps")
        if r.get(k) is not None
    ]
    fast_ymax = int(chart_upper_bound(all_fast_vals, floor=5000.0))

    clean_records = cand_records if cand_records else records
    clean_vals = [
        float(r[k])
        for r in clean_records
        for k in ("clean_2c_rps", "clean_4c_rps", "proj_8c_rps")
        if r.get(k) is not None
    ] + [63000.0]
    clean_ymax = int(chart_upper_bound(clean_vals, floor=70000.0))

    lat_records = cand_records if cand_records else records
    lat_vals = [
        float(r[k])
        for r in lat_records
        for k in ("fast_4c_p50_ms", "fast_4c_p99_ms", "clean_4c_p99_ms")
        if r.get(k) is not None
    ]
    lat_ymax = int(chart_upper_bound(lat_vals, floor=30.0))

    sys_records = cand_records if cand_records else records
    sys_vals = [
        float(r[k])
        for r in sys_records
        for k in ("syscalls_per_req", "rng_syscalls_per_req", "write_per_req", "pread64_per_req")
        if r.get(k) is not None
    ]
    sys_ymax = chart_upper_bound(sys_vals, floor=1.2)

    lines.extend([
        "",
        "---",
        "",
        "## 3. Visual Graphs (Generated from Stage Metrics)",
        "",
        "### Graph 1: Fast-Mode Throughput Across Core Counts (`1c / 2c / 4c` RPS)",
        "```mermaid",
        "xychart-beta",
        '    title "Fast-Mode Throughput by Stage (RPS)"',
        f"    x-axis [{mermaid_x_labels(records)}]",
        f'    y-axis "Throughput RPS" 0 --> {fast_ymax}',
        f"    bar [{mermaid_series(records, 'fast_4c_rps')}]",
        f"    line [{mermaid_series(records, 'fast_2c_rps')}]",
        f"    line [{mermaid_series(records, 'fast_1c_rps')}]",
        "```",
        "",
        "### Graph 2: Clean Zero-Slow 4-Core RPS vs. 8-Core Projection (C17 Stages)",
        "```mermaid",
        "xychart-beta",
        '    title "Clean 4c RPS vs. 8-Core Projected RPS"',
        f"    x-axis [{mermaid_x_labels(clean_records)}]",
        f'    y-axis "Throughput RPS" 0 --> {clean_ymax}',
        f"    bar [{mermaid_series(clean_records, 'proj_8c_rps')}]",
        f"    line [{mermaid_series(clean_records, 'clean_4c_rps')}]",
        f"    line [{mermaid_series(clean_records, 'clean_2c_rps')}]",
        "```",
        "",
        "### Graph 3: 4-Core Latency Reduction (`p50` & `p99` ms, C17 Stages)",
        "```mermaid",
        "xychart-beta",
        '    title "4-Core Tail & Median Latency by Stage (ms)"',
        f"    x-axis [{mermaid_x_labels(lat_records)}]",
        f'    y-axis "Latency ms" 0 --> {lat_ymax}',
        f"    bar [{mermaid_series(lat_records, 'fast_4c_p99_ms')}]",
        f"    line [{mermaid_series(lat_records, 'fast_4c_p50_ms')}]",
        "```",
        "",
        "### Graph 4: 4-Core Syscall Efficiency (`total`, `rng`, `write`, `pread64` per req)",
        "```mermaid",
        "xychart-beta",
        '    title "Syscalls per Request by Stage"',
        f"    x-axis [{mermaid_x_labels(sys_records)}]",
        f'    y-axis "Syscalls per Request" 0 --> {sys_ymax}',
        f"    bar [{mermaid_series(sys_records, 'syscalls_per_req')}]",
        f"    line [{mermaid_series(sys_records, 'rng_syscalls_per_req')}]",
        f"    line [{mermaid_series(sys_records, 'write_per_req')}]",
        f"    line [{mermaid_series(sys_records, 'pread64_per_req')}]",
        "```",
        "",
        "---",
        "",
        "## 4. Per-Stage Modification Log",
        "",
    ])

    for r in records:
        lines.append(f"### `{r['stage_id']}` — {r.get('stage_title') or r['stage_slug']}")
        lines.append(f"- **Run ID:** `{r.get('run_id', '—')}` (`mode={r.get('mode', '—')}`, `sha={(r.get('git_sha') or '—')[:12]}`)")
        if r.get("binary_size_bytes"):
            mib = float(r["binary_size_bytes"]) / (1024.0 * 1024.0)
            lines.append(f"- **Binary Size:** `{r['binary_size_bytes']:,}` bytes (`{mib:.2f} MiB`)")
        if r.get("modified"):
            lines.append(f"- **What Was Modified:** {r['modified']}")
        if r.get("modified_files"):
            lines.append(f"- **Files Touched:** `{r['modified_files']}`")
        lines.append(
            f"- **Achieved Snapshot:** 4c fast `{fmt_num(r.get('fast_4c_rps'))}` RPS "
            f"(`p50={fmt_num(r.get('fast_4c_p50_ms'), digits=2)} ms`, `p99={fmt_num(r.get('fast_4c_p99_ms'), digits=2)} ms`), "
            f"clean 4c `{fmt_num(r.get('clean_4c_rps'))}` RPS, "
            f"8c proj `{fmt_num(r.get('proj_8c_rps'))}` RPS, "
            f"skew `{fmt_num(r.get('worker_cpu_skew_ratio'), digits=1)}x`"
        )
        lines.append("")

    return "\n".join(lines).rstrip() + "\n"


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="Log a hillclimb stage into results/stages and docs/optimization-stages-log.md")
    parser.add_argument("--run-dir", required=True, help="Path to results/hillclimb/runs/<run-id>")
    parser.add_argument("--stage-id", required=True, help="Stage ID such as S1, S2, S3")
    parser.add_argument("--stage-slug", required=True, help="Short slug such as S1-c17-base")
    parser.add_argument("--stage-title", default="", help="Human-readable stage title")
    parser.add_argument("--stage-modified", default="", help="Summary of changes in this stage")
    parser.add_argument("--stage-files", default="", help="Comma-separated list of modified files")
    parser.add_argument("--git-sha", default="", help="Git commit SHA override")
    parser.add_argument("--binary", default="", help="Path to compiled server binary for size measurement")
    parser.add_argument("--seed-baseline", action="store_true", help="Also upsert S0-nginx from baseline-{1,2,4}c.json")
    parser.add_argument("--stages-dir", default="", help="Output directory for stage_metrics.{jsonl,csv}")
    parser.add_argument("--doc-path", default="", help="Output path for optimization-stages-log.md")
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    run_dir = Path(args.run_dir).resolve()
    report = load_json(run_dir / "report.json")
    if not report:
        print(f"ERROR: missing report.json in {run_dir}", file=sys.stderr)
        return 1

    repo_root = Path(__file__).resolve().parents[2]
    stages_dir = Path(args.stages_dir) if args.stages_dir else (repo_root / "results" / "stages")
    doc_path = Path(args.doc_path) if args.doc_path else (repo_root / "docs" / "optimization-stages-log.md")

    to_upsert: list[dict[str, Any]] = []
    if args.seed_baseline:
        to_upsert.append(build_baseline_record(run_dir, report))
    to_upsert.append(build_candidate_record(run_dir, report, args))

    jsonl_path = stages_dir / "stage_metrics.jsonl"
    csv_path = stages_dir / "stage_metrics.csv"
    records = upsert_jsonl(jsonl_path, to_upsert)
    write_csv(csv_path, records)

    doc_path.parent.mkdir(parents=True, exist_ok=True)
    with doc_path.open("w", encoding="utf-8", newline="\n") as fh:
        fh.write(render_stages_markdown(records))

    print(f"Logged {len(to_upsert)} stage(s) into {jsonl_path}, {csv_path}, and {doc_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
