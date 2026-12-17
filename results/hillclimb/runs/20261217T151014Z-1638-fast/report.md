# Hill-Climb Iteration Report (fast)

- **Run Dir**: `/work/results/hillclimb/runs/20261217T151014Z-1638-fast`
- **Timestamp**: `2026-12-17T15:16:57Z`
- **Git**: `34ad93f` (dirty=True)
- **Verdict**: **KEEP (New Best)**
- **vs Best (fast)**: Phase 1 score `177.7949` vs `164.2586` (`+8.24%`)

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
| 1 | 195.9 | 39492.7 | 201.60x | 311296 | 3424 | 90.92x | 3637248 | 6016 | 604.60x | PASS |
| 2 | 327.8 | 66191.0 | 201.93x | 208896 | 2080 | 100.43x | 2719744 | 4864 | 559.16x | PASS |
| 4 | 516.4 | 47117.4 | 91.24x | 147456 | 2816 | 52.36x | 1556480 | 5888 | 264.35x | PASS |

- **Phase 1 Composite**: `177.7949` | **Phase 2 Estimate**: `230.1466` | **Scaling 2c**: `0.838` | **Scaling 4c**: `0.2983`

## Profiling Workload, CPU Efficiency & Latency Gap

- **`server-prof` loadgen** (128 conns): **49950.1 RPS**, p50=2720 us, p99=5504 us, max=12302 us, err=0.0000%
- **`server-trace` loadgen** (128 conns): **49703.4 RPS**, p50=2688 us, p99=5312 us, max=14500 us, err=0.0000%
- **CPU Efficiency (`perf stat`)**: **2.00 / 4 CPUs (50.0%)**, ctx_switches=34186/s
- **Client-vs-Server Latency Gap**: client p50=2688 us vs server pipeline p50=49 us (req=8.2 us, sink_flush=6 us) -> **gap=2639 us (98.2%)**

## Syscall Rates & Latency (from `strace`)

total=0.6577/req, recvmmsg=0.1966, sendmmsg=0.1948, pread64=0.0, io_uring_enter=0.0, write=0.0674, writev=0.0, futex=0.1341, epoll_wait=0.0542

| Syscall | % Time | Total (s) | Avg (us/call) | Calls | Calls/Req | Errors |
|---|---:|---:|---:|---:|---:|---:|
| `write` | 39.2% | 7.282 | 1056 | 6892 | 0.0674 | 0 |
| `futex` | 29.2% | 5.421 | 395 | 13708 | 0.1341 | 5880 |
| `sendmmsg` | 15.4% | 2.864 | 143 | 19922 | 0.1948 | 0 |
| `recvmmsg` | 12.4% | 2.295 | 114 | 20102 | 0.1966 | 1095 |
| `epoll_pwait2` | 3.3% | 0.620 | 111 | 5546 | 0.0542 | 0 |
| `read` | 0.5% | 0.093 | 86 | 1081 | 0.0106 | 538 |

## Memory, I/O & Worker Skew

rss_mib=81.1, cgroup_current_mib=47.33, cgroup_peak_mib=49.68, cgroup_anon_mib=0.98, cgroup_file_mib=43.5, pgmajfault_delta=12, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.224

## Top CPU Hotspots

| CPU % | Symbol |
|---:|---|
| 4.39% | `parse_infer_features_avx2` |
| 3.71% | `parse_infer_features_avx2` |
| 3.38% | `parse_infer_features_avx2` |
| 3.28% | `parse_infer_features_avx2` |
| 0.97% | `0xffffffffb1250733` |
| 0.68% | `0xffffffffb1250733` |
| 0.67% | `0xffffffffb02e6c0d` |
| 0.65% | `0xffffffffb02e6c0d` |
| 0.61% | `0xffffffffb0309303` |
| 0.60% | `0xffffffffb1250733` |
| 0.59% | `0xffffffffb0309303` |
| 0.58% | `0xffffffffb02c5d09` |
| 0.54% | `0xffffffffb02e6c0d` |
| 0.54% | `0xffffffffb0309303` |
| 0.50% | `0xffffffffb1250733` |

## Wall-Clock Stage Latency & Off-CPU Breakdown (`server-trace`, Exclusive vs Inclusive)

- Disjoint Worker Wall Time: active=**8642.2 ms (32.0%)**, idle (`epoll_wait`)=**18375.3 ms**, startup=**576.1 ms**

| Stage | Cat | Count | Avg/Max Arg | Incl (ms) | Excl (ms) | Active Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `sink_write_io` | offcpu | 15843 | 908.4/6378 | 13869.01 | 13869.01 | 160.5% | 875.40 | 917.50 | 1310.72 | 7276.26 |
| `rx_quic_h3` | quic | 165697 | 5.0/119 | 4886.17 | 2693.11 | 31.2% | 29.49 | 24.58 | 131.07 | 14716.99 |
| `tx_flush_dirty` | net | 171256 | 2.4/34 | 2677.50 | 2677.50 | 31.0% | 15.63 | 10.24 | 114.69 | 1203.04 |
| `json_parse` | cpu | 248990 | 3795.9/7369 | 1831.55 | 1831.55 | 21.2% | 7.36 | 6.14 | 40.96 | 358.82 |
| `rx_recvmmsg` | net | 165697 | 5.0/119 | 894.77 | 894.77 | 10.3% | 5.40 | 4.10 | 40.96 | 1131.28 |
| `resp_format` | cpu | 240818 | 149.0/153 | 154.70 | 154.70 | 1.8% | 0.64 | 0.51 | 3.58 | 234.92 |
| `req_total` | req | 248990 | 206.7/404 | 2193.06 | 146.44 | 1.7% | 8.81 | 8.19 | 49.15 | 361.52 |
| `sink_stage` | sink | 148117 | 2.5/6 | 43.17 | 43.17 | 0.5% | 0.29 | 0.26 | 0.64 | 141.35 |
| `store_hit` | store | 240555 | 0.0/0 | 16.96 | 16.96 | 0.2% | 0.07 | 0.06 | 0.22 | 94.56 |
| `timer_expire` | quic | 98617 | 32.2/36 | 8.59 | 8.59 | 0.1% | 0.09 | 0.06 | 0.19 | 103.44 |
| `store_precomp` | store | 263 | 0.0/0 | 0.24 | 0.24 | 0.0% | 0.90 | 0.77 | 1.54 | 23.73 |
| `sink_flush` | sink | 14450 | 10.2/28 | 175.15 | 0.00 | 0.0% | 12.12 | 6.14 | 81.92 | 5224.35 |

### Startup Breakdown

| Startup Stage | Count | Total (ms) | p50 (ms) | Max (ms) |
|---|---:|---:|---:|---:|
| `startup_store` | 1 | 572.57 | 572.57 | 572.57 |
| `startup_manifest` | 1 | 3.52 | 3.52 | 3.52 |

### Per-Worker Utilization & Skew (`server-trace`)

| Worker | Requests | Active (ms) | Idle (ms) | Active % | Sink Flush (ms) | RX QUIC/H3 (ms) | TX Flush (ms) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `worker-0` | 65950 | 2349.6 | 4413.1 | 34.7% | 33.4 | 1360.6 | 707.7 |
| `worker-1` | 52827 | 1886.5 | 4867.9 | 27.9% | 50.0 | 1043.2 | 598.2 |
| `worker-2` | 69733 | 2294.0 | 4455.7 | 34.0% | 45.8 | 1295.9 | 713.1 |
| `worker-3` | 60480 | 2112.0 | 4638.6 | 31.3% | 45.9 | 1186.5 | 658.4 |

### Per-Model Latency Attribution

| Model | Count | Total (ms) | Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `churn/v1` | 138381 | 1157.75 | 55.8% | 8.37 | 8.19 | 40.96 | 361.31 |
| `credit/v1` | 21157 | 303.24 | 14.6% | 14.33 | 14.34 | 57.34 | 245.94 |
| `default/v1` | 23699 | 194.47 | 9.4% | 8.21 | 7.17 | 40.96 | 204.24 |
| `spend/v5` | 20148 | 146.97 | 7.1% | 7.29 | 7.17 | 40.96 | 234.64 |
| `limit/v5` | 8405 | 104.60 | 5.0% | 12.45 | 12.29 | 57.34 | 206.80 |
| `credit/v9` | 12350 | 67.26 | 3.2% | 5.45 | 5.12 | 32.77 | 206.39 |
| `upsell/v8` | 8159 | 65.93 | 3.2% | 8.08 | 7.17 | 40.96 | 191.92 |
| `fraud/v9` | 8519 | 36.35 | 1.8% | 4.27 | 3.58 | 20.48 | 329.64 |

## Visual Profile Artifacts

- **Unified Bottleneck Dashboard (open in browser)**: `profiles/bottleneck_view.html`
- **On-CPU FlameGraph SVG**: `profiles/cpu_flamegraph.svg`
- **Differential FlameGraph SVG (vs baseline)**: `profiles/cpu_diff.svg`
- **Firefox Profiler Capture (drag to profiler.firefox.com)**: `profiles/firefox_profile.perf.gz`
- **Perfetto Timeline Trace (drag to ui.perfetto.dev)**: `profiles/trace_perfetto.json`

## Diagnostic Flags

`LOCK_CONTENTION_FUTEX`, `LOW_CPU_UTIL_OFFCPU_STALL`, `WIRE_QUEUE_GAP_CHECK_QLOG`, `SINK_IO_DOMINATED`

