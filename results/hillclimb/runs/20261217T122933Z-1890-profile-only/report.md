# Hill-Climb Iteration Report (profile-only)

- **Run Dir**: `/work/results/hillclimb/runs/20261217T122933Z-1890-profile-only`
- **Timestamp**: `2026-12-17T12:30:58Z`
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

- **`server-prof` loadgen** (128 conns): **51151.7 RPS**, p50=2688 us, p99=5696 us, max=13848 us, err=0.0000%
- **`server-trace` loadgen** (128 conns): **51992.2 RPS**, p50=2592 us, p99=5120 us, max=11553 us, err=0.0000%
- **CPU Efficiency (`perf stat`)**: **2.14 / 4 CPUs (53.6%)**, ctx_switches=33295/s
- **Client-vs-Server Latency Gap**: client p50=2592 us vs server pipeline p50=49 us (req=8.2 us, sink_flush=6 us) -> **gap=2543 us (98.1%)**

## Syscall Rates & Latency (from `strace`)

total=0.653/req, recvmmsg=0.1947, sendmmsg=0.194, pread64=0.0, io_uring_enter=0.0, write=0.0668, writev=0.0, futex=0.1333, epoll_wait=0.0535

| Syscall | % Time | Total (s) | Avg (us/call) | Calls | Calls/Req | Errors |
|---|---:|---:|---:|---:|---:|---:|
| `write` | 39.4% | 7.684 | 1095 | 7015 | 0.0668 | 0 |
| `futex` | 29.2% | 5.703 | 407 | 14007 | 0.1333 | 5944 |
| `sendmmsg` | 15.4% | 2.999 | 147 | 20381 | 0.1940 | 0 |
| `recvmmsg` | 12.1% | 2.356 | 115 | 20457 | 0.1947 | 1003 |
| `epoll_pwait2` | 3.4% | 0.659 | 117 | 5617 | 0.0535 | 0 |
| `read` | 0.5% | 0.098 | 87 | 1124 | 0.0107 | 555 |

## Memory, I/O & Worker Skew

rss_mib=81.42, cgroup_current_mib=47.63, cgroup_peak_mib=49.52, cgroup_anon_mib=0.98, cgroup_file_mib=43.5, pgmajfault_delta=12, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.202

## Top CPU Hotspots

| CPU % | Symbol |
|---:|---|
| 4.48% | `parse_infer_features_avx2` |
| 4.37% | `parse_infer_features_avx2` |
| 4.13% | `parse_infer_features_avx2` |
| 3.62% | `parse_infer_features_avx2` |
| 0.93% | `0xffffffffb1250733` |
| 0.63% | `0xffffffffb02e6c0d` |
| 0.63% | `0xffffffffb02e6c0d` |
| 0.62% | `0xffffffffb02e6c0d` |
| 0.61% | `0xffffffffb1250733` |
| 0.60% | `0xffffffffb02c5d09` |
| 0.58% | `0xffffffffb1250733` |
| 0.58% | `0xffffffffb1250733` |

## Wall-Clock Stage Latency & Off-CPU Breakdown (`server-trace`, Exclusive vs Inclusive)

- Disjoint Worker Wall Time: active=**8938.7 ms (33.4%)**, idle (`epoll_wait`)=**17847.4 ms**, startup=**611.9 ms**

| Stage | Cat | Count | Avg/Max Arg | Incl (ms) | Excl (ms) | Active Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `sink_write_io` | offcpu | 15989 | 937.8/5903 | 14016.25 | 14016.25 | 156.8% | 876.62 | 917.50 | 1310.72 | 7460.82 |
| `tx_flush_dirty` | net | 176382 | 2.4/32 | 2810.53 | 2810.53 | 31.4% | 15.93 | 10.24 | 114.69 | 2570.06 |
| `rx_quic_h3` | quic | 170906 | 5.0/81 | 5058.62 | 2669.54 | 29.9% | 29.60 | 24.58 | 131.07 | 16424.70 |
| `json_parse` | cpu | 259439 | 3795.1/7369 | 1960.28 | 1960.28 | 21.9% | 7.56 | 7.17 | 40.96 | 300.06 |
| `rx_recvmmsg` | net | 170906 | 5.0/81 | 896.34 | 896.34 | 10.0% | 5.25 | 4.10 | 32.77 | 7284.18 |
| `resp_format` | cpu | 250941 | 149.0/153 | 160.90 | 160.90 | 1.8% | 0.64 | 0.51 | 3.07 | 1087.50 |
| `req_total` | req | 259439 | 206.6/404 | 2389.08 | 149.27 | 1.7% | 9.21 | 8.19 | 49.15 | 1646.63 |
| `store_hit` | store | 250658 | 0.0/0 | 73.78 | 73.78 | 0.8% | 0.29 | 0.22 | 3.07 | 137.51 |
| `sink_stage` | sink | 154362 | 2.5/6 | 44.60 | 44.60 | 0.5% | 0.29 | 0.26 | 0.64 | 244.08 |
| `timer_expire` | quic | 99202 | 32.2/37 | 7.39 | 7.39 | 0.1% | 0.07 | 0.06 | 0.16 | 49.95 |
| `store_precomp` | store | 283 | 0.0/0 | 0.26 | 0.26 | 0.0% | 0.92 | 0.90 | 5.12 | 6.49 |
| `sink_flush` | sink | 14885 | 10.4/28 | 165.80 | 0.00 | 0.0% | 11.14 | 6.14 | 81.92 | 234.75 |

### Startup Breakdown

| Startup Stage | Count | Total (ms) | p50 (ms) | Max (ms) |
|---|---:|---:|---:|---:|
| `startup_store` | 1 | 608.55 | 608.55 | 608.55 |
| `startup_manifest` | 1 | 3.36 | 3.36 | 3.36 |

### Per-Worker Utilization & Skew (`server-trace`)

| Worker | Requests | Active (ms) | Idle (ms) | Active % | Sink Flush (ms) | RX QUIC/H3 (ms) | TX Flush (ms) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `worker-1` | 57313 | 2010.2 | 4687.3 | 30.0% | 44.9 | 1123.1 | 641.9 |
| `worker-0` | 74434 | 2559.8 | 4137.7 | 38.2% | 35.5 | 1482.2 | 781.3 |
| `worker-2` | 63051 | 2177.0 | 4518.8 | 32.5% | 42.4 | 1227.7 | 691.8 |
| `worker-3` | 64641 | 2191.7 | 4503.6 | 32.7% | 42.9 | 1225.7 | 695.5 |

### Per-Model Latency Attribution

| Model | Count | Total (ms) | Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `churn/v1` | 144246 | 1256.38 | 55.4% | 8.71 | 8.19 | 40.96 | 1646.06 |
| `credit/v1` | 21995 | 328.97 | 14.5% | 14.96 | 14.34 | 57.34 | 301.72 |
| `default/v1` | 24657 | 216.28 | 9.5% | 8.77 | 8.19 | 40.96 | 280.33 |
| `spend/v5` | 21022 | 168.17 | 7.4% | 8.00 | 7.17 | 40.96 | 1094.78 |
| `limit/v5` | 8756 | 112.46 | 5.0% | 12.84 | 12.29 | 57.34 | 277.73 |
| `credit/v9` | 12858 | 73.23 | 3.2% | 5.70 | 5.12 | 32.77 | 153.73 |
| `upsell/v8` | 8510 | 72.50 | 3.2% | 8.52 | 8.19 | 40.96 | 162.47 |
| `fraud/v9` | 8897 | 40.87 | 1.8% | 4.59 | 4.10 | 28.67 | 165.69 |

## Visual Profile Artifacts

- **Unified Bottleneck Dashboard (open in browser)**: `profiles/bottleneck_view.html`
- **On-CPU FlameGraph SVG**: `profiles/cpu_flamegraph.svg`
- **Differential FlameGraph SVG (vs baseline)**: `profiles/cpu_diff.svg`
- **Firefox Profiler Capture (drag to profiler.firefox.com)**: `profiles/firefox_profile.perf.gz`
- **Perfetto Timeline Trace (drag to ui.perfetto.dev)**: `profiles/trace_perfetto.json`

## Diagnostic Flags

`LOCK_CONTENTION_FUTEX`, `WIRE_QUEUE_GAP_CHECK_QLOG`, `SINK_IO_DOMINATED`

