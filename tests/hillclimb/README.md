# PC-Safe Hill-Climbing & Multi-Profiler Harness

Automated safety, A/B qualification, and multi-profiler harness for iterating on the C17 HTTP/3 inference router within a personal Windows + WSL 2 / Docker Desktop workstation envelope.

## Quick Usage

```bash
# 1. Fast iteration loop (default): safety + A/B 1/2/4c vs stock nginx + profiler
tests/hillclimb/run_hillclimb.sh fast

# 2. Safety & sanitizer gate only (Dockerfile.build + rulecheck + -fanalyzer + ASan/UBSan + conformance)
tests/hillclimb/run_hillclimb.sh sanitize

# 3. Scaled-physics cold I/O test (1M entities ~1.5 GiB inside 1 GiB cgroup)
tests/hillclimb/run_hillclimb.sh cold-io

# 4. Full local qualification gate (4 GiB cgroup + slow clients C12 + 60 KiB bodies + SIGKILL C18)
tests/hillclimb/run_hillclimb.sh full-gate

# 5. Profile-only pass (build server-prof + collect_telemetry.sh at 4 cores)
tests/hillclimb/run_hillclimb.sh profile-only
```

### Flags

| Flag | Effect |
|---|---|
| `--refresh-baseline` | Re-run stock `starter-baseline-nginx:h3` instead of reusing `results/hillclimb/baseline_cache/<mode>/` |
| `--skip-profile` | Skip Stage 3 (`build/server-prof` + `collect_telemetry.sh`) |
| `--stage-id ID` | Auto-log run telemetry into `results/stages/` and regenerate `docs/optimization-stages-log.md` |
| `--stage-slug SLUG` | Short chart label for `--stage-id` (defaults to `--stage-id`) |
| `--stage-title TITLE` | Human-readable stage heading for `docs/optimization-stages-log.md` |
| `--stage-modified TEXT` | Concise summary of changes tested in this stage |
| `--stage-files FILES` | Comma-separated list of modified files |
| `-h`, `--help` | Print CLI usage |

### Stage Metrics & Graph Logging

Pass `--stage-*` flags to `run_hillclimb.sh` to automatically log a completed run into `results/stages/stage_metrics.jsonl`, `results/stages/stage_metrics.csv`, and `docs/optimization-stages-log.md`:

```bash
tests/hillclimb/run_hillclimb.sh fast \
  --stage-id S2 \
  --stage-slug S2-rng-arena-asm \
  --stage-title "RNG syscall elimination + wolfSSL intelasm + slab arena" \
  --stage-modified "Per-worker PRNG, --enable-intelasm, R3 arena allocator for ngtcp2/nghttp3/wolfSSL" \
  --stage-files "Dockerfile.build,src/alloc.c,src/transport.c"
```

You can also backfill or re-render charts from an existing run directory using `tests/hillclimb/log_stage.py`:

```bash
docker run --rm -v "$(pwd):/work" hillclimb-lab:local \
  python3 /work/tests/hillclimb/log_stage.py \
  --run-dir /work/results/hillclimb/runs/<run-id> \
  --stage-id S1 --stage-slug S1-c17-base --seed-baseline --binary /work/build/server
```

## Pipeline Stages

1. **Stage 1 (Safety)**: Static release build via `Dockerfile.build` (`--network=none --cpu-quota=400000`), `rulecheck` (`--cpus=2 --memory=1g`), GCC `-fanalyzer` (`make analyze`), ASan/UBSan build (`make sanitize`), and `kit/conformance.py` over loopback inside the server network namespace.
2. **Stage 2 (Clean A/B Timing)**: Runs `build/server` and cached `starter-baseline-nginx:h3` at 1, 2, and 4 cores (`0`, `0-1`, `0-3`). `loadgen` executes inside `hillclimb-lab:local` pinned to cores `4-7` (`--threads 4`) with `--network container:<srv>`, eliminating Windows NAT / Docker Desktop port-forwarding overhead.
3. **Stage 3 (Visual Multi-Profiler & Tracer)**:
   - Builds `build/server-prof` (`-O3 -g -fno-omit-frame-pointer`) and `build/server-trace` (`-DPROFILE_TRACE`, R3/R9-clean static BSS ring buffer + HDR histograms) against lab dependencies compiled with `-g -fno-omit-frame-pointer`.
   - Runs `tests/hillclimb/collect_telemetry.sh` staging `perf.data` in container-local `/tmp` (preventing WSL2 9p `EFAULT`), auto-detecting bare-metal hardware PMUs (`cycles`, `LLC-load-misses`, `branch-misses`, `dTLB-load-misses`, `--topdown`) vs WSL2 `cpu-clock`, and deleting raw `perf.data` after rendering.
   - Emits the **3 browser-native Tier-1 visual profiles** under `<run-dir>/profiles/` (git-ignored to preserve the 1 GiB repo limit):
     1. **`bottleneck_view.html`** + **`cpu_flamegraph.svg`** + **`cpu_diff.svg`** — double-click in Chrome/Edge for clickable/zoomable/searchable flamegraphs, red/blue diffs vs baseline, and stacked wall-clock stage/model latency tables.
     2. **`firefox_profile.perf.gz`** — drag into [profiler.firefox.com](https://profiler.firefox.com) for interactive per-thread timelines, call trees, and assembly views.
     3. **`trace_perfetto.json`** (+ committable `trace_summary.json`) — drag into [ui.perfetto.dev](https://ui.perfetto.dev) to inspect off-CPU stalls (`sink_futex_wait`, `sink_write_io`, `store_cold_pread`, `epoll_wait`), per-request waterfalls, and Phase 2 48-core startup Gantts.
   - **Tier-2 on-demand QUIC wire timeline**: `make release-qlog` + `QLOG_OUT_FILE=/tmp/conn0.sqlog` → drag into [qvis.quictools.info](https://qvis.quictools.info) whenever client `loadgen` p99 diverges from server-side `trace_summary.json` p99.
4. **Stage 4 (Scaled Physics & Gates)**: Mode-specific stress & durability verification (`cold-io` page-cache eviction, `full-gate` slow-client C12, 60 KiB bodies, and mid-load `SIGKILL` + `kit/sinkcheck.py` C18).

## Profiler Signal Table

| Signal | Source Artifact | What It Measures | Diagnostic Flag Trigger |
|---|---|---|---|
| CPU Hotspots | `perf_hotspots.txt` | Top 15 symbols via `perf record -e cpu-clock -F 999 -g` | `LOCK_CONTENTION_FUTEX` (mutex/futex >= 5%) |
| PMU / Scheduler | `perf_stat.txt` | `task-clock`, `context-switches`, `cpu-migrations`, page faults | — |
| Syscall Rates | `strace_summary.txt` + `strace_loadgen.json` | Exact syscalls/req (`recvmmsg`, `sendmmsg`, `pread64`, `io_uring_enter`, `write`, `writev`, `futex`, `epoll_wait`) | `UNBATCHED_SINK_WRITES`, `UNBATCHED_UDP_IO`, `LOCK_CONTENTION_FUTEX` |
| Memory & Page Cache | `telemetry_raw/{before,after}_*` | `VmRSS`, cgroup `memory.{current,peak}`, `anon` vs `file`, `pgmajfault` delta, `read_bytes`/req | `PAGE_CACHE_THRASHING` |
| Worker Balance | `telemetry_raw/{before,after}_threads.txt` | Per-thread `utime + stime` delta across workers | `WORKER_CPU_SKEW` (> 1.35x) |
| Tail & SLOs | `candidate-{1,2,4}c.json`, `baseline-{1,2,4}c.json` | Ratios vs nginx (`>= 1.20x`), p99 SLOs (`100/75/50 ms`), scaling efficiency | `GATE_BELOW_1_20X`, `HIGH_TAIL_P99` |

> **Note**: If WSL2/container seccomp blocks `perf_event_open`, `collect_telemetry.sh` records `perf_unavailable=1` in `telemetry_raw/profiler_status.txt` and remains non-fatal, preserving `strace`, `/proc`, and cgroup telemetry.

## Why Scaled-Physics `cold-io` Works

The official evaluation uses a 6–8 GiB entity store inside a **4 GiB** memory+page-cache cgroup (`--memory 4g --memory-swap 4g`). Generating and hammering a 7 GiB store on every personal-PC iteration risks exhausting WSL 2 RAM and SSD endurance.

`cold-io` reproduces the exact same physics at ~1/4th full scale:
- **Store**: `1,000,000` entities (~1.5 GiB `entities.store`)
- **Cgroup cap**: `--memory 1g --memory-swap 1g` (`SERVER_MEM_MB=256`)

Because the 1.5 GiB entity store exceeds the 1 GiB cgroup limit (after ~256 MiB server arena/buffers), the kernel is forced to continuously evict clean file pages and issue real `pread64` / major page faults under Zipfian hot/cold entity traffic—exposing `PAGE_CACHE_THRASHING` and synchronous read stalls in 10 seconds on a personal laptop.

## Consuming `report.json` / `report.md` in `hillclimb-profiler`

Each iteration writes `results/hillclimb/runs/<run-id>-<mode>/report.json` and `report.md`, appends a summary line to `results/hillclimb/history.jsonl`, and updates `results/hillclimb/best-<mode>.json` when all safety/conformance gates pass and `scores.phase1_composite` beats the previous best:

- **`verdict`**: `KEEP (New Best)` | `KEEP (Gate Progress)` | `REVERT (Regression)` | `REJECT (Safety/Gate Failure)`
- **`gates`**: boolean (or `null` if skipped) status for `rulecheck_pass`, `fanalyzer_pass`, `asan_pass`, `conformance_must_pass`, `error_rate_pass`, `legacy_pass`, `slow_pass`, `sigkill_pass`, `nginx_20pct_gate`
- **`diagnostic_flags`**: machine-readable bottleneck tags (`GATE_BELOW_1_20X`, `UNBATCHED_SINK_WRITES`, `UNBATCHED_UDP_IO`, `LOCK_CONTENTION_FUTEX`, `WORKER_CPU_SKEW`, `PAGE_CACHE_THRASHING`, `HIGH_TAIL_P99`)
- **`scores`**: `phase1_composite`, `phase2_estimate`, `scaling_2c`, `scaling_4c`, and per-core ratios
- **`hotspots` / `syscalls` / `telemetry`**: direct empirical inputs for deciding the next single-variable optimization hypothesis
