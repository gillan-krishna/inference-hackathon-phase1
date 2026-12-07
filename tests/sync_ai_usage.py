#!/usr/bin/env python3
"""Reconcile AI token usage from native transcripts/*.jsonl files.

Scans transcripts/*.jsonl, parses every JSON line, aggregates input_tokens,
output_tokens, cache_read_tokens, and cache_write_tokens by model ID and per
file, and prints Markdown and/or JSON reconciliation tables for AI_USAGE.md
and transcripts/usage/.
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path
from typing import Any

TOKEN_KEYS = frozenset({
    "input_tokens",
    "output_tokens",
    "cache_read_tokens",
    "cache_write_tokens",
    "cache_read_input_tokens",
    "cache_creation_input_tokens",
    "cached_input_tokens",
    "prompt_tokens",
    "completion_tokens",
})


def to_int(value: Any) -> int:
    """Convert a JSON numeric value to int, returning 0 for non-numbers."""
    if isinstance(value, bool):
        return 0
    if isinstance(value, (int, float)):
        return int(value)
    return 0


def new_counters() -> dict[str, int]:
    """Return a zeroed token counter dictionary."""
    return {
        "records": 0,
        "input_tokens": 0,
        "output_tokens": 0,
        "cache_read_tokens": 0,
        "cache_write_tokens": 0,
    }


def add_counters(dst: dict[str, int], src: dict[str, int]) -> None:
    """Accumulate token counters from src into dst."""
    for key in (
        "records",
        "input_tokens",
        "output_tokens",
        "cache_read_tokens",
        "cache_write_tokens",
    ):
        dst[key] += src[key]


def extract_model(record: dict[str, Any]) -> str | None:
    """Extract a model ID string from common transcript JSONL locations."""
    candidates: list[Any] = [record.get("model")]
    for parent_key in ("message", "metadata", "payload", "response"):
        parent = record.get(parent_key)
        if isinstance(parent, dict):
            candidates.append(parent.get("model"))
            nested_msg = parent.get("message")
            if isinstance(nested_msg, dict):
                candidates.append(nested_msg.get("model"))
    for candidate in candidates:
        if isinstance(candidate, str) and candidate.strip():
            return candidate.strip()
    return None


def find_usage_dict(record: dict[str, Any]) -> dict[str, Any] | None:
    """Locate the first token-usage mapping in a parsed JSONL line."""
    msg = record.get("message")
    if isinstance(msg, dict) and isinstance(msg.get("usage"), dict):
        return msg["usage"]
    for key in ("usage", "token_usage"):
        if isinstance(record.get(key), dict):
            return record[key]
    if any(key in record for key in TOKEN_KEYS):
        return record

    queue: list[Any] = [
        val for val in record.values() if isinstance(val, (dict, list))
    ]
    while queue:
        cur = queue.pop(0)
        if isinstance(cur, dict):
            if any(key in cur for key in TOKEN_KEYS):
                return cur
            for val in cur.values():
                if isinstance(val, (dict, list)):
                    queue.append(val)
        elif isinstance(cur, list):
            for item in cur:
                if isinstance(item, (dict, list)):
                    queue.append(item)
    return None


def parse_usage(usage: dict[str, Any]) -> dict[str, int]:
    """Normalize token fields from a usage dictionary."""
    raw_in = usage.get("input_tokens")
    if raw_in is None:
        raw_in = usage.get("prompt_tokens")

    raw_out = usage.get("output_tokens")
    if raw_out is None:
        raw_out = usage.get("completion_tokens")

    raw_cache_read = usage.get("cache_read_tokens")
    if raw_cache_read is None:
        raw_cache_read = usage.get("cache_read_input_tokens")
    if raw_cache_read is None:
        raw_cache_read = usage.get("cached_input_tokens")
    if raw_cache_read is None and isinstance(usage.get("input_tokens_details"), dict):
        raw_cache_read = usage["input_tokens_details"].get("cached_tokens")

    raw_cache_write = usage.get("cache_write_tokens")
    if raw_cache_write is None:
        raw_cache_write = usage.get("cache_creation_input_tokens")

    return {
        "records": 1,
        "input_tokens": to_int(raw_in),
        "output_tokens": to_int(raw_out),
        "cache_read_tokens": to_int(raw_cache_read),
        "cache_write_tokens": to_int(raw_cache_write),
    }


def scan_transcripts(transcripts_dir: Path) -> dict[str, Any]:
    """Scan transcripts/*.jsonl and aggregate usage by model and by file."""
    files = sorted(transcripts_dir.glob("*.jsonl")) if transcripts_dir.is_dir() else []

    totals = new_counters()
    by_model_raw: dict[str, dict[str, Any]] = {}
    by_file: list[dict[str, Any]] = []

    for path in files:
        rel_path = path.as_posix()
        file_counts = new_counters()
        file_models: set[str] = set()
        line_count = 0
        last_model: str | None = None

        with path.open("r", encoding="utf-8") as fh:
            for lineno, raw_line in enumerate(fh, start=1):
                stripped = raw_line.strip()
                if not stripped:
                    continue
                line_count += 1
                try:
                    record = json.loads(stripped)
                except json.JSONDecodeError as exc:
                    raise ValueError(f"{rel_path}:{lineno}: invalid JSON: {exc}") from exc
                if not isinstance(record, dict):
                    continue

                model = extract_model(record)
                if model is not None:
                    last_model = model
                effective_model = model or last_model or "unknown"

                usage_dict = find_usage_dict(record)
                if usage_dict is None:
                    continue

                parsed = parse_usage(usage_dict)
                add_counters(totals, parsed)
                add_counters(file_counts, parsed)
                file_models.add(effective_model)

                model_entry = by_model_raw.get(effective_model)
                if model_entry is None:
                    model_entry = {
                        "files": set(),
                        **new_counters(),
                    }
                    by_model_raw[effective_model] = model_entry
                model_entry["files"].add(rel_path)
                add_counters(model_entry, parsed)

        by_file.append({
            "file": rel_path,
            "lines": line_count,
            "models": sorted(file_models),
            **file_counts,
        })

    by_model: dict[str, dict[str, Any]] = {}
    for model_id in sorted(by_model_raw):
        entry = by_model_raw[model_id]
        by_model[model_id] = {
            "files": len(entry["files"]),
            "file_list": sorted(entry["files"]),
            "records": entry["records"],
            "input_tokens": entry["input_tokens"],
            "output_tokens": entry["output_tokens"],
            "cache_read_tokens": entry["cache_read_tokens"],
            "cache_write_tokens": entry["cache_write_tokens"],
        }

    return {
        "transcripts_dir": transcripts_dir.as_posix(),
        "file_count": len(files),
        "totals": totals,
        "by_model": by_model,
        "by_file": by_file,
    }


def format_markdown(report: dict[str, Any]) -> str:
    """Render Markdown reconciliation tables matching AI_USAGE.md columns."""
    lines: list[str] = []
    totals = report["totals"]

    lines.append("## Summary by Model ID")
    lines.append(
        "| Model ID | Files | Records | Input tokens | Output tokens | "
        "Cache read / write tokens |"
    )
    lines.append("|---|---:|---:|---:|---:|---:|")
    if report["by_model"]:
        for model_id, row in report["by_model"].items():
            lines.append(
                f"| `{model_id}` | {row['files']} | {row['records']} | "
                f"{row['input_tokens']} | {row['output_tokens']} | "
                f"{row['cache_read_tokens']} / {row['cache_write_tokens']} |"
            )
    else:
        lines.append("| (none) | 0 | 0 | 0 | 0 | 0 / 0 |")
    lines.append(
        f"| **Total** | **{report['file_count']}** | **{totals['records']}** | "
        f"**{totals['input_tokens']}** | **{totals['output_tokens']}** | "
        f"**{totals['cache_read_tokens']} / {totals['cache_write_tokens']}** |"
    )

    lines.append("")
    lines.append("## Per-File Breakdown")
    lines.append(
        "| Transcript file | Model ID(s) | Records | Input tokens | "
        "Output tokens | Cache read / write tokens |"
    )
    lines.append("|---|---|---:|---:|---:|---:|")
    if report["by_file"]:
        for row in report["by_file"]:
            models_str = ", ".join(f"`{m}`" for m in row["models"]) if row["models"] else "-"
            lines.append(
                f"| `{row['file']}` | {models_str} | {row['records']} | "
                f"{row['input_tokens']} | {row['output_tokens']} | "
                f"{row['cache_read_tokens']} / {row['cache_write_tokens']} |"
            )
    else:
        lines.append("| (none) | - | 0 | 0 | 0 | 0 / 0 |")
    lines.append(
        f"| **Total ({report['file_count']} files)** | - | **{totals['records']}** | "
        f"**{totals['input_tokens']}** | **{totals['output_tokens']}** | "
        f"**{totals['cache_read_tokens']} / {totals['cache_write_tokens']}** |"
    )
    return "\n".join(lines)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Aggregate token usage from transcripts/*.jsonl into Markdown/JSON."
    )
    parser.add_argument(
        "--transcripts-dir",
        type=Path,
        default=Path("transcripts"),
        help="Directory containing native *.jsonl transcripts (default: transcripts)",
    )
    parser.add_argument(
        "--format",
        choices=("both", "markdown", "json"),
        default="both",
        help="Output format printed to stdout (default: both)",
    )
    parser.add_argument(
        "--output-json",
        type=Path,
        help="Optional path to write the JSON reconciliation report",
    )
    args = parser.parse_args(argv)

    try:
        report = scan_transcripts(args.transcripts_dir)
    except ValueError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1

    json_text = json.dumps(report, indent=2) + "\n"
    if args.output_json is not None:
        args.output_json.parent.mkdir(parents=True, exist_ok=True)
        args.output_json.write_bytes(json_text.encode("utf-8"))

    if args.format in ("both", "markdown"):
        print(format_markdown(report))
    if args.format == "both":
        print()
        print("## JSON Reconciliation")
        print("```json")
        print(json_text.rstrip("\n"))
        print("```")
    elif args.format == "json":
        sys.stdout.write(json_text)

    return 0


if __name__ == "__main__":
    sys.exit(main())
