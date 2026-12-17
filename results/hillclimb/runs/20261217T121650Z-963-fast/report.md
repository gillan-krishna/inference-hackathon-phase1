# Hill-Climb Iteration Report (fast)

- **Run Dir**: `/work/results/hillclimb/runs/20261217T121650Z-963-fast`
- **Timestamp**: `2026-12-17T12:22:41Z`
- **Git**: `34ad93f` (dirty=True)
- **Verdict**: **KEEP (New Best)**
- **vs Best (fast)**: Phase 1 score `164.2586` vs `92.2262` (`+78.10%`)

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
| 1 | 195.9 | 37395.0 | 190.89x | 311296 | 3520 | 88.44x | 3637248 | 6336 | 574.06x | PASS |
| 2 | 327.8 | 56184.7 | 171.40x | 208896 | 2592 | 80.59x | 2719744 | 5440 | 499.95x | PASS |
| 4 | 516.4 | 47937.4 | 92.83x | 147456 | 3040 | 48.51x | 1556480 | 6144 | 253.33x | PASS |

- **Phase 1 Composite**: `164.2586` | **Phase 2 Estimate**: `212.5124` | **Scaling 2c**: `0.7512` | **Scaling 4c**: `0.3205`

## Profiling Workload, CPU Efficiency & Latency Gap

- **`server-prof` loadgen** (128 conns): **48640.1 RPS**, p50=3008 us, p99=6208 us, max=12596 us, err=0.0000%
- **`server-trace` loadgen** (128 conns): **48294.8 RPS**, p50=3040 us, p99=5952 us, max=11279 us, err=0.0000%
- **CPU Efficiency (`perf stat`)**: **2.04 / 4 CPUs (50.9%)**, ctx_switches=29251/s
- **Client-vs-Server Latency Gap**: client p50=3040 us vs server pipeline p50=43 us (req=8.2 us, sink_flush=0 us) -> **gap=2997 us (98.6%)**

## Syscall Rates & Latency (from `strace`)

total=0.5725/req, recvmmsg=0.1881, sendmmsg=0.1851, pread64=0.0, io_uring_enter=0.0, write=0.1064, writev=0.0, futex=0.0298, epoll_wait=0.0526

| Syscall | % Time | Total (s) | Avg (us/call) | Calls | Calls/Req | Errors |
|---|---:|---:|---:|---:|---:|---:|
| `write` | 58.2% | 10.288 | 1071 | 9603 | 0.1064 | 0 |
| `sendmmsg` | 15.5% | 2.735 | 163 | 16715 | 0.1851 | 0 |
| `recvmmsg` | 12.1% | 2.145 | 126 | 16981 | 0.1881 | 1098 |
| `futex` | 9.9% | 1.753 | 651 | 2690 | 0.0298 | 299 |
| `epoll_pwait2` | 3.8% | 0.663 | 139 | 4752 | 0.0526 | 0 |
| `read` | 0.6% | 0.099 | 104 | 942 | 0.0104 | 465 |

## Memory, I/O & Worker Skew

rss_mib=81.34, cgroup_current_mib=47.07, cgroup_peak_mib=49.62, cgroup_anon_mib=0.99, cgroup_file_mib=43.54, pgmajfault_delta=13, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.141

## Top CPU Hotspots

| CPU % | Symbol |
|---:|---|
| 4.39% | `parse_infer_features_avx2` |
| 4.21% | `parse_infer_features_avx2` |
| 4.11% | `parse_infer_features_avx2` |
| 3.60% | `parse_infer_features_avx2` |
| 0.99% | `0xffffffffb02c5d09` |
| 0.90% | `0xffffffffb02e6c0d` |
| 0.88% | `0xffffffffb02e6c0d` |
| 0.78% | `0xffffffffb02e6c0d` |
| 0.69% | `0xffffffffb1250733` |
| 0.57% | `0xffffffffb02e6c0d` |

## Wall-Clock Stage Latency & Off-CPU Breakdown (`server-trace`, Exclusive vs Inclusive)

- Disjoint Worker Wall Time: active=**8702.3 ms (32.4%)**, idle (`epoll_wait`)=**18191.8 ms**, startup=**643.0 ms**

| Stage | Cat | Count | Avg/Max Arg | Incl (ms) | Excl (ms) | Active Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `sink_write_io` | offcpu | 20322 | 682.5/5902 | 18139.49 | 18139.49 | 208.4% | 892.60 | 917.50 | 1572.86 | 7676.11 |
| `tx_flush_dirty` | net | 158509 | 2.5/37 | 2868.27 | 2868.27 | 33.0% | 18.09 | 10.24 | 163.84 | 1792.93 |
| `rx_quic_h3` | quic | 153375 | 5.2/95 | 4923.25 | 2655.49 | 30.5% | 32.10 | 24.58 | 163.84 | 18390.85 |
| `json_parse` | cpu | 239973 | 3795.9/7369 | 1858.32 | 1858.32 | 21.4% | 7.74 | 7.17 | 40.96 | 4000.43 |
| `rx_recvmmsg` | net | 153375 | 5.2/95 | 858.46 | 858.46 | 9.9% | 5.60 | 4.10 | 40.96 | 1972.89 |
| `resp_format` | cpu | 232095 | 149.0/153 | 155.31 | 155.31 | 1.8% | 0.67 | 0.51 | 4.10 | 231.23 |
| `req_total` | req | 239973 | 206.7/404 | 2267.76 | 143.21 | 1.6% | 9.45 | 8.19 | 49.15 | 4003.42 |
| `store_hit` | store | 231839 | 0.0/0 | 69.84 | 69.84 | 0.8% | 0.30 | 0.22 | 3.07 | 278.56 |
| `sink_stage` | sink | 142762 | 2.5/6 | 40.85 | 40.85 | 0.5% | 0.29 | 0.26 | 0.64 | 198.38 |
| `timer_expire` | quic | 89657 | 32.2/41 | 6.73 | 6.73 | 0.1% | 0.07 | 0.06 | 0.16 | 65.60 |
| `store_precomp` | store | 256 | 0.0/0 | 0.23 | 0.23 | 0.0% | 0.90 | 0.77 | 4.10 | 14.18 |
| `sink_flush` | sink | 10828 | 13.2/37 | 45.54 | 0.00 | 0.0% | 4.21 | 0.38 | 49.15 | 325.35 |

### Startup Breakdown

| Startup Stage | Count | Total (ms) | p50 (ms) | Max (ms) |
|---|---:|---:|---:|---:|
| `startup_store` | 1 | 639.08 | 639.08 | 639.08 |
| `startup_manifest` | 1 | 3.88 | 3.88 | 3.88 |

### Per-Worker Utilization & Skew (`server-trace`)

| Worker | Requests | Active (ms) | Idle (ms) | Active % | Sink Flush (ms) | RX QUIC/H3 (ms) | TX Flush (ms) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `worker-0` | 57927 | 2342.2 | 4381.6 | 34.8% | 8.8 | 1351.4 | 751.6 |
| `worker-1` | 48980 | 1812.0 | 4916.0 | 26.9% | 10.2 | 1006.3 | 616.1 |
| `worker-2` | 76522 | 2539.6 | 4177.2 | 37.8% | 14.9 | 1444.2 | 828.5 |
| `worker-3` | 56544 | 2008.5 | 4716.9 | 29.9% | 11.7 | 1121.2 | 672.0 |

### Per-Model Latency Attribution

| Model | Count | Total (ms) | Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `churn/v1` | 133358 | 1192.59 | 55.4% | 8.94 | 8.19 | 49.15 | 4003.09 |
| `credit/v1` | 20399 | 310.98 | 14.5% | 15.24 | 14.34 | 65.54 | 281.65 |
| `default/v1` | 22820 | 204.75 | 9.5% | 8.97 | 8.19 | 49.15 | 1387.07 |
| `spend/v5` | 19433 | 159.19 | 7.4% | 8.19 | 7.17 | 49.15 | 328.60 |
| `limit/v5` | 8085 | 105.77 | 4.9% | 13.08 | 12.29 | 57.34 | 240.59 |
| `credit/v9` | 11872 | 70.38 | 3.3% | 5.93 | 5.12 | 40.96 | 147.80 |
| `upsell/v8` | 7891 | 68.45 | 3.2% | 8.67 | 8.19 | 40.96 | 235.94 |
| `fraud/v9` | 8237 | 38.97 | 1.8% | 4.73 | 4.10 | 20.48 | 188.23 |

## Visual Profile Artifacts

- **Unified Bottleneck Dashboard (open in browser)**: `profiles/bottleneck_view.html`
- **On-CPU FlameGraph SVG**: `profiles/cpu_flamegraph.svg`
- **Firefox Profiler Capture (drag to profiler.firefox.com)**: `profiles/firefox_profile.perf.gz`
- **Perfetto Timeline Trace (drag to ui.perfetto.dev)**: `profiles/trace_perfetto.json`

## Diagnostic Flags

`WIRE_QUEUE_GAP_CHECK_QLOG`, `SINK_IO_DOMINATED`

