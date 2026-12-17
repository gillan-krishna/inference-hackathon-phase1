# Hill-Climb Iteration Report (profile-only)

- **Run Dir**: `/work/results/hillclimb/runs/20261217T095517Z-283-profile-only`
- **Timestamp**: `2026-12-17T09:56:40Z`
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

- **`server-prof` loadgen** (128 conns): **49823.9 RPS**, p50=2976 us, p99=6336 us, max=12831 us, err=0.0000%
- **`server-trace` loadgen** (128 conns): **47804.4 RPS**, p50=3040 us, p99=5632 us, max=13988 us, err=0.0000%
- **CPU Efficiency (`perf stat`)**: **2.04 / 4 CPUs (51.0%)**, ctx_switches=29920/s
- **Client-vs-Server Latency Gap**: client p50=3040 us vs server pipeline p50=43 us (req=8.2 us, sink_flush=0 us) -> **gap=2997 us (98.6%)**

## Syscall Rates & Latency (from `strace`)

total=0.5352/req, recvmmsg=0.1765, sendmmsg=0.175, pread64=0.0, io_uring_enter=0.0, write=0.0978, writev=0.0, futex=0.0266, epoll_wait=0.0493

| Syscall | % Time | Total (s) | Avg (us/call) | Calls | Calls/Req | Errors |
|---|---:|---:|---:|---:|---:|---:|
| `write` | 59.5% | 9.729 | 964 | 10091 | 0.0978 | 0 |
| `sendmmsg` | 15.8% | 2.581 | 142 | 18064 | 0.1750 | 0 |
| `recvmmsg` | 12.2% | 2.000 | 109 | 18215 | 0.1765 | 1025 |
| `futex` | 8.6% | 1.411 | 514 | 2741 | 0.0266 | 277 |
| `epoll_pwait2` | 3.4% | 0.561 | 110 | 5085 | 0.0493 | 0 |
| `read` | 0.5% | 0.085 | 80 | 1053 | 0.0102 | 523 |

## Memory, I/O & Worker Skew

rss_mib=79.29, cgroup_current_mib=47.17, cgroup_peak_mib=49.3, cgroup_anon_mib=0.98, cgroup_file_mib=43.48, pgmajfault_delta=12, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.426

## Top CPU Hotspots

| CPU % | Symbol |
|---:|---|
| 5.24% | `parse_infer_features_avx2` |
| 4.60% | `parse_infer_features_avx2` |
| 3.29% | `parse_infer_features_avx2` |
| 3.14% | `parse_infer_features_avx2` |
| 0.88% | `0xffffffffb02e6c0d` |
| 0.85% | `0xffffffffb02e6c0d` |
| 0.84% | `0xffffffffb02e6c0d` |
| 0.81% | `0xffffffffb02c5d09` |
| 0.75% | `0xffffffffb1250733` |
| 0.56% | `0xffffffffb1250733` |
| 0.54% | `0xffffffffb0ab446b` |
| 0.54% | `0xffffffffb1250733` |
| 0.52% | `0xffffffffb02e6c0d` |

## Wall-Clock Stage Latency & Off-CPU Breakdown (`server-trace`, Exclusive vs Inclusive)

- Disjoint Worker Wall Time: active=**8444.5 ms (31.2%)**, idle (`epoll_wait`)=**18626.4 ms**, startup=**607.7 ms**

| Stage | Cat | Count | Avg/Max Arg | Incl (ms) | Excl (ms) | Active Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `sink_write_io` | offcpu | 20350 | 677.4/4602 | 18102.68 | 18102.68 | 214.4% | 889.57 | 917.50 | 1572.86 | 6933.49 |
| `tx_flush_dirty` | net | 161673 | 2.4/35 | 2740.22 | 2740.22 | 32.5% | 16.95 | 10.24 | 131.07 | 2123.26 |
| `rx_quic_h3` | quic | 156432 | 5.0/82 | 4822.03 | 2578.69 | 30.5% | 30.82 | 24.58 | 163.84 | 14071.62 |
| `json_parse` | cpu | 238439 | 3795.5/7369 | 1851.13 | 1851.13 | 21.9% | 7.76 | 7.17 | 40.96 | 3699.51 |
| `rx_recvmmsg` | net | 156432 | 5.0/82 | 830.17 | 830.17 | 9.8% | 5.31 | 4.10 | 32.77 | 531.22 |
| `resp_format` | cpu | 230611 | 149.0/153 | 145.74 | 145.74 | 1.7% | 0.63 | 0.51 | 2.05 | 222.64 |
| `req_total` | req | 238439 | 206.7/404 | 2243.34 | 139.97 | 1.7% | 9.41 | 8.19 | 49.15 | 3701.66 |
| `store_hit` | store | 230367 | 0.0/0 | 66.98 | 66.98 | 0.8% | 0.29 | 0.22 | 3.07 | 222.41 |
| `sink_stage` | sink | 141885 | 2.5/6 | 39.30 | 39.30 | 0.5% | 0.28 | 0.26 | 0.64 | 193.19 |
| `timer_expire` | quic | 91469 | 32.2/41 | 8.11 | 8.11 | 0.1% | 0.09 | 0.06 | 0.19 | 89.26 |
| `store_precomp` | store | 244 | 0.0/0 | 0.22 | 0.22 | 0.0% | 0.92 | 0.90 | 2.56 | 7.51 |
| `sink_flush` | sink | 10871 | 13.1/35 | 43.97 | 0.00 | 0.0% | 4.04 | 0.38 | 49.15 | 195.04 |

### Startup Breakdown

| Startup Stage | Count | Total (ms) | p50 (ms) | Max (ms) |
|---|---:|---:|---:|---:|
| `startup_store` | 1 | 603.87 | 603.87 | 603.87 |
| `startup_manifest` | 1 | 3.82 | 3.82 | 3.82 |

### Per-Worker Utilization & Skew (`server-trace`)

| Worker | Requests | Active (ms) | Idle (ms) | Active % | Sink Flush (ms) | RX QUIC/H3 (ms) | TX Flush (ms) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `worker-0` | 48447 | 2003.2 | 4764.0 | 29.6% | 8.6 | 1152.1 | 644.8 |
| `worker-2` | 52346 | 1869.5 | 4902.1 | 27.6% | 10.2 | 1052.9 | 621.6 |
| `worker-1` | 61276 | 2078.9 | 4691.4 | 30.7% | 12.3 | 1183.3 | 677.2 |
| `worker-3` | 76370 | 2492.9 | 4268.8 | 36.9% | 12.9 | 1433.8 | 796.7 |

### Per-Model Latency Attribution

| Model | Count | Total (ms) | Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `churn/v1` | 132542 | 1167.87 | 54.9% | 8.81 | 8.19 | 40.96 | 492.25 |
| `credit/v1` | 20253 | 310.18 | 14.6% | 15.31 | 14.34 | 65.54 | 440.75 |
| `default/v1` | 22683 | 202.92 | 9.5% | 8.95 | 8.19 | 40.96 | 266.57 |
| `spend/v5` | 19304 | 157.42 | 7.4% | 8.15 | 7.17 | 40.96 | 291.87 |
| `limit/v5` | 8027 | 106.85 | 5.0% | 13.31 | 12.29 | 57.34 | 396.39 |
| `credit/v9` | 11800 | 73.73 | 3.5% | 6.25 | 5.12 | 32.77 | 3701.28 |
| `upsell/v8` | 7821 | 69.92 | 3.3% | 8.94 | 8.19 | 40.96 | 183.35 |
| `fraud/v9` | 8181 | 38.57 | 1.8% | 4.71 | 4.10 | 24.58 | 234.17 |

## Visual Profile Artifacts

- **Unified Bottleneck Dashboard (open in browser)**: `profiles/bottleneck_view.html`
- **On-CPU FlameGraph SVG**: `profiles/cpu_flamegraph.svg`
- **Differential FlameGraph SVG (vs baseline)**: `profiles/cpu_diff.svg`
- **Firefox Profiler Capture (drag to profiler.firefox.com)**: `profiles/firefox_profile.perf.gz`
- **Perfetto Timeline Trace (drag to ui.perfetto.dev)**: `profiles/trace_perfetto.json`

## Diagnostic Flags

`WORKER_CPU_SKEW`, `WIRE_QUEUE_GAP_CHECK_QLOG`, `SINK_IO_DOMINATED`

