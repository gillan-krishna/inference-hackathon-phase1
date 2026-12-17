# Hill-Climb Iteration Report (profile-only)

- **Run Dir**: `/work/results/hillclimb/runs/20261217T150339Z-1424-profile-only`
- **Timestamp**: `2026-12-17T15:05:05Z`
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

- **`server-prof` loadgen** (128 conns): **51990.7 RPS**, p50=2624 us, p99=5248 us, max=12623 us, err=0.0000%
- **`server-trace` loadgen** (128 conns): **53270.5 RPS**, p50=2592 us, p99=4992 us, max=12966 us, err=0.0000%
- **CPU Efficiency (`perf stat`)**: **1.97 / 4 CPUs (49.3%)**, ctx_switches=32598/s
- **Client-vs-Server Latency Gap**: client p50=2592 us vs server pipeline p50=45 us (req=8.2 us, sink_flush=6 us) -> **gap=2547 us (98.3%)**

## Syscall Rates & Latency (from `strace`)

total=0.6721/req, recvmmsg=0.2069, sendmmsg=0.2033, pread64=0.0, io_uring_enter=0.0, write=0.0608, writev=0.0, futex=0.1301, epoll_wait=0.0591

| Syscall | % Time | Total (s) | Avg (us/call) | Calls | Calls/Req | Errors |
|---|---:|---:|---:|---:|---:|---:|
| `write` | 42.1% | 7.520 | 1205 | 6237 | 0.0608 | 0 |
| `futex` | 26.7% | 4.767 | 356 | 13354 | 0.1301 | 4979 |
| `sendmmsg` | 14.7% | 2.621 | 125 | 20868 | 0.2033 | 0 |
| `recvmmsg` | 12.0% | 2.138 | 100 | 21235 | 0.2069 | 1358 |
| `epoll_pwait2` | 4.0% | 0.711 | 117 | 6069 | 0.0591 | 0 |
| `read` | 0.5% | 0.095 | 78 | 1218 | 0.0119 | 607 |

## Memory, I/O & Worker Skew

rss_mib=81.3, cgroup_current_mib=47.19, cgroup_peak_mib=49.25, cgroup_anon_mib=0.97, cgroup_file_mib=43.38, pgmajfault_delta=13, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.222

## Top CPU Hotspots

| CPU % | Symbol |
|---:|---|
| 5.07% | `parse_infer_features_avx2` |
| 3.79% | `parse_infer_features_avx2` |
| 3.64% | `parse_infer_features_avx2` |
| 3.62% | `parse_infer_features_avx2` |
| 0.79% | `0xffffffffb1250733` |
| 0.73% | `0xffffffffb02c5d09` |
| 0.68% | `0xffffffffb02e6c0d` |
| 0.67% | `0xffffffffb02e6c0d` |
| 0.65% | `0xffffffffb0309303` |
| 0.65% | `0xffffffffb1250733` |
| 0.65% | `0xffffffffb1250733` |
| 0.64% | `0xffffffffb0309303` |
| 0.56% | `0xffffffffb0309303` |
| 0.54% | `0xffffffffb02e6c0d` |
| 0.52% | `0xffffffffb0309303` |

## Wall-Clock Stage Latency & Off-CPU Breakdown (`server-trace`, Exclusive vs Inclusive)

- Disjoint Worker Wall Time: active=**8899.6 ms (32.5%)**, idle (`epoll_wait`)=**18529.8 ms**, startup=**674.3 ms**

| Stage | Cat | Count | Avg/Max Arg | Incl (ms) | Excl (ms) | Active Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `sink_write_io` | offcpu | 15367 | 968.5/6163 | 13906.28 | 13906.28 | 156.3% | 904.94 | 917.50 | 1572.86 | 9932.50 |
| `tx_flush_dirty` | net | 175131 | 2.4/31 | 2873.12 | 2873.12 | 32.3% | 16.41 | 10.24 | 114.69 | 2250.56 |
| `rx_quic_h3` | quic | 169754 | 5.0/89 | 4957.90 | 2699.01 | 30.3% | 29.21 | 20.48 | 131.07 | 34450.56 |
| `json_parse` | cpu | 257529 | 3795.3/7369 | 1886.70 | 1886.70 | 21.2% | 7.33 | 6.14 | 40.96 | 896.69 |
| `rx_recvmmsg` | net | 169754 | 5.0/89 | 902.91 | 902.91 | 10.2% | 5.32 | 4.10 | 40.96 | 3864.30 |
| `resp_format` | cpu | 249083 | 149.0/153 | 162.61 | 162.61 | 1.8% | 0.65 | 0.51 | 3.58 | 270.63 |
| `req_total` | req | 257529 | 206.7/404 | 2258.89 | 147.80 | 1.7% | 8.77 | 8.19 | 40.96 | 900.70 |
| `sink_stage` | sink | 153217 | 2.5/6 | 43.85 | 43.85 | 0.5% | 0.29 | 0.26 | 0.64 | 214.16 |
| `store_hit` | store | 248806 | 0.0/0 | 17.60 | 17.60 | 0.2% | 0.07 | 0.06 | 0.19 | 124.81 |
| `timer_expire` | quic | 98094 | 31.9/34 | 8.62 | 8.62 | 0.1% | 0.09 | 0.06 | 0.19 | 85.03 |
| `store_precomp` | store | 277 | 0.0/0 | 0.33 | 0.33 | 0.0% | 1.20 | 0.77 | 1.28 | 93.38 |
| `sink_flush` | sink | 13705 | 11.2/27 | 157.04 | 0.00 | 0.0% | 11.46 | 6.14 | 81.92 | 258.15 |

### Startup Breakdown

| Startup Stage | Count | Total (ms) | p50 (ms) | Max (ms) |
|---|---:|---:|---:|---:|
| `startup_store` | 1 | 670.17 | 670.17 | 670.17 |
| `startup_manifest` | 1 | 4.15 | 4.15 | 4.15 |

### Per-Worker Utilization & Skew (`server-trace`)

| Worker | Requests | Active (ms) | Idle (ms) | Active % | Sink Flush (ms) | RX QUIC/H3 (ms) | TX Flush (ms) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `worker-0` | 64091 | 2328.8 | 4518.7 | 34.0% | 33.4 | 1316.5 | 740.5 |
| `worker-1` | 64538 | 2193.5 | 4667.5 | 32.0% | 41.1 | 1226.2 | 704.3 |
| `worker-2` | 60511 | 2088.1 | 4773.9 | 30.4% | 41.4 | 1149.1 | 681.2 |
| `worker-3` | 68389 | 2289.2 | 4569.8 | 33.4% | 41.2 | 1266.1 | 747.1 |

### Per-Model Latency Attribution

| Model | Count | Total (ms) | Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `churn/v1` | 143179 | 1195.17 | 55.8% | 8.35 | 7.17 | 40.96 | 900.27 |
| `credit/v1` | 21846 | 312.72 | 14.6% | 14.31 | 14.34 | 57.34 | 366.04 |
| `default/v1` | 24503 | 200.44 | 9.4% | 8.18 | 7.17 | 40.96 | 282.37 |
| `spend/v5` | 20847 | 152.15 | 7.1% | 7.30 | 7.17 | 40.96 | 296.65 |
| `limit/v5` | 8679 | 107.09 | 5.0% | 12.34 | 12.29 | 49.15 | 281.33 |
| `credit/v9` | 12774 | 68.62 | 3.2% | 5.37 | 5.12 | 28.67 | 195.03 |
| `upsell/v8` | 8431 | 67.77 | 3.2% | 8.04 | 7.17 | 40.96 | 177.49 |
| `fraud/v9` | 8824 | 36.96 | 1.7% | 4.19 | 3.58 | 24.58 | 147.87 |

## Visual Profile Artifacts

- **Unified Bottleneck Dashboard (open in browser)**: `profiles/bottleneck_view.html`
- **On-CPU FlameGraph SVG**: `profiles/cpu_flamegraph.svg`
- **Differential FlameGraph SVG (vs baseline)**: `profiles/cpu_diff.svg`
- **Firefox Profiler Capture (drag to profiler.firefox.com)**: `profiles/firefox_profile.perf.gz`
- **Perfetto Timeline Trace (drag to ui.perfetto.dev)**: `profiles/trace_perfetto.json`

## Diagnostic Flags

`LOCK_CONTENTION_FUTEX`, `LOW_CPU_UTIL_OFFCPU_STALL`, `WIRE_QUEUE_GAP_CHECK_QLOG`, `SINK_IO_DOMINATED`

