# Hill-Climb Iteration Report (fast)

- **Run Dir**: `/work/results/hillclimb/runs/20261218T042359Z-1449-fast`
- **Timestamp**: `2026-12-18T04:30:36Z`
- **Git**: `0000b52` (dirty=True)
- **Verdict**: **REVERT (Regression)**
- **vs Best (fast)**: Phase 1 score `156.3076` vs `185.1214` (`-15.56%`)

## Hard Gates

| Gate | Status |
|---|---|
| rulecheck_pass | PASS |
| fanalyzer_pass | PASS |
| asan_pass | PASS |
| conformance_must_pass | PASS |
| error_rate_pass | PASS |
| legacy_pass | PASS |
| slow_pass | SKIP |
| sigkill_pass | SKIP |
| nginx_20pct_gate | PASS |

## A/B Performance vs Stock Nginx

| Cores | Base RPS | Cand RPS | Thr Ratio | Base p50 (us) | Cand p50 (us) | p50 Ratio | Base p99 (us) | Cand p99 (us) | p99 Ratio | >=1.20x |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| 1 | 195.9 | 36178.8 | 184.68x | 311296 | 3616 | 86.09x | 3637248 | 7296 | 498.53x | PASS |
| 2 | 327.8 | 58398.3 | 178.15x | 208896 | 2272 | 91.94x | 2719744 | 6208 | 438.10x | PASS |
| 4 | 516.4 | 50726.4 | 98.23x | 147456 | 2720 | 54.21x | 1556480 | 6208 | 250.72x | PASS |

- **Phase 1 Composite**: `156.3076` | **Phase 2 Estimate**: `202.7707` | **Scaling 2c**: `0.8071` | **Scaling 4c**: `0.3505`

## Profiling Workload, CPU Efficiency & Latency Gap

- **`server-prof` loadgen** (128 conns): **19103.9 RPS**, p50=5824 us, p99=21248 us, max=37941 us, err=0.0000%
- **`server-trace` loadgen** (128 conns): **12314.7 RPS**, p50=9344 us, p99=27648 us, max=46410 us, err=0.0000%
- **CPU Efficiency (`perf stat`)**: **1.95 / 4 CPUs (48.6%)**, ctx_switches=27915/s
- **Client-vs-Server Latency Gap**: client p50=9344 us vs server pipeline p50=1686 us (req=14.3 us, sink_flush=1 us) -> **gap=7658 us (82.0%)**

## Syscall Rates & Latency (from `strace`)

total=0.5846/req, recvmmsg=0.1926, sendmmsg=0.1829, pread64=0.0, io_uring_enter=0.0, write=0.0596, writev=0.0, futex=0.1176, epoll_wait=0.0252

| Syscall | % Time | Total (s) | Avg (us/call) | Calls | Calls/Req | Errors |
|---|---:|---:|---:|---:|---:|---:|
| `write` | 40.5% | 6.615 | 1070 | 6177 | 0.0596 | 0 |
| `futex` | 28.3% | 4.624 | 379 | 12186 | 0.1176 | 5537 |
| `sendmmsg` | 16.5% | 2.693 | 142 | 18961 | 0.1829 | 0 |
| `recvmmsg` | 12.1% | 1.973 | 98 | 19962 | 0.1926 | 1787 |
| `epoll_pwait2` | 2.4% | 0.391 | 149 | 2611 | 0.0252 | 0 |
| `read` | 0.4% | 0.058 | 82 | 707 | 0.0068 | 352 |

## Memory, I/O & Worker Skew

rss_mib=167.23, cgroup_current_mib=46.3, cgroup_peak_mib=48.68, cgroup_anon_mib=0.97, cgroup_file_mib=42.93, pgmajfault_delta=12, phys_read_bytes_per_req=1418.94, worker_cpu_skew_ratio=1.047

## Top CPU Hotspots

| CPU % | Symbol |
|---:|---|
| 3.32% | `parse_infer_features_avx2` |
| 3.13% | `parse_infer_features_avx2` |
| 3.11% | `parse_infer_features_avx2` |
| 2.71% | `parse_infer_features_avx2` |
| 2.48% | `0xffffffff812e6c0d` |
| 2.34% | `0xffffffff812e6c0d` |
| 2.28% | `0xffffffff812e6c0d` |
| 1.42% | `0xffffffff812c5d09` |
| 1.36% | `0xffffffff82250733` |
| 1.29% | `0xffffffff82250733` |
| 1.21% | `0xffffffff812e6c0d` |
| 1.17% | `0xffffffff82250733` |
| 1.09% | `0xffffffff812e6c0d` |
| 1.02% | `0xffffffff812e6c0d` |
| 0.88% | `0xffffffff812e6c0d` |

## Wall-Clock Stage Latency & Off-CPU Breakdown (`server-trace`, Exclusive vs Inclusive)

- Disjoint Worker Wall Time: active=**19856.5 ms (67.1%)**, idle (`epoll_wait`)=**9717.5 ms**, startup=**15.4 ms**

| Stage | Cat | Count | Avg/Max Arg | Incl (ms) | Excl (ms) | Active Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `store_cold_pread` | offcpu | 24140 | 401.4/2048 | 17545.38 | 17545.38 | 88.4% | 726.82 | 655.36 | 2621.44 | 9859.46 |
| `sink_write_io` | offcpu | 7772 | 414.1/4087 | 11709.07 | 11709.07 | 59.0% | 1506.57 | 1572.86 | 3670.02 | 8992.38 |
| `rx_quic_h3` | quic | 7146 | 8.2/107 | 19062.80 | 916.85 | 4.6% | 2667.62 | 1572.86 | 12582.91 | 49726.56 |
| `tx_flush_dirty` | net | 7154 | 12.5/36 | 654.30 | 654.30 | 3.3% | 91.46 | 98.30 | 327.68 | 7064.53 |
| `json_parse` | cpu | 55820 | 3800.3/7369 | 414.62 | 414.62 | 2.1% | 7.43 | 7.17 | 32.77 | 232.94 |
| `req_total` | req | 55820 | 206.6/404 | 18145.94 | 101.38 | 0.5% | 325.08 | 14.34 | 1835.01 | 9873.82 |
| `rx_recvmmsg` | net | 7146 | 8.2/107 | 84.66 | 84.66 | 0.4% | 11.85 | 12.29 | 57.34 | 139.34 |
| `resp_format` | cpu | 54008 | 149.0/153 | 38.13 | 38.13 | 0.2% | 0.71 | 0.51 | 5.12 | 118.49 |
| `store_hit` | store | 29868 | 401.9/2048 | 32.58 | 32.58 | 0.2% | 1.09 | 0.90 | 7.17 | 98.03 |
| `sink_stage` | sink | 33044 | 2.5/6 | 13.85 | 13.85 | 0.1% | 0.42 | 0.38 | 1.02 | 110.48 |
| `timer_expire` | quic | 1964 | 23.8/36 | 1.36 | 1.36 | 0.0% | 0.69 | 0.10 | 12.29 | 56.11 |
| `sink_flush` | sink | 3588 | 9.2/28 | 53.36 | 0.00 | 0.0% | 14.87 | 0.77 | 98.30 | 179.36 |

### Startup Breakdown

| Startup Stage | Count | Total (ms) | p50 (ms) | Max (ms) |
|---|---:|---:|---:|---:|
| `startup_store` | 1 | 11.67 | 11.67 | 11.67 |
| `startup_manifest` | 1 | 3.75 | 3.75 | 3.75 |

### Per-Worker Utilization & Skew (`server-trace`)

| Worker | Requests | Active (ms) | Idle (ms) | Active % | Sink Flush (ms) | RX QUIC/H3 (ms) | TX Flush (ms) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `worker-0` | 13945 | 4977.4 | 2424.5 | 67.2% | 10.8 | 4777.2 | 166.8 |
| `worker-1` | 13721 | 4903.2 | 2480.9 | 66.4% | 15.6 | 4695.9 | 169.8 |
| `worker-2` | 14111 | 5016.2 | 2382.8 | 67.8% | 13.0 | 4820.2 | 162.4 |
| `worker-3` | 14043 | 4959.8 | 2429.3 | 67.1% | 13.9 | 4769.6 | 155.4 |

### Per-Model Latency Attribution

| Model | Count | Total (ms) | Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `churn/v1` | 30849 | 10198.92 | 56.6% | 330.61 | 10.24 | 1835.01 | 9869.91 |
| `default/v1` | 5362 | 1862.50 | 10.3% | 347.35 | 12.29 | 1835.01 | 7459.63 |
| `credit/v1` | 4802 | 1621.81 | 9.0% | 337.74 | 20.48 | 1835.01 | 7591.30 |
| `spend/v5` | 4546 | 1573.32 | 8.7% | 346.09 | 10.24 | 2097.15 | 4653.83 |
| `credit/v9` | 2776 | 878.48 | 4.9% | 316.45 | 7.17 | 1835.01 | 6914.35 |
| `limit/v5` | 1899 | 636.09 | 3.5% | 334.96 | 14.34 | 2097.15 | 5285.85 |
| `upsell/v8` | 1851 | 628.23 | 3.5% | 339.40 | 10.24 | 1835.01 | 3658.74 |
| `fraud/v9` | 1923 | 626.49 | 3.5% | 325.79 | 6.14 | 1835.01 | 5826.47 |

## Visual Profile Artifacts

- **Unified Bottleneck Dashboard (open in browser)**: `profiles/bottleneck_view.html`
- **On-CPU FlameGraph SVG**: `profiles/cpu_flamegraph.svg`
- **Differential FlameGraph SVG (vs baseline)**: `profiles/cpu_diff.svg`
- **Firefox Profiler Capture (drag to profiler.firefox.com)**: `profiles/firefox_profile.perf.gz`
- **Perfetto Timeline Trace (drag to ui.perfetto.dev)**: `profiles/trace_perfetto.json`

## Diagnostic Flags

`LOCK_CONTENTION_FUTEX`, `LOW_CPU_UTIL_OFFCPU_STALL`, `WIRE_QUEUE_GAP_CHECK_QLOG`, `SINK_IO_DOMINATED`

