# Hill-Climb Iteration Report (profile-only)

- **Run Dir**: `/work/results/hillclimb/runs/20261217T150751Z-1034-profile-only`
- **Timestamp**: `2026-12-17T15:09:24Z`
- **Git**: `34ad93f` (dirty=True)
- **Verdict**: **KEEP (Gate Progress)**

## Hard Gates

| Gate | Status |
|---|---|
| rulecheck_pass | SKIP |
| fanalyzer_pass | SKIP |
| asan_pass | SKIP |
| conformance_must_pass | SKIP |
| error_rate_pass | PASS |
| legacy_pass | PASS |
| slow_pass | SKIP |
| sigkill_pass | SKIP |
| nginx_20pct_gate | SKIP |

## Profiling Workload, CPU Efficiency & Latency Gap

- **`server-prof` loadgen** (128 conns): **52252.3 RPS**, p50=2624 us, p99=5248 us, max=12309 us, err=0.0000%
- **`server-trace` loadgen** (128 conns): **52663.2 RPS**, p50=2624 us, p99=5120 us, max=11674 us, err=0.0000%
- **CPU Efficiency (`perf stat`)**: **1.98 / 4 CPUs (49.5%)**, ctx_switches=33339/s
- **Client-vs-Server Latency Gap**: client p50=2624 us vs server pipeline p50=49 us (req=8.2 us, sink_flush=6 us) -> **gap=2575 us (98.1%)**

## Syscall Rates & Latency (from `strace`)

total=0.5916/req, recvmmsg=0.1744, sendmmsg=0.1699, pread64=0.0, io_uring_enter=0.0, write=0.0625, writev=0.0, futex=0.1211, epoll_wait=0.052

| Syscall | % Time | Total (s) | Avg (us/call) | Calls | Calls/Req | Errors |
|---|---:|---:|---:|---:|---:|---:|
| `write` | 39.2% | 6.359 | 1031 | 6163 | 0.0625 | 0 |
| `futex` | 28.9% | 4.688 | 392 | 11934 | 0.1211 | 5262 |
| `sendmmsg` | 15.2% | 2.471 | 147 | 16747 | 0.1699 | 0 |
| `recvmmsg` | 11.9% | 1.935 | 112 | 17191 | 0.1744 | 1573 |
| `epoll_pwait2` | 4.1% | 0.665 | 129 | 5124 | 0.0520 | 0 |
| `read` | 0.6% | 0.100 | 86 | 1146 | 0.0116 | 571 |

## Memory, I/O & Worker Skew

rss_mib=81.22, cgroup_current_mib=46.73, cgroup_peak_mib=48.91, cgroup_anon_mib=0.98, cgroup_file_mib=43.39, pgmajfault_delta=12, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.146

## Top CPU Hotspots

| CPU % | Symbol |
|---:|---|
| 4.38% | `parse_infer_features_avx2` |
| 4.08% | `parse_infer_features_avx2` |
| 4.01% | `parse_infer_features_avx2` |
| 3.27% | `parse_infer_features_avx2` |
| 0.92% | `0xffffffffb1250733` |
| 0.69% | `0xffffffffb1250733` |
| 0.64% | `0xffffffffb02e6c0d` |
| 0.60% | `0xffffffffb02c5d09` |
| 0.59% | `0xffffffffb02e6c0d` |
| 0.59% | `0xffffffffb0309303` |
| 0.59% | `0xffffffffb0309303` |
| 0.58% | `0xffffffffb0309303` |
| 0.57% | `0xffffffffb02e6c0d` |
| 0.57% | `0xffffffffb02e6c0d` |
| 0.55% | `0xffffffffb1250733` |

## Wall-Clock Stage Latency & Off-CPU Breakdown (`server-trace`, Exclusive vs Inclusive)

- Disjoint Worker Wall Time: active=**8647.0 ms (31.5%)**, idle (`epoll_wait`)=**18776.4 ms**, startup=**591.4 ms**

| Stage | Cat | Count | Avg/Max Arg | Incl (ms) | Excl (ms) | Active Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `sink_write_io` | offcpu | 15129 | 975.5/6625 | 13959.32 | 13959.32 | 161.4% | 922.69 | 917.50 | 1572.86 | 7136.80 |
| `rx_quic_h3` | quic | 167705 | 5.0/118 | 4907.60 | 2683.44 | 31.0% | 29.26 | 24.58 | 131.07 | 21364.03 |
| `tx_flush_dirty` | net | 173093 | 2.4/38 | 2678.09 | 2678.09 | 31.0% | 15.47 | 10.24 | 114.69 | 1301.86 |
| `json_parse` | cpu | 255307 | 3795.9/7369 | 1860.80 | 1860.80 | 21.5% | 7.29 | 6.14 | 40.96 | 1070.37 |
| `rx_recvmmsg` | net | 167705 | 5.0/118 | 888.84 | 888.84 | 10.3% | 5.30 | 4.10 | 32.77 | 638.32 |
| `resp_format` | cpu | 246938 | 149.0/153 | 157.65 | 157.65 | 1.8% | 0.64 | 0.51 | 3.07 | 232.29 |
| `req_total` | req | 255307 | 206.7/404 | 2224.16 | 145.79 | 1.7% | 8.71 | 8.19 | 40.96 | 1073.33 |
| `sink_stage` | sink | 151906 | 2.5/6 | 42.56 | 42.56 | 0.5% | 0.28 | 0.26 | 0.64 | 136.35 |
| `store_hit` | store | 246666 | 0.0/0 | 17.12 | 17.12 | 0.2% | 0.07 | 0.06 | 0.19 | 97.44 |
| `timer_expire` | quic | 98672 | 32.2/44 | 8.48 | 8.48 | 0.1% | 0.09 | 0.08 | 0.16 | 78.97 |
| `store_precomp` | store | 272 | 0.0/0 | 0.24 | 0.24 | 0.0% | 0.87 | 0.90 | 3.07 | 4.64 |
| `sink_flush` | sink | 13782 | 11.0/36 | 163.95 | 0.00 | 0.0% | 11.90 | 6.14 | 81.92 | 267.75 |

### Startup Breakdown

| Startup Stage | Count | Total (ms) | p50 (ms) | Max (ms) |
|---|---:|---:|---:|---:|
| `startup_store` | 1 | 586.63 | 586.63 | 586.63 |
| `startup_manifest` | 1 | 4.81 | 4.81 | 4.81 |

### Per-Worker Utilization & Skew (`server-trace`)

| Worker | Requests | Active (ms) | Idle (ms) | Active % | Sink Flush (ms) | RX QUIC/H3 (ms) | TX Flush (ms) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `worker-0` | 59865 | 2184.8 | 4683.6 | 31.8% | 31.3 | 1268.1 | 659.2 |
| `worker-1` | 63867 | 2137.5 | 4729.9 | 31.1% | 43.6 | 1205.6 | 666.9 |
| `worker-2` | 44815 | 1659.0 | 5191.6 | 24.2% | 43.2 | 907.3 | 536.7 |
| `worker-3` | 86760 | 2665.6 | 4171.2 | 39.0% | 45.8 | 1526.5 | 815.3 |

### Per-Model Latency Attribution

| Model | Count | Total (ms) | Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `churn/v1` | 141930 | 1175.55 | 55.7% | 8.28 | 7.17 | 40.96 | 1073.07 |
| `credit/v1` | 21666 | 308.79 | 14.6% | 14.25 | 14.34 | 57.34 | 412.56 |
| `default/v1` | 24295 | 198.31 | 9.4% | 8.16 | 7.17 | 40.96 | 382.00 |
| `spend/v5` | 20670 | 148.79 | 7.1% | 7.20 | 7.17 | 40.96 | 217.05 |
| `limit/v5` | 8621 | 104.91 | 5.0% | 12.17 | 12.29 | 49.15 | 122.06 |
| `credit/v9` | 12638 | 68.25 | 3.2% | 5.40 | 5.12 | 32.77 | 170.05 |
| `upsell/v8` | 8374 | 67.12 | 3.2% | 8.02 | 7.17 | 40.96 | 176.53 |
| `fraud/v9` | 8744 | 37.40 | 1.8% | 4.28 | 3.58 | 24.58 | 173.71 |

## Visual Profile Artifacts

- **Unified Bottleneck Dashboard (open in browser)**: `profiles/bottleneck_view.html`
- **On-CPU FlameGraph SVG**: `profiles/cpu_flamegraph.svg`
- **Differential FlameGraph SVG (vs baseline)**: `profiles/cpu_diff.svg`
- **Firefox Profiler Capture (drag to profiler.firefox.com)**: `profiles/firefox_profile.perf.gz`
- **Perfetto Timeline Trace (drag to ui.perfetto.dev)**: `profiles/trace_perfetto.json`

## Diagnostic Flags

`LOCK_CONTENTION_FUTEX`, `LOW_CPU_UTIL_OFFCPU_STALL`, `WIRE_QUEUE_GAP_CHECK_QLOG`, `SINK_IO_DOMINATED`

