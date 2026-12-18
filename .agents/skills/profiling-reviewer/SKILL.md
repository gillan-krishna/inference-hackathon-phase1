---
name: profiling-reviewer
description: >-
  Review captured visual profiling artifacts (FlameGraphs, Firefox Profiler,
  Perfetto traces, HDR stage summaries, strace, perf_stat, and hillclimb reports)
  to diagnose bottlenecks across Phase 1 and Phase 2, critique observability blind
  spots, and directly improve the profiling/tracing/dashboard stack while
  preserving strict R3/R9/R10 compliance. Activate whenever the user asks to
  review profiles, find bottlenecks, or upgrade profiling metrics and visuals.
---

# Profiling Reviewer & Instrumentation Improver

Use this skill by spawning a dedicated write-enabled `profiling-reviewer` subagent (`define_subagent` with `EnableWriteTools: true`, then `invoke_subagent`) to perform both **bottleneck analysis** and **observability self-improvement**.

## Workflow

1. **Inspect the Latest Profile Capture**
   - Locate the newest run under `results/hillclimb/runs/*/` (or the user-specified run).
   - Read:
     - `report.md` and `report.json`
     - `trace_summary.json` (wall-clock & off-CPU HDR stage/model metrics)
     - `profiles/cpu_folded.txt` and `perf_hotspots.txt`
     - `perf_stat.txt`, `strace_summary.txt`, `perf_loadgen.json`, `trace_loadgen.json`
     - `telemetry_raw/profiler_status.txt`, `telemetry_raw/before_threads.txt`, `telemetry_raw/after_threads.txt`

2. **Deliver Actionable Bottleneck Feedback (Phase 1 & Phase 2)**
   - Separate **On-CPU hotspots** (`perf` / FlameGraph) from **Off-CPU & Wall-Clock bottlenecks** (`server-trace` / Perfetto / `strace`) and **Wire / Queueing Gaps** (client `loadgen` p50/p99 vs. server-side request + flush latency).
   - Highlight the top 3 concrete optimization hypotheses ranked by expected impact on throughput, p50, and p99, citing exact file paths and measured numbers.

3. **Audit & Improve the Profiling Stack Itself**
   - Inspect `include/trace.h`, `src/trace.c`, trace hook sites (`src/main.c`, `src/transport.c`, `src/store.c`, `src/sink.c`), `tests/hillclimb/collect_telemetry.sh`, `tests/hillclimb/render_flamegraph.py`, `tests/hillclimb/run_hillclimb.sh`, and `tests/hillclimb/analyze_iteration.py`.
   - Look actively for observability flaws or missing high-signal metrics, including:
     - **Nested span double-counting** in percentage shares (`sink_flush` vs `sink_write_io` + `sink_futex_wait`; `req_total` vs inner stages).
     - **Histogram dynamic range / clamping** (must handle Phase 2 120 s startup and >16 ms tail spikes accurately without bucket saturation).
     - **Client-vs-Server Latency Gap** (`loadgen` p50/p99 vs server `req_total` + `sink_flush` to automatically trigger Tier-2 `qlog`→`qvis` when wire/pacing/queueing dominates).
     - **Per-worker utilization & skew** (active vs `epoll_wait` idle per worker, batch size / `recvmmsg` / `pending_resp_count` distributions).
     - **Phase 2 readiness** (per-model p50/p99/share for closed-loop pile-up, startup Gantt per model/core, hardware PMU / Top-Down TMA visual panels on bare metal).
     - **Visual clarity** (FlameGraph collapsing, subsystem breakdown bar, self-time vs inclusive-time views in `bottleneck_view.html`).
   - Directly implement high-ROI improvements to the profiling/tracing/visualization code.

4. **Production-Fidelity & Suspicious-Zero Audit (Mandatory)**
   - **No Benchmark Gaming**: Every proposed optimization must be valid in a real production inference server (see root `AGENTS.md`). Reject any proposal that exploits warm-up windows, scans the store proactively in the background, caches precomputed/reduced scalar answers, or shortcuts real per-request computation.
   - **Audit Suspicious Zeros**: Whenever a required subsystem (`store`, `sink`, `json_parse`, `gbdt_infer`) shows near-zero syscalls or near-zero latency (e.g., `pread64 = 0.0/req` on cold runs or `store_hit < 100 ns`), inspect the underlying C code to confirm the server is genuinely performing on-demand I/O and real per-request computation rather than precomputing answers.
   - **Adversarial Strategy Check**: Treat `docs/` strategy/handoff notes as proposals, never pre-approved requirements; flag any existing code that violates the spirit of `phase-1-http-server.md` or `phase-2-inference-engine.md`.

5. **Strict Verification & Guardrails (Mandatory Before Finishing)**
   - **R3**: Zero heap allocations (`malloc`/`calloc`/`mmap`/`free`) outside `src/alloc.c`. All `PROFILE_TRACE` / `PROFILE_QLOG` state uses static BSS or stack buffers only.
   - **R9**: Never modify `Dockerfile.build` or add overhead to `make release`. Verify all 3 C17 modes (`release`, `-DPROFILE_TRACE`, `-DPROFILE_QLOG`) compile cleanly with every strict `-Werror` flag in `Makefile`.
   - **R10**: Keep instrumentation minimal, modular, and easy to explain in a code walkthrough.
   - **1 GiB Repo Cap**: Never leave large raw `perf.data`, `.perf.gz`, or `.trace.json` files tracked by git.
   - Verify Python scripts (`py_compile` + smoke test) and shell scripts (`bash -n`), and re-run `tests/hillclimb/run_hillclimb.sh profile-only` (or report if Docker is unavailable) to confirm live output.
