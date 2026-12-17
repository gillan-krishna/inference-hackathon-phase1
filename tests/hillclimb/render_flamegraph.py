#!/usr/bin/env python3
"""Zero-dependency FlameGraph, Differential FlameGraph, and Bottleneck Visual Renderer.

Consumes `perf script -F +pid` output (on-CPU software `cpu-clock` or bare-metal PMU events
like `cycles`, `LLC-load-misses`, `branch-misses`, `dTLB-load-misses`) and produces:
  1. Collapsed folded stack files (`*.folded.txt`)
  2. Interactive clickable/zoomable/searchable FlameGraph SVGs (`cpu_flamegraph.svg`, etc.)
  3. Differential FlameGraph SVGs (`cpu_diff.svg`: red = regression, blue = speedup)
  4. Unified local HTML visual dashboard (`bottleneck_view.html`) combining:
     - Executive KPI strip (Throughput, Client vs Server Latency Gap + Tier-2 qlog trigger,
       CPU utilization, context switches, bare-metal PMU IPC/TMA)
     - On-CPU subsystem breakdown bar & top functions (Self vs Inclusive %)
     - Non-double-counted Wall-Clock Stage breakdown (Exclusive/Self vs Inclusive, batch sizes)
     - Dedicated Startup breakdown (Phase 2 120s budget ready)
     - Per-Worker utilization & skew breakdown
     - Per-Model closed-loop pile-up attribution
     - Syscall latency & rate table (from strace)
     - Embedded interactive FlameGraphs + Firefox Profiler / Perfetto quick-open pointers
"""

import argparse
import collections
import html
import json
import re
import sys
from pathlib import Path

# Match perf script sample header lines, e.g.:
#   server-prof 1234/1235 12345.678901:    1001001 cpu-clock:
#   server-prof  1234 12345.678901: 123456 cycles:pp:
SAMPLE_HDR_RE = re.compile(
    r"^\s*(?P<comm>.+?)\s+(?P<pid>\d+(?:/\d+)?)\s+(?:\[\d+\]\s+)?(?P<ts>[\d.]+):\s+"
    r"(?:(?P<period>\d+)\s+)?(?P<event>[^\s:]+(?::[^\s:]+)*):"
)

# Match stack frame lines indented with tab/spaces:
#   7f1234567890 parse_infer_request+0x42 (/work/build/server-prof)
FRAME_RE = re.compile(
    r"^\s+(?P<ip>[0-9a-fA-F]+)\s+(?P<sym>.+?)\s+\((?P<dso>[^)]+)\)\s*$"
)

# Stage nesting tree for accurate non-double-counted Exclusive (Self) vs Inclusive shares.
STAGE_CHILDREN: dict[str, tuple[str, ...]] = {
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
TOP_LEVEL_ACTIVE_STAGES: tuple[str, ...] = (
    "rx_recvmmsg",
    "rx_quic_h3",
    "sink_flush",
    "tx_flush_dirty",
    "timer_expire",
)
STAGE_PARENT: dict[str, str] = {
    child: parent for parent, children in STAGE_CHILDREN.items() for child in children
}
STAGE_ARG_LABELS: dict[str, str] = {
    "rx_recvmmsg": "pkts/call",
    "rx_quic_h3": "pkts/batch",
    "tx_flush_dirty": "conns/flush",
    "sink_flush": "resps/flush",
    "sink_write_io": "bytes/write",
    "sink_writev_io": "bytes/writev",
    "sink_futex_wait": "sink_idx",
    "sink_stage": "matches/req",
    "json_parse": "req_bytes",
    "resp_format": "resp_bytes",
    "store_cold_pread": "floats/read",
    "timer_expire": "timers",
    "epoll_wait": "nfds",
    "req_total": "http_status",
    "startup_manifest": "models",
    "startup_store": "entities",
}

SUBSYSTEM_META: list[tuple[str, str, str]] = [
    ("server_c17", "Server C17 / JSON Parse", "#f26b38"),
    ("quic_h3", "QUIC / HTTP3 (ngtcp2/nghttp3)", "#4c9be8"),
    ("crypto", "Crypto / TLS (wolfSSL)", "#9b6be0"),
    ("sink_store_io", "Store / Sink / Alloc / I/O", "#e5a93c"),
    ("gbdt", "GBDT / ML Inference", "#e04f8a"),
    ("kernel", "Linux Kernel", "#52b768"),
    ("libc_other", "libc / Unwound FP / Other", "#9aa3b2"),
]


def ip_is_kernel(ip_hex: str) -> bool:
    """Return True if x86-64 instruction pointer is in canonical kernel space."""
    try:
        return int(ip_hex, 16) >= 0xFFFF800000000000
    except ValueError:
        return False


def clean_symbol(sym: str, dso: str, ip_hex: str = "") -> str:
    sym = sym.strip()
    plus = sym.rfind("+0x")
    if plus > 0:
        sym = sym[:plus]
    if sym == "[unknown]":
        if dso.startswith("[kernel") or (dso in ("", "[unknown]") and ip_is_kernel(ip_hex)):
            return "[kernel]"
        if not dso or dso == "[unknown]":
            return "[unknown:fp-unwound]"
        base = Path(dso).name if not dso.startswith("[") else dso
        return f"[unknown:{base}]"
    if dso == "[kernel.kallsyms]" or dso.startswith("[kernel"):
        return f"{sym}_[k]"
    return sym


def parse_perf_script(path: Path) -> dict[str, dict[str, int]]:
    """Return {event_name: {folded_stack: count}}."""
    events: dict[str, dict[str, int]] = collections.defaultdict(lambda: collections.defaultdict(int))
    cur_event: str | None = None
    cur_comm: str = ""
    cur_frames: list[str] = []

    def flush() -> None:
        nonlocal cur_event, cur_comm, cur_frames
        if cur_event is None:
            return
        if cur_frames:
            stack = [cur_comm] + list(reversed(cur_frames))
        else:
            stack = [cur_comm, "[no-stack]"]
        events[cur_event][";".join(stack)] += 1
        cur_event = None
        cur_comm = ""
        cur_frames = []

    with path.open("r", encoding="utf-8", errors="replace") as fh:
        for line in fh:
            if not line.strip():
                flush()
                continue
            if line[0] in (" ", "\t"):
                if cur_event is not None:
                    m = FRAME_RE.match(line)
                    if m:
                        frame = clean_symbol(m.group("sym"), m.group("dso"), m.group("ip"))
                        if frame in ("[kernel]", "[unknown:fp-unwound]") and cur_frames and cur_frames[-1] == frame:
                            continue
                        cur_frames.append(frame)
                continue
            flush()
            hm = SAMPLE_HDR_RE.match(line)
            if hm:
                cur_comm = hm.group("comm").strip()
                cur_event = hm.group("event").split(":")[0]
                cur_frames = []
        flush()
    return events


def write_folded(stacks: dict[str, int], out_path: Path) -> None:
    out_path.parent.mkdir(parents=True, exist_ok=True)
    with out_path.open("w", encoding="utf-8") as fh:
        for stack, count in sorted(stacks.items(), key=lambda kv: (-kv[1], kv[0])):
            fh.write(f"{stack} {count}\n")


def read_folded(path: Path) -> dict[str, int]:
    stacks: dict[str, int] = collections.defaultdict(int)
    if not path.is_file():
        return stacks
    with path.open("r", encoding="utf-8", errors="replace") as fh:
        for line in fh:
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            parts = line.rsplit(" ", 1)
            if len(parts) == 2 and parts[1].isdigit():
                stacks[parts[0]] += int(parts[1])
    return stacks


def classify_subsystem(name: str) -> str:
    """Classify a frame symbol into a subsystem bucket."""
    if name.endswith("_[k]") or name == "[kernel]" or "kernel" in name:
        return "kernel"
    low = name.lower()
    # Explicit Phase 1 JSON parsing / request handling BEFORE GBDT check (avoid matching "infer" in parse_infer_*)
    if any(
        k in low
        for k in (
            "parse_infer",
            "format_infer",
            "format_double",
            "scan_json",
            "json_",
            "match_sink_rules",
            "handle_infer_request",
        )
    ):
        return "server_c17"
    # Crypto / TLS (wolfSSL / wolfCrypt / AES / ChaCha / Poly1305)
    if any(
        k in low
        for k in (
            "wolfssl",
            "wolfcrypt",
            "wc_",
            "aes",
            "gcm",
            "sha",
            "chacha",
            "poly1305",
            "ecc",
            "curve25519",
            "sp_",
            "q_encrypt_cb",
            "q_decrypt_cb",
            "q_hp_mask_cb",
        )
    ):
        return "crypto"
    # QUIC / HTTP3 (ngtcp2 / nghttp3 / transport framing)
    if any(
        k in low
        for k in (
            "ngtcp2",
            "nghttp3",
            "qpack",
            "quic",
            "conn_recv_pkt",
            "conn_recv_stream",
            "conn_write_pkt",
            "conn_prepare_key_update",
            "conn_verify_dcid",
            "conn_decode_headers",
            "feed_packet_to_conn",
            "flush_dirty_conn",
            "flush_all_dirty",
            "submit_stream_response",
            "h3_",
            "q_recv_stream",
            "q_acked_stream",
        )
    ):
        return "quic_h3"
    # Store / Sink / Alloc / I/O wrappers
    if any(
        k in low
        for k in (
            "sink_",
            "store_",
            "alloc_",
            "pread",
            "write",
            "futex",
            "epoll",
            "recvmmsg",
            "sendmmsg",
            "syscall",
        )
    ):
        return "sink_store_io"
    # GBDT / ML Inference (Phase 2)
    if any(
        k in low
        for k in (
            "gbdt",
            "tree",
            "xgb",
            "lgb",
            "quickscorer",
            "predict",
            "eval_tree",
            "model_infer",
            "mph",
        )
    ):
        return "gbdt"
    # libc / pthread / unwound FP / unknown
    if any(k in low for k in ("libc", "pthread", "__gi_", "[unknown", "[no-stack]", "__vdso_")):
        return "libc_other"
    return "server_c17"


def subsystem_color(name: str) -> str:
    """Color frames by subsystem so hotspots pop visually at a glance."""
    h = 0
    for ch in name:
        h = (h * 33 + ord(ch)) & 0xFFFF
    v = h % 25
    sub = classify_subsystem(name)
    if sub == "kernel":
        return f"rgb({85 + v},{185 + (v // 2)},{95 + v})"
    if sub == "crypto":
        return f"rgb({165 + v},{115 + v},{215 + (v // 2)})"
    if sub == "quic_h3":
        return f"rgb({85 + v},{155 + v},{225 + (v // 2)})"
    if sub == "sink_store_io":
        return f"rgb({225 + (v // 2)},{175 + v},{65 + v})"
    if sub == "gbdt":
        return f"rgb({225 + (v // 2)},{85 + v},{135 + v})"
    if sub == "libc_other":
        return f"rgb({165 + (v // 2)},{170 + (v // 2)},{180 + (v // 2)})"
    return f"rgb({230 + (v // 2)},{105 + v * 2},{55 + v})"


def diff_color(delta_frac: float) -> str:
    """Red for regression (positive delta), blue for speedup (negative delta)."""
    mag = min(1.0, abs(delta_frac) * 12.0)
    if delta_frac > 0.0005:
        g = int(235 - 165 * mag)
        b = int(235 - 175 * mag)
        return f"rgb(245,{g},{b})"
    if delta_frac < -0.0005:
        r = int(235 - 165 * mag)
        g = int(235 - 125 * mag)
        return f"rgb({r},{g},245)"
    return "rgb(230,230,230)"


def build_frame_rects(
    stacks: dict[str, int],
    base_stacks: dict[str, int] | None = None,
    min_width_frac: float = 0.001,
):
    """Build merged horizontal flamegraph boxes (level, x0, width, name, count, diff_delta)."""
    total = sum(stacks.values())
    if total <= 0:
        return [], 0, 0
    base_total = sum(base_stacks.values()) if base_stacks else 0

    base_prefix: dict[tuple[str, ...], int] = collections.defaultdict(int)
    if base_stacks and base_total > 0:
        for st, cnt in base_stacks.items():
            frames = st.split(";")
            for d in range(1, len(frames) + 1):
                base_prefix[tuple(frames[:d])] += cnt

    sorted_items = sorted(stacks.items(), key=lambda kv: kv[0])
    open_frames: dict[int, tuple[str, int, int, tuple[str, ...]]] = {}
    rects = []
    max_depth = 0
    x = 0

    def close_from(depth: int) -> None:
        for d in sorted(list(open_frames.keys()), reverse=True):
            if d < depth:
                break
            name, x0, cnt, pref = open_frames.pop(d)
            if (cnt / total) >= min_width_frac:
                delta = None
                if base_stacks and base_total > 0:
                    curr_f = cnt / total
                    base_f = base_prefix.get(pref, 0) / base_total
                    delta = curr_f - base_f
                rects.append((d, x0, cnt, name, delta))

    for st, cnt in sorted_items:
        frames = ["all"] + st.split(";")
        max_depth = max(max_depth, len(frames))
        common = 0
        while common < len(frames) and common in open_frames and open_frames[common][0] == frames[common]:
            common += 1
        close_from(common)
        for d in range(common):
            name, x0, prev_cnt, pref = open_frames[d]
            open_frames[d] = (name, x0, prev_cnt + cnt, pref)
        for d in range(common, len(frames)):
            pref = tuple(frames[1 : d + 1]) if d > 0 else ()
            open_frames[d] = (frames[d], x, cnt, pref)
        x += cnt

    close_from(0)
    return rects, total, max_depth


def render_svg(
    stacks: dict[str, int],
    out_path: Path,
    title: str,
    subtitle: str = "",
    base_stacks: dict[str, int] | None = None,
    width: int = 1280,
) -> None:
    rects, total, max_depth = build_frame_rects(stacks, base_stacks=base_stacks)
    frame_h = 17
    pad_top = 66
    pad_bot = 36
    pad_x = 12
    inner_w = width - 2 * pad_x
    height = max(240, pad_top + (max_depth + 1) * frame_h + pad_bot)

    is_diff = base_stacks is not None and sum(base_stacks.values()) > 0
    legend = (
        "Red = CPU regression vs baseline | Blue = CPU speedup vs baseline"
        if is_diff
        else "Orange = server C17/JSON | Purple = wolfSSL | Blue = ngtcp2/nghttp3 | Gold = store/sink/I/O | Magenta = GBDT | Green = kernel"
    )

    out_path.parent.mkdir(parents=True, exist_ok=True)
    parts = [
        '<?xml version="1.0" standalone="no"?>',
        f'<svg version="1.1" width="{width}" height="{height}" viewBox="0 0 {width} {height}" '
        f'xmlns="http://www.w3.org/2000/svg" onload="init(evt)">',
        "<style>",
        "  text { font-family: 'Segoe UI', Menlo, Consolas, monospace; font-size: 11px; fill: #111; }",
        "  .title { font-size: 16px; font-weight: 700; }",
        "  .sub { font-size: 11px; fill: #444; }",
        "  .func_g:hover { stroke: #111; stroke-width: 0.8; cursor: pointer; }",
        "  .btn { cursor: pointer; fill: #1f4e79; font-weight: 600; }",
        "  .btn:hover { text-decoration: underline; }",
        "</style>",
        '<rect x="0" y="0" width="100%" height="100%" fill="#fafafa"/>',
        f'<text class="title" x="{width / 2:.1f}" y="22" text-anchor="middle">{html.escape(title)}</text>',
        f'<text class="sub" x="{width / 2:.1f}" y="39" text-anchor="middle">{html.escape(subtitle or legend)}</text>',
        f'<text id="details" x="{pad_x}" y="{height - 12}">Hover a frame for details; click to zoom; right-side buttons to reset or search.</text>',
        f'<text id="matched" x="{width - pad_x}" y="{height - 12}" text-anchor="end"></text>',
        f'<text class="btn" id="unzoom" x="{pad_x}" y="56" onclick="resetZoom()">Reset Zoom</text>',
        f'<text class="btn" id="search" x="{width - pad_x}" y="56" text-anchor="end" onclick="searchPrompt()">Search</text>',
        '<g id="frames">',
    ]

    if total == 0:
        parts.append(
            f'<text x="{width / 2:.1f}" y="{height / 2:.1f}" text-anchor="middle" fill="#888">'
            "No samples captured.</text>"
        )
    else:
        for depth, x0, cnt, name, delta in rects:
            fx = pad_x + (x0 / total) * inner_w
            fw = max(0.5, (cnt / total) * inner_w)
            fy = height - pad_bot - (depth + 1) * frame_h
            pct = 100.0 * cnt / total
            if is_diff and delta is not None:
                fill = diff_color(delta)
                tip = f"{name} ({cnt:,} samples, {pct:.2f}%, diff {delta * 100.0:+.2f}%)"
            else:
                fill = "rgb(215,215,215)" if depth == 0 else subsystem_color(name)
                tip = f"{name} ({cnt:,} samples, {pct:.2f}%)"

            max_chars = max(0, int((fw - 4) / 6.5))
            label = ""
            if max_chars >= 3:
                label = name if len(name) <= max_chars else (name[: max_chars - 2] + "..")

            parts.append(
                f'<g class="func_g" data-x="{x0}" data-w="{cnt}" data-d="{depth}" data-name="{html.escape(name)}" '
                f'data-tip="{html.escape(tip)}" onclick="zoom(this)" onmouseover="show(this)" onmouseout="clearTip()">'
                f"<title>{html.escape(tip)}</title>"
                f'<rect x="{fx:.2f}" y="{fy:.2f}" width="{fw:.2f}" height="{frame_h - 1}" fill="{fill}" rx="1.5" ry="1.5"/>'
                f'<text x="{fx + 3:.2f}" y="{fy + 12:.2f}">{html.escape(label)}</text>'
                "</g>"
            )

    parts.append("</g>")
    parts.append(
        f"""<script type="text/ecmascript"><![CDATA[
  var total = {max(1, total)};
  var padX = {pad_x};
  var innerW = {inner_w};
  var details, matched, groups;
  function init(evt) {{
    details = document.getElementById("details");
    matched = document.getElementById("matched");
    groups = document.getElementsByClassName("func_g");
  }}
  function show(g) {{ details.textContent = g.getAttribute("data-tip"); }}
  function clearTip() {{ details.textContent = "Hover a frame for details; click to zoom."; }}
  function zoom(target) {{
    var zx = parseFloat(target.getAttribute("data-x"));
    var zw = parseFloat(target.getAttribute("data-w"));
    var zd = parseInt(target.getAttribute("data-d"), 10);
    for (var i = 0; i < groups.length; i++) {{
      var g = groups[i];
      var x = parseFloat(g.getAttribute("data-x"));
      var w = parseFloat(g.getAttribute("data-w"));
      var d = parseInt(g.getAttribute("data-d"), 10);
      var rect = g.getElementsByTagName("rect")[0];
      var txt = g.getElementsByTagName("text")[0];
      if (d < zd) {{
        rect.setAttribute("x", padX);
        rect.setAttribute("width", innerW);
        g.style.opacity = "0.55";
        g.style.display = (x <= zx && (x + w) >= (zx + zw)) ? "" : "none";
      }} else if (x + w <= zx || x >= zx + zw) {{
        g.style.display = "none";
      }} else {{
        var nx = padX + ((x - zx) / zw) * innerW;
        var nw = Math.max(0.5, (w / zw) * innerW);
        rect.setAttribute("x", nx.toFixed(2));
        rect.setAttribute("width", nw.toFixed(2));
        txt.setAttribute("x", (nx + 3).toFixed(2));
        var name = g.getAttribute("data-name");
        var mc = Math.floor((nw - 4) / 6.5);
        txt.textContent = (mc >= 3) ? (name.length <= mc ? name : name.slice(0, mc - 2) + "..") : "";
        g.style.opacity = "1";
        g.style.display = "";
      }}
    }}
  }}
  function resetZoom() {{
    for (var i = 0; i < groups.length; i++) {{
      var g = groups[i];
      var x = parseFloat(g.getAttribute("data-x"));
      var w = parseFloat(g.getAttribute("data-w"));
      var rect = g.getElementsByTagName("rect")[0];
      var txt = g.getElementsByTagName("text")[0];
      var nx = padX + (x / total) * innerW;
      var nw = Math.max(0.5, (w / total) * innerW);
      rect.setAttribute("x", nx.toFixed(2));
      rect.setAttribute("width", nw.toFixed(2));
      txt.setAttribute("x", (nx + 3).toFixed(2));
      var name = g.getAttribute("data-name");
      var mc = Math.floor((nw - 4) / 6.5);
      txt.textContent = (mc >= 3) ? (name.length <= mc ? name : name.slice(0, mc - 2) + "..") : "";
      g.style.opacity = "1";
      g.style.display = "";
    }}
  }}
  function searchPrompt() {{
    var q = prompt("Highlight symbols matching regex (empty to clear):", "");
    if (q === null) return;
    if (!q) {{
      for (var i = 0; i < groups.length; i++) {{
        groups[i].getElementsByTagName("rect")[0].style.stroke = "";
        groups[i].getElementsByTagName("rect")[0].style.strokeWidth = "";
      }}
      matched.textContent = "";
      return;
    }}
    var re = new RegExp(q, "i");
    var intervals = [];
    for (var i = 0; i < groups.length; i++) {{
      var g = groups[i];
      var rect = g.getElementsByTagName("rect")[0];
      if (re.test(g.getAttribute("data-name"))) {{
        rect.style.stroke = "#d90429";
        rect.style.strokeWidth = "2";
        var x0 = parseFloat(g.getAttribute("data-x"));
        var w0 = parseFloat(g.getAttribute("data-w"));
        intervals.push([x0, x0 + w0]);
      }} else {{
        rect.style.stroke = "";
        rect.style.strokeWidth = "";
      }}
    }}
    intervals.sort(function(a, b) {{ return a[0] - b[0]; }});
    var merged = 0;
    var curS = -1, curE = -1;
    for (var j = 0; j < intervals.length; j++) {{
      if (intervals[j][0] > curE) {{
        if (curE > curS) merged += (curE - curS);
        curS = intervals[j][0];
        curE = intervals[j][1];
      }} else if (intervals[j][1] > curE) {{
        curE = intervals[j][1];
      }}
    }}
    if (curE > curS) merged += (curE - curS);
    matched.textContent = "Matched: " + ((100 * merged) / total).toFixed(2) + "% (exact non-overlapping)";
  }}
]]></script>"""
    )
    parts.append("</svg>\n")
    out_path.write_text("\n".join(parts), encoding="utf-8")


def _read_json_safe(path: Path | None):
    if path is None or not path.is_file():
        return None
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None


def _parse_perf_stat(path: Path | None) -> dict[str, float]:
    if path is None or not path.is_file():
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


def _parse_strace_table(strace_path: Path | None, lg_path: Path | None) -> list[dict]:
    if strace_path is None or not strace_path.is_file():
        return []
    lg = _read_json_safe(lg_path) or {}
    req_ok = int(lg.get("requests_ok", 0) or 0)
    pat = re.compile(
        r"^\s*([\d.]+)\s+([\d.]+)\s+([\d.]+)\s+(\d+)\s+(?:(\d+)\s+)?([A-Za-z0-9_]+)\s*$"
    )
    rows = []
    for line in strace_path.read_text(encoding="utf-8", errors="replace").splitlines():
        m = pat.match(line)
        if not m or m.group(6) == "total":
            continue
        calls = int(m.group(4))
        rows.append(
            {
                "syscall": m.group(6),
                "time_pct": float(m.group(1)),
                "seconds": float(m.group(2)),
                "us_per_call": round(float(m.group(3))),
                "calls": calls,
                "errors": int(m.group(5) or 0),
                "calls_per_req": (calls / req_ok) if req_ok > 0 else 0.0,
            }
        )
    rows.sort(key=lambda r: r["time_pct"], reverse=True)
    return rows


def _analyze_folded_cpu(stacks: dict[str, int]):
    total = sum(stacks.values())
    if total <= 0:
        return [], []
    sub_counts: dict[str, int] = collections.defaultdict(int)
    self_counts: dict[str, int] = collections.defaultdict(int)
    incl_counts: dict[str, int] = collections.defaultdict(int)

    for st, cnt in stacks.items():
        frames = st.split(";")
        leaf = frames[-1]
        # Attribute kernel samples under a syscall wrapper to kernel (keeping syscall context visible in top funcs)
        sub_counts[classify_subsystem(leaf)] += cnt
        leaf_label = leaf
        if leaf == "[kernel]" and len(frames) >= 2:
            leaf_label = f"[kernel via {frames[-2]}]"
        self_counts[leaf_label] += cnt
        for f in set(frames[1:]):
            if f not in ("[kernel]", "[unknown:fp-unwound]", "[no-stack]") and not f.startswith("[unknown:"):
                incl_counts[f] += cnt

    sub_rows = []
    for key, label, color in SUBSYSTEM_META:
        c = sub_counts.get(key, 0)
        if c > 0:
            sub_rows.append(
                {"key": key, "label": label, "color": color, "samples": c, "pct": 100.0 * c / total}
            )
    sub_rows.sort(key=lambda r: r["samples"], reverse=True)

    top_funcs = []
    for sym, sc in sorted(self_counts.items(), key=lambda kv: kv[1], reverse=True)[:12]:
        base_sym = sym
        ic = incl_counts.get(base_sym, sc)
        top_funcs.append(
            {
                "symbol": sym,
                "subsystem": classify_subsystem(base_sym),
                "self_pct": 100.0 * sc / total,
                "incl_pct": 100.0 * ic / total,
                "samples": sc,
            }
        )
    return sub_rows, top_funcs


def _compute_stage_hierarchy(stages: list[dict]):
    by_name = {str(s.get("name", "")): s for s in stages if int(s.get("count", 0)) > 0}
    startup = [s for s in stages if str(s.get("cat", "")) == "startup" and int(s.get("count", 0)) > 0]
    idle = by_name.get("epoll_wait")
    idle_us = float(idle.get("total_us", 0.0)) if idle else 0.0

    active_total_us = sum(
        float(by_name[name].get("total_us", 0.0)) for name in TOP_LEVEL_ACTIVE_STAGES if name in by_name
    )
    if active_total_us <= 0.0:
        active_total_us = sum(
            float(s.get("total_us", 0.0))
            for s in stages
            if str(s.get("cat", "")) != "startup" and str(s.get("name", "")) != "epoll_wait"
        ) or 1.0

    sf_incl = float((by_name.get("sink_flush") or {}).get("total_us", 0.0))
    sw_incl = float((by_name.get("sink_write_io") or {}).get("total_us", 0.0))
    async_sink_io = sw_incl > 0.0 and (sf_incl == 0.0 or sw_incl > sf_incl * 1.5)

    steady_rows = []
    for name, s in by_name.items():
        if str(s.get("cat", "")) == "startup" or name == "epoll_wait":
            continue
        incl_us = float(s.get("total_us", 0.0))
        is_async_child = async_sink_io and name in ("sink_write_io", "sink_writev_io")
        children = () if (async_sink_io and name == "sink_flush") else STAGE_CHILDREN.get(name, ())
        child_us = sum(float(by_name[c].get("total_us", 0.0)) for c in children if c in by_name)
        excl_us = max(0.0, incl_us - child_us)
        parent_lbl = "async sink thread" if is_async_child else STAGE_PARENT.get(name, "")
        steady_rows.append(
            {
                "name": name,
                "cat": str(s.get("cat", "")),
                "parent": parent_lbl,
                "has_children": bool(children),
                "count": int(s.get("count", 0)),
                "incl_us": incl_us,
                "excl_us": excl_us,
                "excl_share_pct": (100.0 * excl_us / active_total_us) if not is_async_child else 0.0,
                "incl_share_pct": 100.0 * incl_us / active_total_us,
                "avg_us": float(s.get("avg_us", 0.0)),
                "p50_us": float(s.get("p50_us", 0.0)),
                "p95_us": float(s.get("p95_us", 0.0)),
                "p99_us": float(s.get("p99_us", 0.0)),
                "max_us": float(s.get("max_us", 0.0)),
                "arg_avg": s.get("arg_avg"),
                "arg_max": s.get("arg_max"),
                "arg_unit": STAGE_ARG_LABELS.get(name, ""),
            }
        )
    steady_rows.sort(key=lambda r: (r["excl_us"], r["incl_us"]), reverse=True)
    return startup, idle, idle_us, active_total_us, steady_rows


def render_dashboard_html(
    out_path: Path,
    run_title: str,
    svg_files: list[tuple[str, str]],
    trace_summary_path: Path | None,
    has_firefox: bool,
    has_perfetto: bool,
    run_dir: Path | None = None,
) -> None:
    if run_dir is None and trace_summary_path is not None:
        run_dir = trace_summary_path.parent
    if trace_summary_path is None and run_dir is not None:
        cand = run_dir / "trace_summary.json"
        if cand.is_file():
            trace_summary_path = cand

    trace_data = _read_json_safe(trace_summary_path)
    perf_lg = _read_json_safe(run_dir / "perf_loadgen.json") if run_dir else None
    trace_lg = _read_json_safe(run_dir / "trace_loadgen.json") if run_dir else None
    perf_stat = _parse_perf_stat(run_dir / "perf_stat.txt") if run_dir else {}
    strace_rows = (
        _parse_strace_table(run_dir / "strace_summary.txt", run_dir / "strace_loadgen.json")
        if run_dir
        else []
    )
    topdown_txt = ""
    if run_dir and (run_dir / "perf_topdown.txt").is_file():
        topdown_txt = (run_dir / "perf_topdown.txt").read_text(encoding="utf-8", errors="replace").strip()

    folded_path = out_path.parent / "cpu_folded.txt"
    cpu_stacks = read_folded(folded_path)
    sub_rows, top_funcs = _analyze_folded_cpu(cpu_stacks)

    # --- Executive KPI Strip & Client-vs-Server Latency Gap ---
    kpi_cards: list[str] = []
    qlog_banner = ""
    lg_primary = trace_lg or perf_lg
    if lg_primary:
        rps = float(lg_primary.get("throughput_rps", 0.0) or 0.0)
        lat = lg_primary.get("latency_us") or {}
        c_p50 = float(lat.get("p50", 0.0) or 0.0)
        c_p99 = float(lat.get("p99", 0.0) or 0.0)
        conns = int(lg_primary.get("connections", 0) or 0)
        kpi_cards.append(
            f"<div class='kpi'><div class='kpi-lbl'>Throughput ({conns} conns)</div>"
            f"<div class='kpi-val'>{rps:,.1f} <span class='unit'>RPS</span></div>"
            f"<div class='kpi-sub'>err={float(lg_primary.get('error_rate', 0.0)):.4%}</div></div>"
        )
        kpi_cards.append(
            f"<div class='kpi'><div class='kpi-lbl'>Client Latency (loadgen)</div>"
            f"<div class='kpi-val'>{c_p50:,.0f} <span class='unit'>&micro;s p50</span></div>"
            f"<div class='kpi-sub'>p99 = {c_p99:,.0f} &micro;s | max = {float(lat.get('max', 0)):,.0f} &micro;s</div></div>"
        )

    startup_stages: list[dict] = []
    idle_stage = None
    idle_us = 0.0
    active_total_us = 0.0
    steady_rows: list[dict] = []
    if trace_data and isinstance(trace_data.get("stages"), list):
        startup_stages, idle_stage, idle_us, active_total_us, steady_rows = _compute_stage_hierarchy(
            trace_data["stages"]
        )
        by_name = {str(s.get("name", "")): s for s in trace_data["stages"]}
        req_s = by_name.get("req_total") or {}
        sf_s = by_name.get("sink_flush") or {}
        sw_s = by_name.get("sink_write_io") or {}
        rx_s = by_name.get("rx_quic_h3") or {}
        tx_s = by_name.get("tx_flush_dirty") or {}
        srv_req_p50 = float(req_s.get("p50_us", 0.0))
        srv_req_p99 = float(req_s.get("p99_us", 0.0))
        sf_incl_us = float(sf_s.get("total_us", 0.0))
        sw_incl_us = float(sw_s.get("total_us", 0.0))
        async_sink_active = sw_incl_us > 0.0 and (sf_incl_us == 0.0 or sw_incl_us > sf_incl_us * 1.5)
        async_sink_p50 = float(sw_s.get("p50_us", 0.0)) if async_sink_active else 0.0
        srv_pipe_p50 = (
            srv_req_p50
            + float(sf_s.get("p50_us", 0.0))
            + async_sink_p50
            + float(rx_s.get("p50_us", 0.0))
            + float(tx_s.get("p50_us", 0.0))
        )
        sink_sub = (
            f"async sink_write_io p50 = {async_sink_p50:,.0f} &micro;s (worker submit = {float(sf_s.get('p50_us', 0.0)):,.1f} &micro;s)"
            if async_sink_active
            else f"sink_flush p50 = {float(sf_s.get('p50_us', 0.0)):,.0f} &micro;s"
        )
        kpi_cards.append(
            f"<div class='kpi'><div class='kpi-lbl'>Server Req Latency (req_total)</div>"
            f"<div class='kpi-val'>{srv_req_p50:,.2f} <span class='unit'>&micro;s p50</span></div>"
            f"<div class='kpi-sub'>p99 = {srv_req_p99:,.2f} &micro;s | {sink_sub}</div></div>"
        )
        if trace_lg:
            c_p50 = float((trace_lg.get("latency_us") or {}).get("p50", 0.0) or 0.0)
            gap_us = max(0.0, c_p50 - srv_pipe_p50)
            gap_pct = (100.0 * gap_us / c_p50) if c_p50 > 0 else 0.0
            warn_cls = " warn" if (gap_pct >= 30.0 and gap_us >= 1000.0) else ""
            gap_sub = (
                f"Excl. {async_sink_p50:,.0f} &micro;s async sink write I/O (batch queue + wire + QUIC)"
                if async_sink_active
                else "Wire + UDP queue + QUIC pacing/ACK delay"
            )
            kpi_cards.append(
                f"<div class='kpi{warn_cls}'><div class='kpi-lbl'>Client-vs-Server Gap</div>"
                f"<div class='kpi-val'>{gap_us:,.0f} <span class='unit'>&micro;s ({gap_pct:.1f}%)</span></div>"
                f"<div class='kpi-sub'>{gap_sub}</div></div>"
            )
            if gap_pct >= 30.0 and gap_us >= 1000.0:
                qlog_banner = (
                    "<div class='alert'>"
                    f"<strong>Tier-2 Trigger (WIRE_QUEUE_GAP_CHECK_QLOG):</strong> Client p50 ({c_p50:,.0f} &micro;s) exceeds "
                    f"server pipeline p50 ({srv_pipe_p50:,.0f} &micro;s) by <strong>{gap_us:,.0f} &micro;s ({gap_pct:.1f}%)</strong>. "
                    "Inspect off-CPU queueing (<code>sink_flush</code> stalling socket drain) or capture a Tier-2 QUIC trace via "
                    "<code>make release-qlog</code> &rarr; drag <code>conn0.sqlog</code> into <a href='https://qvis.quictools.info' target='_blank'>qvis.quictools.info</a>."
                    "</div>"
                )

    if perf_stat:
        tc_ms = perf_stat.get("task-clock", 0.0)
        secs = perf_stat.get("seconds", 0.0)
        cpus_used = (tc_ms / (secs * 1000.0)) if secs > 0 else 0.0
        ctx_sw = perf_stat.get("context-switches", 0.0)
        ctx_rate = (ctx_sw / secs) if secs > 0 else 0.0
        n_workers = max(1, len((trace_data or {}).get("workers", [])) or 4)
        util_pct = (100.0 * cpus_used / n_workers) if n_workers > 0 else 0.0
        warn_cls = " warn" if util_pct < 50.0 else ""
        pmu_sub = f"ctx-sw = {ctx_rate:,.0f}/s"
        if perf_stat.get("cycles", 0.0) > 0 and perf_stat.get("instructions", 0.0) > 0:
            ipc = perf_stat["instructions"] / perf_stat["cycles"]
            pmu_sub += f" | IPC = {ipc:.2f}"
        kpi_cards.append(
            f"<div class='kpi{warn_cls}'><div class='kpi-lbl'>CPU Utilization (perf stat)</div>"
            f"<div class='kpi-val'>{cpus_used:.2f} <span class='unit'>/ {n_workers} CPUs ({util_pct:.1f}%)</span></div>"
            f"<div class='kpi-sub'>{pmu_sub}</div></div>"
        )

    # --- Subsystem Stacked Bar + Top Functions ---
    sub_section = ""
    if sub_rows:
        bar_segs = "".join(
            f"<div class='seg' style='width:{r['pct']:.2f}%;background:{r['color']}' "
            f"title='{html.escape(r['label'])}: {r['pct']:.1f}% ({r['samples']:,} samples)'></div>"
            for r in sub_rows
        )
        legend_items = "".join(
            f"<span class='leg-item'><span class='swatch' style='background:{r['color']}'></span>"
            f"{html.escape(r['label'])}: <strong>{r['pct']:.1f}%</strong></span>"
            for r in sub_rows
        )
        func_rows_html = "".join(
            f"<tr><td><code>{html.escape(f['symbol'])}</code></td>"
            f"<td>{html.escape(f['subsystem'])}</td>"
            f"<td class='num'><strong>{f['self_pct']:.2f}%</strong></td>"
            f"<td class='num'>{f['incl_pct']:.2f}%</td>"
            f"<td class='num'>{f['samples']:,}</td></tr>"
            for f in top_funcs
        )
        sub_section = f"""<section class="card">
    <h2>On-CPU Subsystem Breakdown &amp; Top Functions (from <code>cpu_folded.txt</code>)</h2>
    <div class="stacked-bar">{bar_segs}</div>
    <div class="legend">{legend_items}</div>
    <table style="margin-top:12px">
      <thead><tr><th>Function / Leaf</th><th>Subsystem</th><th class="num">Self CPU %</th><th class="num">Inclusive %</th><th class="num">Samples</th></tr></thead>
      <tbody>{func_rows_html}</tbody>
    </table>
  </section>"""

    # --- Wall-Clock Stage Table (Exclusive vs Inclusive, No Double-Counting) ---
    stage_rows_html = []
    for r in steady_rows:
        indent = "&nbsp;&nbsp;&#8627; " if r["parent"] else ""
        parent_note = f" <span class='muted'>(in {html.escape(r['parent'])})</span>" if r["parent"] else ""
        arg_str = (
            f"{r['arg_avg']:.1f} / {int(r['arg_max'])} <span class='muted'>{html.escape(r['arg_unit'])}</span>"
            if r["arg_avg"] is not None
            else "-"
        )
        bar_w = min(100.0, r["excl_share_pct"])
        stage_rows_html.append(
            f"<tr>"
            f"<td>{indent}<code>{html.escape(r['name'])}</code>{parent_note}</td>"
            f"<td><span class='cat cat-{html.escape(r['cat'])}'>{html.escape(r['cat'])}</span></td>"
            f"<td class='num'>{r['count']:,}</td>"
            f"<td class='num'>{arg_str}</td>"
            f"<td class='num'>{r['incl_us'] / 1000.0:.2f} ms</td>"
            f"<td class='num'><strong>{r['excl_us'] / 1000.0:.2f} ms</strong></td>"
            f"<td class='num'><strong>{r['excl_share_pct']:.1f}%</strong></td>"
            f"<td><div class='bar-bg'><div class='bar-fg' style='width:{bar_w:.1f}%'></div></div></td>"
            f"<td class='num'>{r['avg_us']:.2f}</td>"
            f"<td class='num'>{r['p50_us']:.2f}</td>"
            f"<td class='num'>{r['p95_us']:.2f}</td>"
            f"<td class='num'>{r['p99_us']:.2f}</td>"
            f"<td class='num'>{r['max_us']:.2f}</td>"
            "</tr>"
        )

    idle_pill = ""
    if active_total_us > 0.0:
        tot_wall = active_total_us + idle_us
        act_pct = 100.0 * active_total_us / tot_wall if tot_wall > 0 else 0.0
        idl_pct = 100.0 * idle_us / tot_wall if tot_wall > 0 else 0.0
        idle_pill = (
            f"<p class='subline'>Disjoint Worker Wall Time: <strong>{tot_wall / 1000.0:.1f} ms</strong> "
            f"(Active = <strong>{active_total_us / 1000.0:.1f} ms / {act_pct:.1f}%</strong> | "
            f"Idle <code>epoll_wait</code> = <strong>{idle_us / 1000.0:.1f} ms / {idl_pct:.1f}%</strong>"
            + (
                f", p50={float(idle_stage.get('p50_us', 0.0)):.1f} &micro;s, p99={float(idle_stage.get('p99_us', 0.0)):.1f} &micro;s"
                if idle_stage
                else ""
            )
            + "). Exclusive Active Share sums cleanly to 100% without nested double-counting.</p>"
        )

    # --- Startup Breakdown (Phase 2 120s budget ready) ---
    startup_rows_html = []
    if startup_stages:
        total_start_ms = sum(float(s.get("total_us", 0.0)) for s in startup_stages) / 1000.0
        for s in sorted(startup_stages, key=lambda x: float(x.get("total_us", 0.0)), reverse=True):
            ms = float(s.get("total_us", 0.0)) / 1000.0
            sh = (100.0 * ms / total_start_ms) if total_start_ms > 0 else 0.0
            startup_rows_html.append(
                f"<tr><td><code>{html.escape(str(s.get('name', '')))}</code></td>"
                f"<td class='num'>{int(s.get('count', 0)):,}</td>"
                f"<td class='num'><strong>{ms:.2f} ms</strong></td>"
                f"<td class='num'>{sh:.1f}%</td>"
                f"<td class='num'>{float(s.get('p50_us', 0.0)) / 1000.0:.2f} ms</td>"
                f"<td class='num'>{float(s.get('max_us', 0.0)) / 1000.0:.2f} ms</td></tr>"
            )

    # --- Per-Worker Utilization & Skew ---
    worker_rows_html = []
    workers = (trace_data or {}).get("workers") or []
    if isinstance(workers, list) and workers:
        for w in workers:
            worker_rows_html.append(
                f"<tr><td><code>{html.escape(str(w.get('name', '')))}</code></td>"
                f"<td class='num'>{int(w.get('req_count', 0)):,}</td>"
                f"<td class='num'>{float(w.get('active_us', 0.0)) / 1000.0:.1f} ms</td>"
                f"<td class='num'>{float(w.get('idle_us', 0.0)) / 1000.0:.1f} ms</td>"
                f"<td class='num'><strong>{float(w.get('active_pct', 0.0)):.1f}%</strong></td>"
                f"<td class='num'>{float(w.get('sink_flush_us', 0.0)) / 1000.0:.1f} ms</td>"
                f"<td class='num'>{float(w.get('rx_quic_us', 0.0)) / 1000.0:.1f} ms</td>"
                f"<td class='num'>{float(w.get('tx_flush_us', 0.0)) / 1000.0:.1f} ms</td>"
                f"<td class='num'>{float(w.get('gbdt_us', 0.0)) / 1000.0:.1f} ms</td></tr>"
            )

    # --- Per-Model Latency & Closed-Loop Pile-Up ---
    model_rows_html = []
    if trace_data and isinstance(trace_data.get("models"), list):
        models = sorted(trace_data["models"], key=lambda m: float(m.get("total_us", 0.0)), reverse=True)
        tot_model_us = sum(float(m.get("total_us", 0.0)) for m in models) or 1.0
        for m in models:
            cnt = int(m.get("count", 0))
            if cnt <= 0:
                continue
            m_us = float(m.get("total_us", 0.0))
            sh = 100.0 * m_us / tot_model_us
            model_rows_html.append(
                f"<tr>"
                f"<td><code>{html.escape(str(m.get('name', '')))}</code></td>"
                f"<td class='num'>{cnt:,}</td>"
                f"<td class='num'>{m_us / 1000.0:.2f} ms</td>"
                f"<td class='num'><strong>{sh:.1f}%</strong></td>"
                f"<td><div class='bar-bg'><div class='bar-fg' style='width:{min(100.0, sh):.1f}%'></div></div></td>"
                f"<td class='num'>{float(m.get('avg_us', 0.0)):.2f}</td>"
                f"<td class='num'>{float(m.get('p50_us', 0.0)):.2f}</td>"
                f"<td class='num'>{float(m.get('p99_us', 0.0)):.2f}</td>"
                f"<td class='num'>{float(m.get('max_us', 0.0)):.2f}</td>"
                "</tr>"
            )

    # --- Syscall Breakdown (strace) ---
    strace_rows_html = "".join(
        f"<tr><td><code>{html.escape(r['syscall'])}</code></td>"
        f"<td class='num'><strong>{r['time_pct']:.1f}%</strong></td>"
        f"<td class='num'>{r['seconds']:.3f} s</td>"
        f"<td class='num'>{r['us_per_call']:,} &micro;s</td>"
        f"<td class='num'>{r['calls']:,}</td>"
        f"<td class='num'>{r['calls_per_req']:.4f}</td>"
        f"<td class='num'>{r['errors']:,}</td></tr>"
        for r in strace_rows[:12]
    )

    # --- Bare-Metal Hardware PMU / Top-Down TMA ---
    pmu_section = ""
    pmu_items = []
    if perf_stat.get("cycles", 0.0) > 0 and perf_stat.get("instructions", 0.0) > 0:
        pmu_items.append(f"<li><strong>IPC</strong>: {perf_stat['instructions'] / perf_stat['cycles']:.3f}</li>")
    if perf_stat.get("branches", 0.0) > 0 and "branch-misses" in perf_stat:
        pmu_items.append(
            f"<li><strong>Branch Miss Rate</strong>: {100.0 * perf_stat['branch-misses'] / perf_stat['branches']:.2f}%</li>"
        )
    if perf_stat.get("LLC-loads", 0.0) > 0 and "LLC-load-misses" in perf_stat:
        pmu_items.append(
            f"<li><strong>LLC Load Miss Rate</strong>: {100.0 * perf_stat['LLC-load-misses'] / perf_stat['LLC-loads']:.2f}%</li>"
        )
    if perf_stat.get("instructions", 0.0) > 0 and "dTLB-load-misses" in perf_stat:
        pmu_items.append(
            f"<li><strong>dTLB Load Misses / 1K inst</strong>: {1000.0 * perf_stat['dTLB-load-misses'] / perf_stat['instructions']:.3f}</li>"
        )
    if pmu_items or topdown_txt:
        td_pre = f"<pre class='mono'>{html.escape(topdown_txt)}</pre>" if topdown_txt else ""
        pmu_section = (
            "<section class='card'><h2>Hardware PMU &amp; Top-Down Microarchitecture (Bare Metal)</h2>"
            + (f"<ul>{''.join(pmu_items)}</ul>" if pmu_items else "")
            + td_pre
            + "</section>"
        )

    svg_blocks = []
    for label, rel_name in svg_files:
        svg_blocks.append(
            f"<section class='card'>"
            f"<h2>{html.escape(label)} <a href='{html.escape(rel_name)}' target='_blank'>[open SVG full-screen]</a></h2>"
            f"<object type='image/svg+xml' data='{html.escape(rel_name)}' style='width:100%;min-height:420px;'></object>"
            "</section>"
        )

    doc = f"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8"/>
<title>Bottleneck Visual Dashboard — {html.escape(run_title)}</title>
<style>
  body {{ font-family: 'Segoe UI', system-ui, sans-serif; margin: 24px; background: #f4f6f9; color: #1b2430; }}
  h1 {{ margin-top: 0; font-size: 22px; }}
  h2 {{ font-size: 16px; margin-top: 0; }}
  .card {{ background: #fff; border-radius: 10px; padding: 18px 20px; margin-bottom: 18px; box-shadow: 0 2px 8px rgba(0,0,0,0.06); }}
  .grid {{ display: grid; grid-template-columns: repeat(auto-fit, minmax(260px, 1fr)); gap: 14px; }}
  .kpi-grid {{ display: grid; grid-template-columns: repeat(auto-fit, minmax(210px, 1fr)); gap: 12px; margin-bottom: 18px; }}
  .kpi {{ background: #fff; border-radius: 10px; padding: 14px 16px; box-shadow: 0 2px 8px rgba(0,0,0,0.06); border-left: 4px solid #174ea6; }}
  .kpi.warn {{ border-left-color: #d90429; background: #fff8f8; }}
  .kpi-lbl {{ font-size: 11px; text-transform: uppercase; letter-spacing: 0.04em; color: #5f6c7b; font-weight: 600; }}
  .kpi-val {{ font-size: 22px; font-weight: 700; margin: 4px 0 2px; font-variant-numeric: tabular-nums; }}
  .kpi-val .unit {{ font-size: 13px; font-weight: 500; color: #5f6c7b; }}
  .kpi-sub {{ font-size: 12px; color: #4a5568; }}
  .alert {{ background: #fff3cd; border: 1px solid #ffe08a; border-left: 4px solid #d97706; border-radius: 8px; padding: 12px 16px; margin-bottom: 18px; font-size: 13px; }}
  .pill {{ display: inline-block; padding: 4px 10px; border-radius: 999px; background: #e8f0fe; color: #174ea6; font-weight: 600; font-size: 12px; margin-right: 8px; }}
  .cat {{ display: inline-block; padding: 2px 7px; border-radius: 4px; font-size: 11px; font-weight: 600; background: #eef2f6; color: #334155; }}
  .cat-offcpu {{ background: #fee2e2; color: #991b1b; }}
  .cat-sink {{ background: #fef3c7; color: #92400e; }}
  .cat-quic {{ background: #dbeafe; color: #1e40af; }}
  .cat-cpu {{ background: #ffedd5; color: #9a3412; }}
  .cat-infer {{ background: #fce7f3; color: #9d174d; }}
  .cat-store {{ background: #dcfce7; color: #166534; }}
  .stacked-bar {{ display: flex; height: 22px; border-radius: 6px; overflow: hidden; background: #e2e8f0; margin: 8px 0; }}
  .seg {{ height: 100%; }}
  .legend {{ display: flex; flex-wrap: wrap; gap: 12px; font-size: 12px; color: #334155; }}
  .leg-item {{ display: inline-flex; align-items: center; gap: 5px; }}
  .swatch {{ width: 10px; height: 10px; border-radius: 2px; display: inline-block; }}
  .subline {{ font-size: 13px; color: #475569; margin: 0 0 10px; }}
  .muted {{ font-size: 11px; color: #64748b; }}
  table {{ width: 100%; border-collapse: collapse; font-size: 13px; }}
  th, td {{ padding: 6px 8px; border-bottom: 1px solid #e6eaf0; text-align: left; }}
  th {{ background: #f8fafc; font-weight: 600; }}
  .num {{ text-align: right; font-variant-numeric: tabular-nums; white-space: nowrap; }}
  .bar-bg {{ width: 120px; height: 10px; background: #eef2f6; border-radius: 5px; overflow: hidden; }}
  .bar-fg {{ height: 100%; background: linear-gradient(90deg, #ff7b00, #d90429); }}
  .mono {{ background: #f8fafc; padding: 10px; border-radius: 6px; overflow-x: auto; font-size: 12px; }}
  a {{ color: #174ea6; text-decoration: none; }}
  a:hover {{ text-decoration: underline; }}
</style>
</head>
<body>
  <h1>Visual Bottleneck Dashboard — {html.escape(run_title)}</h1>
  {f"<div class='kpi-grid'>{''.join(kpi_cards)}</div>" if kpi_cards else ""}
  {qlog_banner}
  <section class="card grid">
    <div>
      <span class="pill">Tier-1 View #1</span>
      <strong>FlameGraph &amp; Diff SVG</strong>
      <p>Embedded below. Click any frame to zoom; <em>Search</em> computes exact non-overlapping matched %.</p>
    </div>
    <div>
      <span class="pill">Tier-1 View #2</span>
      <strong>Firefox Profiler (Multi-Thread CPU + ASM)</strong>
      <p>{'Drag <code>firefox_profile.perf.gz</code> into <a href="https://profiler.firefox.com" target="_blank">profiler.firefox.com</a> for interactive per-thread timelines, call trees, and assembly.' if has_firefox else 'Not generated on this run (perf unavailable).'}</p>
    </div>
    <div>
      <span class="pill">Tier-1 View #3</span>
      <strong>Perfetto UI (Off-CPU, Waterfalls &amp; Startup Gantt)</strong>
      <p>{'Drag <code>trace_perfetto.json</code> into <a href="https://ui.perfetto.dev" target="_blank">ui.perfetto.dev</a> to inspect per-worker timelines, futex/writev/pread64 stalls, and Phase 2 startup stragglers.' if has_perfetto else 'Run <code>make release-trace</code> (or hillclimb profiler stage) to generate <code>trace_perfetto.json</code>.'}</p>
    </div>
  </section>
  {sub_section}
  {f'''<section class="card">
    <h2>Wall-Clock Stage Breakdown — Exclusive vs Inclusive (from <code>trace_summary.json</code>, in &micro;s)</h2>
    {idle_pill}
    <table>
      <thead><tr><th>Stage</th><th>Cat</th><th class="num">Count</th><th class="num">Avg/Max Arg</th><th class="num">Inclusive</th><th class="num">Exclusive</th><th class="num">Active Share</th><th>Visual</th><th class="num">Avg</th><th class="num">p50</th><th class="num">p95</th><th class="num">p99</th><th class="num">Max</th></tr></thead>
      <tbody>{"".join(stage_rows_html)}</tbody>
    </table>
  </section>''' if stage_rows_html else ''}
  {f'''<section class="card">
    <h2>Per-Worker Utilization &amp; Load Skew (from <code>trace_summary.json</code>)</h2>
    <table>
      <thead><tr><th>Worker</th><th class="num">Requests</th><th class="num">Active Time</th><th class="num">Idle (epoll)</th><th class="num">Active %</th><th class="num">Sink Flush</th><th class="num">RX QUIC/H3</th><th class="num">TX Flush</th><th class="num">GBDT</th></tr></thead>
      <tbody>{"".join(worker_rows_html)}</tbody>
    </table>
  </section>''' if worker_rows_html else ''}
  {f'''<section class="card">
    <h2>Startup Latency Breakdown (Phase 2 120 s Budget Readiness)</h2>
    <table>
      <thead><tr><th>Startup Stage</th><th class="num">Count</th><th class="num">Total Time</th><th class="num">Share</th><th class="num">p50</th><th class="num">Max</th></tr></thead>
      <tbody>{"".join(startup_rows_html)}</tbody>
    </table>
  </section>''' if startup_rows_html else ''}
  {f'''<section class="card">
    <h2>Per-Model Latency Breakdown (Closed-Loop Pile-Up Attribution, in &micro;s)</h2>
    <table>
      <thead><tr><th>Model</th><th class="num">Count</th><th class="num">Total Time</th><th class="num">Share</th><th>Visual</th><th class="num">Avg</th><th class="num">p50</th><th class="num">p99</th><th class="num">Max</th></tr></thead>
      <tbody>{"".join(model_rows_html)}</tbody>
    </table>
  </section>''' if model_rows_html else ''}
  {f'''<section class="card">
    <h2>Syscall Latency &amp; Rate Breakdown (from <code>strace_summary.txt</code>)</h2>
    <table>
      <thead><tr><th>Syscall</th><th class="num">% Time</th><th class="num">Total</th><th class="num">Avg / Call</th><th class="num">Calls</th><th class="num">Calls / Req</th><th class="num">Errors</th></tr></thead>
      <tbody>{strace_rows_html}</tbody>
    </table>
  </section>''' if strace_rows_html else ''}
  {pmu_section}
  {"".join(svg_blocks)}
</body>
</html>
"""
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(doc, encoding="utf-8")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--perf-script", type=Path, help="Input perf script (-F +pid) text file")
    ap.add_argument("--out-dir", type=Path, required=True, help="Output directory (e.g., <run>/profiles)")
    ap.add_argument("--run-dir", type=Path, help="Optional iteration run directory (auto-loads loadgen/perf_stat/strace/trace)")
    ap.add_argument("--diff-base", type=Path, help="Optional baseline cpu_folded.txt for differential flamegraph")
    ap.add_argument("--trace-summary", type=Path, help="Optional trace_summary.json from server-trace")
    ap.add_argument("--title", default="Server Profile", help="Title prefix for generated visuals")
    args = ap.parse_args()

    out_dir: Path = args.out_dir
    out_dir.mkdir(parents=True, exist_ok=True)
    svg_list: list[tuple[str, str]] = []

    if args.perf_script and args.perf_script.is_file() and args.perf_script.stat().st_size > 0:
        events = parse_perf_script(args.perf_script)
        primary_ev = None
        for cand in ("cycles", "cpu-clock", "task-clock"):
            if cand in events:
                primary_ev = cand
                break
        if primary_ev is None and events:
            primary_ev = next(iter(events.keys()))

        if primary_ev is not None:
            stacks = events[primary_ev]
            folded_path = out_dir / "cpu_folded.txt"
            write_folded(stacks, folded_path)
            svg_path = out_dir / "cpu_flamegraph.svg"
            render_svg(
                stacks,
                svg_path,
                title=f"{args.title} — On-CPU FlameGraph ({primary_ev})",
            )
            svg_list.append((f"On-CPU FlameGraph ({primary_ev})", "cpu_flamegraph.svg"))

            if args.diff_base and args.diff_base.is_file():
                base_stacks = read_folded(args.diff_base)
                if base_stacks:
                    diff_svg = out_dir / "cpu_diff.svg"
                    render_svg(
                        stacks,
                        diff_svg,
                        title=f"{args.title} — Differential FlameGraph vs Baseline ({primary_ev})",
                        base_stacks=base_stacks,
                    )
                    svg_list.append(("Differential FlameGraph (Red=Regression, Blue=Speedup)", "cpu_diff.svg"))

        for ev_name, stacks in events.items():
            if ev_name == primary_ev or not stacks:
                continue
            safe = re.sub(r"[^A-Za-z0-9_.-]+", "_", ev_name)
            write_folded(stacks, out_dir / f"pmu_{safe}_folded.txt")
            fname = f"pmu_{safe}_flamegraph.svg"
            render_svg(
                stacks,
                out_dir / fname,
                title=f"{args.title} — Hardware PMU FlameGraph ({ev_name})",
            )
            svg_list.append((f"Hardware PMU FlameGraph ({ev_name})", fname))
    else:
        if (out_dir / "cpu_flamegraph.svg").is_file():
            svg_list.append(("On-CPU FlameGraph", "cpu_flamegraph.svg"))
        if (out_dir / "cpu_diff.svg").is_file():
            svg_list.append(("Differential FlameGraph (Red=Regression, Blue=Speedup)", "cpu_diff.svg"))
        for pmu_svg in sorted(out_dir.glob("pmu_*_flamegraph.svg")):
            ev_label = pmu_svg.name[len("pmu_") : -len("_flamegraph.svg")]
            svg_list.append((f"Hardware PMU FlameGraph ({ev_label})", pmu_svg.name))

    has_firefox = (out_dir / "firefox_profile.perf.gz").is_file()
    has_perfetto = (out_dir / "trace_perfetto.json").is_file()
    render_dashboard_html(
        out_dir / "bottleneck_view.html",
        run_title=args.title,
        svg_files=svg_list,
        trace_summary_path=args.trace_summary,
        has_firefox=has_firefox,
        has_perfetto=has_perfetto,
        run_dir=args.run_dir,
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
