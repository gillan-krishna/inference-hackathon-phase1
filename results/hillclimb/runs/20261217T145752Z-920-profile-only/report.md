# Hill-Climb Iteration Report (profile-only)

- **Run Dir**: `/work/results/hillclimb/runs/20261217T145752Z-920-profile-only`
- **Timestamp**: `2026-12-17T14:59:25Z`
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

- **`server-prof` loadgen** (128 conns): **52842.0 RPS**, p50=2592 us, p99=5376 us, max=16634 us, err=0.0000%
- **`server-trace` loadgen** (128 conns): **52246.9 RPS**, p50=2624 us, p99=5312 us, max=11731 us, err=0.0000%
- **CPU Efficiency (`perf stat`)**: **1.98 / 4 CPUs (49.5%)**, ctx_switches=32877/s
- **Client-vs-Server Latency Gap**: client p50=2624 us vs server pipeline p50=44 us (req=7.2 us, sink_flush=6 us) -> **gap=2580 us (98.3%)**

## Syscall Rates & Latency (from `strace`)

total=0.6244/req, recvmmsg=0.1854, sendmmsg=0.1824, pread64=0.0, io_uring_enter=0.0, write=0.0634, writev=0.0, futex=0.1309, epoll_wait=0.0519

| Syscall | % Time | Total (s) | Avg (us/call) | Calls | Calls/Req | Errors |
|---|---:|---:|---:|---:|---:|---:|
| `write` | 39.6% | 7.027 | 1080 | 6501 | 0.0634 | 0 |
| `futex` | 28.9% | 5.129 | 382 | 13411 | 0.1309 | 5539 |
| `sendmmsg` | 15.2% | 2.688 | 143 | 18687 | 0.1824 | 0 |
| `recvmmsg` | 12.1% | 2.145 | 112 | 18999 | 0.1854 | 1207 |
| `epoll_pwait2` | 3.6% | 0.644 | 121 | 5322 | 0.0519 | 0 |
| `read` | 0.5% | 0.089 | 84 | 1053 | 0.0103 | 522 |

## Memory, I/O & Worker Skew

rss_mib=81.21, cgroup_current_mib=75.62, cgroup_peak_mib=77.89, cgroup_anon_mib=0.98, cgroup_file_mib=71.82, pgmajfault_delta=35, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.3

## Top CPU Hotspots

| CPU % | Symbol |
|---:|---|
| 4.79% | `parse_infer_features_avx2` |
| 4.56% | `parse_infer_features_avx2` |
| 3.88% | `parse_infer_features_avx2` |
| 3.24% | `parse_infer_features_avx2` |
| 0.68% | `0xffffffffb1250733` |
| 0.63% | `0xffffffffb02e6c0d` |
| 0.60% | `0xffffffffb1250733` |
| 0.57% | `0xffffffffb02c5d09` |
| 0.57% | `0xffffffffb0309303` |
| 0.55% | `0xffffffffb0309303` |
| 0.53% | `0xffffffffb02e6c0d` |
| 0.53% | `0xffffffffb0309303` |
| 0.52% | `0xffffffffb02e6c0d` |
| 0.50% | `0xffffffffb1250733` |

## Wall-Clock Stage Latency & Off-CPU Breakdown (`server-trace`, Exclusive vs Inclusive)

- Disjoint Worker Wall Time: active=**8630.5 ms (31.1%)**, idle (`epoll_wait`)=**19080.3 ms**, startup=**586.5 ms**

| Stage | Cat | Count | Avg/Max Arg | Incl (ms) | Excl (ms) | Active Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `sink_write_io` | offcpu | 15103 | 984.2/6199 | 14001.27 | 14001.27 | 162.2% | 927.05 | 917.50 | 1572.86 | 8772.03 |
| `tx_flush_dirty` | net | 176037 | 2.4/33 | 2759.78 | 2759.78 | 32.0% | 15.68 | 10.24 | 114.69 | 4929.13 |
| `rx_quic_h3` | quic | 170616 | 5.0/101 | 4814.58 | 2625.93 | 30.4% | 28.22 | 20.48 | 131.07 | 22141.34 |
| `json_parse` | cpu | 257045 | 3795.5/7369 | 1827.23 | 1827.23 | 21.2% | 7.11 | 6.14 | 40.96 | 3196.98 |
| `rx_recvmmsg` | net | 170616 | 5.0/101 | 885.43 | 885.43 | 10.3% | 5.19 | 4.10 | 32.77 | 1030.27 |
| `resp_format` | cpu | 248628 | 149.0/153 | 160.21 | 160.21 | 1.9% | 0.64 | 0.51 | 3.58 | 558.91 |
| `req_total` | req | 257045 | 206.6/404 | 2188.65 | 141.67 | 1.6% | 8.52 | 7.17 | 40.96 | 3199.20 |
| `sink_stage` | sink | 152975 | 2.5/6 | 41.91 | 41.91 | 0.5% | 0.27 | 0.26 | 0.64 | 352.28 |
| `store_hit` | store | 248347 | 0.0/0 | 17.33 | 17.33 | 0.2% | 0.07 | 0.05 | 0.19 | 100.99 |
| `timer_expire` | quic | 100166 | 32.1/34 | 7.37 | 7.37 | 0.1% | 0.07 | 0.06 | 0.16 | 65.40 |
| `store_precomp` | store | 281 | 0.0/0 | 0.30 | 0.30 | 0.0% | 1.07 | 0.90 | 1.54 | 37.40 |
| `sink_flush` | sink | 13751 | 11.1/30 | 163.34 | 0.00 | 0.0% | 11.88 | 6.14 | 81.92 | 2916.53 |

### Startup Breakdown

| Startup Stage | Count | Total (ms) | p50 (ms) | Max (ms) |
|---|---:|---:|---:|---:|
| `startup_store` | 1 | 581.06 | 581.06 | 581.06 |
| `startup_manifest` | 1 | 5.49 | 5.49 | 5.49 |

### Per-Worker Utilization & Skew (`server-trace`)

| Worker | Requests | Active (ms) | Idle (ms) | Active % | Sink Flush (ms) | RX QUIC/H3 (ms) | TX Flush (ms) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `worker-0` | 67920 | 2350.2 | 4580.0 | 33.9% | 32.5 | 1336.2 | 735.5 |
| `worker-1` | 56359 | 1925.6 | 5005.1 | 27.8% | 44.2 | 1054.2 | 628.5 |
| `worker-2` | 68367 | 2224.5 | 4700.1 | 32.1% | 40.3 | 1237.2 | 716.5 |
| `worker-3` | 64399 | 2130.2 | 4795.1 | 30.8% | 46.4 | 1187.0 | 679.2 |

### Per-Model Latency Attribution

| Model | Count | Total (ms) | Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `churn/v1` | 142943 | 1155.14 | 55.6% | 8.08 | 7.17 | 40.96 | 2624.76 |
| `credit/v1` | 21817 | 307.72 | 14.8% | 14.11 | 12.29 | 57.34 | 3198.89 |
| `default/v1` | 24441 | 193.66 | 9.3% | 7.92 | 7.17 | 40.96 | 834.06 |
| `spend/v5` | 20810 | 146.61 | 7.1% | 7.04 | 6.14 | 40.96 | 439.85 |
| `limit/v5` | 8658 | 106.31 | 5.1% | 12.28 | 12.29 | 57.34 | 382.27 |
| `credit/v9` | 12744 | 66.99 | 3.2% | 5.26 | 5.12 | 32.77 | 556.78 |
| `upsell/v8` | 8416 | 65.30 | 3.1% | 7.76 | 7.17 | 40.96 | 190.61 |
| `fraud/v9` | 8799 | 35.53 | 1.7% | 4.04 | 3.58 | 24.58 | 83.30 |

## Visual Profile Artifacts

- **Unified Bottleneck Dashboard (open in browser)**: `profiles/bottleneck_view.html`
- **On-CPU FlameGraph SVG**: `profiles/cpu_flamegraph.svg`
- **Differential FlameGraph SVG (vs baseline)**: `profiles/cpu_diff.svg`
- **Firefox Profiler Capture (drag to profiler.firefox.com)**: `profiles/firefox_profile.perf.gz`
- **Perfetto Timeline Trace (drag to ui.perfetto.dev)**: `profiles/trace_perfetto.json`

## Diagnostic Flags

`LOCK_CONTENTION_FUTEX`, `LOW_CPU_UTIL_OFFCPU_STALL`, `WIRE_QUEUE_GAP_CHECK_QLOG`, `SINK_IO_DOMINATED`

