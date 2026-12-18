# Hill-Climb Iteration Report (fast)

- **Run Dir**: `/work/results/hillclimb/runs/20261218T041154Z-1953-fast`
- **Timestamp**: `2026-12-18T04:17:47Z`
- **Git**: `0000b52` (dirty=True)
- **Verdict**: **REVERT (Regression)**
- **vs Best (fast)**: Phase 1 score `41.8438` vs `185.1214` (`-77.40%`)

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
| 1 | 195.9 | 5796.2 | 29.59x | 311296 | 16384 | 19.00x | 3637248 | 114688 | 31.71x | PASS |
| 2 | 327.8 | 17270.9 | 52.69x | 208896 | 6528 | 32.00x | 2719744 | 24064 | 113.02x | PASS |
| 4 | 516.4 | 35359.1 | 68.47x | 147456 | 3296 | 44.74x | 1556480 | 16896 | 92.12x | PASS |

- **Phase 1 Composite**: `41.8438` | **Phase 2 Estimate**: `54.6744` | **Scaling 2c**: `1.4898` | **Scaling 4c**: `1.5251`

## Profiling Workload, CPU Efficiency & Latency Gap

- **`server-prof` loadgen** (128 conns): **24728.7 RPS**, p50=4800 us, p99=15104 us, max=29835 us, err=0.0000%
- **`server-trace` loadgen** (128 conns): **12751.6 RPS**, p50=9216 us, p99=25856 us, max=38808 us, err=0.0000%
- **CPU Efficiency (`perf stat`)**: **2.03 / 4 CPUs (50.8%)**, ctx_switches=30967/s
- **Client-vs-Server Latency Gap**: client p50=9216 us vs server pipeline p50=1951 us (req=12.3 us, sink_flush=5 us) -> **gap=7265 us (78.8%)**

## Syscall Rates & Latency (from `strace`)

total=0.5916/req, recvmmsg=0.1918, sendmmsg=0.1822, pread64=0.0, io_uring_enter=0.0, write=0.0591, writev=0.0, futex=0.1271, epoll_wait=0.0245

| Syscall | % Time | Total (s) | Avg (us/call) | Calls | Calls/Req | Errors |
|---|---:|---:|---:|---:|---:|---:|
| `write` | 39.7% | 6.832 | 1116 | 6118 | 0.0591 | 0 |
| `futex` | 29.3% | 5.046 | 383 | 13165 | 0.1271 | 5309 |
| `sendmmsg` | 16.3% | 2.799 | 148 | 18872 | 0.1822 | 0 |
| `recvmmsg` | 12.0% | 2.062 | 103 | 19865 | 0.1918 | 1709 |
| `epoll_pwait2` | 2.4% | 0.406 | 159 | 2539 | 0.0245 | 0 |
| `read` | 0.4% | 0.068 | 94 | 720 | 0.0070 | 359 |

## Memory, I/O & Worker Skew

rss_mib=167.14, cgroup_current_mib=72.68, cgroup_peak_mib=75.05, cgroup_anon_mib=0.98, cgroup_file_mib=68.77, pgmajfault_delta=32, phys_read_bytes_per_req=1191.5, worker_cpu_skew_ratio=1.104

## Top CPU Hotspots

| CPU % | Symbol |
|---:|---|
| 3.79% | `parse_infer_features_avx2` |
| 3.36% | `parse_infer_features_avx2` |
| 3.03% | `parse_infer_features_avx2` |
| 2.86% | `parse_infer_features_avx2` |
| 2.41% | `0xffffffff812e6c0d` |
| 2.13% | `0xffffffff812e6c0d` |
| 1.94% | `0xffffffff812e6c0d` |
| 1.79% | `0xffffffff812e6c0d` |
| 1.17% | `0xffffffff82250733` |
| 1.14% | `0xffffffff82250733` |
| 1.05% | `0xffffffff82250733` |
| 0.96% | `0xffffffff812e6c0d` |
| 0.96% | `0xffffffff812c5d09` |
| 0.93% | `0xffffffff82250733` |
| 0.89% | `0xffffffff812e6c0d` |

## Wall-Clock Stage Latency & Off-CPU Breakdown (`server-trace`, Exclusive vs Inclusive)

- Disjoint Worker Wall Time: active=**19859.1 ms (77.7%)**, idle (`epoll_wait`)=**5695.8 ms**, startup=**18.0 ms**

| Stage | Cat | Count | Avg/Max Arg | Incl (ms) | Excl (ms) | Active Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `store_cold_pread` | offcpu | 24490 | 403.0/2048 | 17558.92 | 17558.92 | 88.4% | 716.98 | 655.36 | 2621.44 | 30934.22 |
| `sink_write_io` | offcpu | 8023 | 413.2/4439 | 11477.41 | 11477.41 | 57.8% | 1430.56 | 1310.72 | 3670.02 | 13004.84 |
| `rx_quic_h3` | quic | 7273 | 8.4/84 | 19069.41 | 939.52 | 4.7% | 2621.95 | 1835.01 | 12582.91 | 48337.32 |
| `tx_flush_dirty` | net | 7252 | 12.8/37 | 649.27 | 649.27 | 3.3% | 89.53 | 98.30 | 327.68 | 1573.44 |
| `json_parse` | cpu | 57556 | 3802.9/7369 | 431.29 | 431.29 | 2.2% | 7.49 | 7.17 | 32.77 | 1694.56 |
| `rx_recvmmsg` | net | 7273 | 8.4/84 | 83.91 | 83.91 | 0.4% | 11.54 | 12.29 | 57.34 | 505.10 |
| `req_total` | req | 57556 | 206.6/404 | 18129.89 | 54.63 | 0.3% | 315.00 | 12.29 | 2621.44 | 30947.30 |
| `resp_format` | cpu | 55690 | 149.0/153 | 40.37 | 40.37 | 0.2% | 0.72 | 0.51 | 5.12 | 254.40 |
| `store_hit` | store | 31200 | 400.8/2048 | 30.63 | 30.63 | 0.1% | 0.98 | 0.90 | 5.12 | 192.84 |
| `sink_stage` | sink | 34060 | 2.5/6 | 14.05 | 14.05 | 0.1% | 0.41 | 0.38 | 0.90 | 357.01 |
| `timer_expire` | quic | 1745 | 26.1/37 | 1.16 | 1.16 | 0.0% | 0.66 | 0.10 | 12.29 | 64.81 |
| `sink_flush` | sink | 3766 | 9.0/25 | 55.32 | 0.00 | 0.0% | 14.69 | 5.12 | 98.30 | 172.20 |

### Startup Breakdown

| Startup Stage | Count | Total (ms) | p50 (ms) | Max (ms) |
|---|---:|---:|---:|---:|
| `startup_store` | 1 | 11.36 | 11.36 | 11.36 |
| `startup_manifest` | 1 | 6.65 | 6.65 | 6.65 |

### Per-Worker Utilization & Skew (`server-trace`)

| Worker | Requests | Active (ms) | Idle (ms) | Active % | Sink Flush (ms) | RX QUIC/H3 (ms) | TX Flush (ms) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `worker-0` | 14319 | 4970.9 | 1423.3 | 77.7% | 11.7 | 4768.4 | 168.7 |
| `worker-1` | 14463 | 4977.8 | 1409.5 | 77.9% | 13.1 | 4795.9 | 149.6 |
| `worker-2` | 14230 | 4932.9 | 1449.5 | 77.3% | 15.8 | 4726.9 | 167.4 |
| `worker-3` | 14544 | 4977.5 | 1413.5 | 77.9% | 14.8 | 4778.2 | 163.6 |

### Per-Model Latency Attribution

| Model | Count | Total (ms) | Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `churn/v1` | 31798 | 10400.87 | 57.5% | 327.09 | 10.24 | 2621.44 | 30946.16 |
| `default/v1` | 5546 | 1827.30 | 10.1% | 329.48 | 10.24 | 2621.44 | 7279.17 |
| `credit/v1` | 4983 | 1593.03 | 8.8% | 319.69 | 16.38 | 2621.44 | 11489.90 |
| `spend/v5` | 4651 | 1511.04 | 8.3% | 324.88 | 10.24 | 2097.15 | 13077.50 |
| `credit/v9` | 2859 | 884.52 | 4.9% | 309.38 | 7.17 | 2097.15 | 13076.91 |
| `fraud/v9` | 1984 | 644.24 | 3.6% | 324.72 | 6.14 | 2621.44 | 7831.50 |
| `upsell/v8` | 1910 | 622.69 | 3.4% | 326.02 | 10.24 | 2621.44 | 6109.49 |
| `limit/v5` | 1959 | 614.01 | 3.4% | 313.43 | 14.34 | 2097.15 | 3401.70 |

## Visual Profile Artifacts

- **Unified Bottleneck Dashboard (open in browser)**: `profiles/bottleneck_view.html`
- **On-CPU FlameGraph SVG**: `profiles/cpu_flamegraph.svg`
- **Differential FlameGraph SVG (vs baseline)**: `profiles/cpu_diff.svg`
- **Firefox Profiler Capture (drag to profiler.firefox.com)**: `profiles/firefox_profile.perf.gz`
- **Perfetto Timeline Trace (drag to ui.perfetto.dev)**: `profiles/trace_perfetto.json`

## Diagnostic Flags

`LOCK_CONTENTION_FUTEX`, `HIGH_TAIL_P99`, `WIRE_QUEUE_GAP_CHECK_QLOG`, `SINK_IO_DOMINATED`

