# Hill-Climb Iteration Report (profile-only)

- **Run Dir**: `/work/results/hillclimb/runs/20261217T171527Z-2023-profile-only`
- **Timestamp**: `2026-12-17T17:17:05Z`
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

- **`server-prof` loadgen** (128 conns): **54196.7 RPS**, p50=2592 us, p99=5120 us, max=12827 us, err=0.0000%
- **`server-trace` loadgen** (128 conns): **51794.8 RPS**, p50=2656 us, p99=5184 us, max=13338 us, err=0.0000%
- **CPU Efficiency (`perf stat`)**: **2.03 / 4 CPUs (50.7%)**, ctx_switches=31806/s
- **Client-vs-Server Latency Gap**: client p50=2656 us vs server pipeline p50=49 us (req=8.2 us, sink_flush=6 us) -> **gap=2607 us (98.1%)**

## Syscall Rates & Latency (from `strace`)

total=0.6225/req, recvmmsg=0.1841, sendmmsg=0.1804, pread64=0.0, io_uring_enter=0.0, write=0.0642, writev=0.0, futex=0.1293, epoll_wait=0.0528

| Syscall | % Time | Total (s) | Avg (us/call) | Calls | Calls/Req | Errors |
|---|---:|---:|---:|---:|---:|---:|
| `write` | 38.9% | 6.770 | 1061 | 6379 | 0.0642 | 0 |
| `futex` | 29.5% | 5.135 | 400 | 12836 | 0.1293 | 5463 |
| `sendmmsg` | 15.1% | 2.636 | 147 | 17909 | 0.1804 | 0 |
| `recvmmsg` | 11.9% | 2.081 | 113 | 18282 | 0.1841 | 1349 |
| `epoll_pwait2` | 4.0% | 0.696 | 132 | 5241 | 0.0528 | 0 |
| `read` | 0.6% | 0.101 | 85 | 1170 | 0.0118 | 582 |

## Memory, I/O & Worker Skew

rss_mib=79.18, cgroup_current_mib=46.95, cgroup_peak_mib=49.57, cgroup_anon_mib=0.98, cgroup_file_mib=43.46, pgmajfault_delta=11, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.396

## Top CPU Hotspots

| CPU % | Symbol |
|---:|---|
| 3.46% | `parse_infer_features_avx2` |
| 3.31% | `parse_infer_features_avx2` |
| 2.83% | `parse_infer_features_avx2` |
| 2.38% | `parse_infer_features_avx2` |
| 1.45% | `scan_and_eval_json_number_slow.constprop.0` |
| 1.40% | `scan_and_eval_json_number_slow.constprop.0` |
| 1.34% | `scan_and_eval_json_number_slow.constprop.0` |
| 1.04% | `scan_and_eval_json_number_slow.constprop.0` |
| 0.83% | `0xffffffffb1250733` |
| 0.75% | `0xffffffffb02c5d09` |
| 0.72% | `0xffffffffb1250733` |
| 0.69% | `0xffffffffb0309303` |
| 0.66% | `0xffffffffb02e6c0d` |
| 0.61% | `0xffffffffb02e6c0d` |
| 0.57% | `0xffffffffb0309303` |

## Wall-Clock Stage Latency & Off-CPU Breakdown (`server-trace`, Exclusive vs Inclusive)

- Disjoint Worker Wall Time: active=**8874.9 ms (30.6%)**, idle (`epoll_wait`)=**20156.6 ms**, startup=**638.5 ms**

| Stage | Cat | Count | Avg/Max Arg | Incl (ms) | Excl (ms) | Active Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `sink_write_io` | offcpu | 15196 | 954.5/6539 | 13875.24 | 13875.24 | 156.3% | 913.09 | 917.50 | 1572.86 | 7404.07 |
| `tx_flush_dirty` | net | 167369 | 2.4/31 | 2706.61 | 2706.61 | 30.5% | 16.17 | 10.24 | 114.69 | 2479.91 |
| `rx_quic_h3` | quic | 162259 | 5.1/84 | 5102.95 | 2695.47 | 30.4% | 31.45 | 24.58 | 163.84 | 30546.44 |
| `json_parse` | cpu | 250848 | 3795.5/7369 | 2031.37 | 2031.37 | 22.9% | 8.10 | 7.17 | 40.96 | 2233.25 |
| `rx_recvmmsg` | net | 162259 | 5.1/84 | 893.89 | 893.89 | 10.1% | 5.51 | 4.10 | 40.96 | 722.84 |
| `resp_format` | cpu | 242612 | 149.0/153 | 159.53 | 159.53 | 1.8% | 0.66 | 0.51 | 4.10 | 210.64 |
| `req_total` | req | 250848 | 206.7/404 | 2407.48 | 153.60 | 1.7% | 9.60 | 8.19 | 49.15 | 2236.71 |
| `sink_stage` | sink | 149290 | 2.5/6 | 46.38 | 46.38 | 0.5% | 0.31 | 0.26 | 0.64 | 153.93 |
| `store_hit` | store | 242334 | 0.0/0 | 16.30 | 16.30 | 0.2% | 0.07 | 0.05 | 0.19 | 107.63 |
| `timer_expire` | quic | 93815 | 32.1/37 | 8.86 | 8.86 | 0.1% | 0.09 | 0.08 | 0.19 | 228.59 |
| `store_precomp` | store | 278 | 0.0/0 | 0.30 | 0.30 | 0.0% | 1.07 | 0.90 | 2.05 | 59.54 |
| `sink_flush` | sink | 13600 | 11.0/30 | 162.63 | 0.00 | 0.0% | 11.96 | 6.14 | 81.92 | 267.94 |

### Startup Breakdown

| Startup Stage | Count | Total (ms) | p50 (ms) | Max (ms) |
|---|---:|---:|---:|---:|
| `startup_store` | 1 | 633.91 | 633.91 | 633.91 |
| `startup_manifest` | 1 | 4.54 | 4.54 | 4.54 |

### Per-Worker Utilization & Skew (`server-trace`)

| Worker | Requests | Active (ms) | Idle (ms) | Active % | Sink Flush (ms) | RX QUIC/H3 (ms) | TX Flush (ms) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `worker-0` | 70037 | 2516.4 | 4740.8 | 34.7% | 33.8 | 1482.1 | 741.8 |
| `worker-1` | 72187 | 2408.2 | 4844.3 | 33.2% | 46.7 | 1383.2 | 733.6 |
| `worker-2` | 57377 | 2044.1 | 5217.1 | 28.1% | 42.2 | 1156.4 | 636.4 |
| `worker-3` | 51247 | 1906.2 | 5354.4 | 26.2% | 39.9 | 1081.2 | 594.8 |

### Per-Model Latency Attribution

| Model | Count | Total (ms) | Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `churn/v1` | 139459 | 1259.32 | 55.2% | 9.03 | 8.19 | 49.15 | 2236.37 |
| `credit/v1` | 21278 | 335.22 | 14.7% | 15.76 | 14.34 | 65.54 | 337.15 |
| `default/v1` | 23871 | 215.14 | 9.4% | 9.01 | 8.19 | 49.15 | 325.76 |
| `spend/v5` | 20324 | 170.55 | 7.5% | 8.39 | 7.17 | 40.96 | 685.70 |
| `limit/v5` | 8470 | 113.91 | 5.0% | 13.45 | 12.29 | 57.34 | 475.89 |
| `upsell/v8` | 8202 | 74.04 | 3.2% | 9.03 | 8.19 | 49.15 | 185.47 |
| `credit/v9` | 12420 | 73.28 | 3.2% | 5.90 | 5.12 | 32.77 | 206.61 |
| `fraud/v9` | 8588 | 39.95 | 1.8% | 4.65 | 4.10 | 28.67 | 135.03 |

## Visual Profile Artifacts

- **Unified Bottleneck Dashboard (open in browser)**: `profiles/bottleneck_view.html`
- **On-CPU FlameGraph SVG**: `profiles/cpu_flamegraph.svg`
- **Differential FlameGraph SVG (vs baseline)**: `profiles/cpu_diff.svg`
- **Firefox Profiler Capture (drag to profiler.firefox.com)**: `profiles/firefox_profile.perf.gz`
- **Perfetto Timeline Trace (drag to ui.perfetto.dev)**: `profiles/trace_perfetto.json`

## Diagnostic Flags

`LOCK_CONTENTION_FUTEX`, `WORKER_CPU_SKEW`, `WIRE_QUEUE_GAP_CHECK_QLOG`, `SINK_IO_DOMINATED`

