# Hill-Climb Iteration Report (profile-only)

- **Run Dir**: `/work/results/hillclimb/runs/20261217T095246Z-1620-profile-only`
- **Timestamp**: `2026-12-17T09:54:11Z`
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

- **`server-prof` loadgen** (128 conns): **36740.4 RPS**, p50=3168 us, p99=11392 us, max=25392 us, err=0.0000%
- **`server-trace` loadgen** (128 conns): **47458.4 RPS**, p50=2912 us, p99=6080 us, max=10949 us, err=0.0000%
- **CPU Efficiency (`perf stat`)**: **1.36 / 4 CPUs (34.0%)**, ctx_switches=25084/s
- **Client-vs-Server Latency Gap**: client p50=2912 us vs server pipeline p50=43 us (req=8.2 us, sink_flush=0 us) -> **gap=2869 us (98.5%)**

## Syscall Rates & Latency (from `strace`)

total=0.3995/req, recvmmsg=0.116, sendmmsg=0.1139, pread64=0.0, io_uring_enter=0.0, write=0.0921, writev=0.0, futex=0.0226, epoll_wait=0.0392

| Syscall | % Time | Total (s) | Avg (us/call) | Calls | Calls/Req | Errors |
|---|---:|---:|---:|---:|---:|---:|
| `write` | 58.3% | 6.666 | 920 | 7239 | 0.0921 | 0 |
| `sendmmsg` | 16.1% | 1.838 | 205 | 8950 | 0.1139 | 0 |
| `recvmmsg` | 11.1% | 1.265 | 138 | 9112 | 0.1160 | 1240 |
| `futex` | 9.5% | 1.083 | 610 | 1773 | 0.0226 | 138 |
| `epoll_pwait2` | 4.0% | 0.457 | 148 | 3082 | 0.0392 | 0 |
| `read` | 1.1% | 0.123 | 98 | 1241 | 0.0158 | 610 |

## Memory, I/O & Worker Skew

rss_mib=81.04, cgroup_current_mib=47.19, cgroup_peak_mib=49.06, cgroup_anon_mib=0.98, cgroup_file_mib=43.14, pgmajfault_delta=12, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.723

## Top CPU Hotspots

| CPU % | Symbol |
|---:|---|
| 6.46% | `parse_infer_features_avx2` |
| 3.13% | `parse_infer_features_avx2` |
| 2.95% | `parse_infer_features_avx2` |
| 2.93% | `parse_infer_features_avx2` |
| 1.09% | `0xffffffffb02e6c0d` |
| 1.04% | `0xffffffffb02e6c0d` |
| 0.93% | `0xffffffffb02e6c0d` |
| 0.64% | `0xffffffffb02e6c0d` |
| 0.60% | `0xffffffffb0309303` |
| 0.60% | `0xffffffffb1250733` |
| 0.59% | `0xffffffffb1250f2b` |
| 0.54% | `0xffffffffb1250733` |

## Wall-Clock Stage Latency & Off-CPU Breakdown (`server-trace`, Exclusive vs Inclusive)

- Disjoint Worker Wall Time: active=**8998.5 ms (33.6%)**, idle (`epoll_wait`)=**17757.3 ms**, startup=**596.6 ms**

| Stage | Cat | Count | Avg/Max Arg | Incl (ms) | Excl (ms) | Active Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `sink_write_io` | offcpu | 20390 | 678.4/5295 | 18300.27 | 18300.27 | 203.4% | 897.51 | 917.50 | 1572.86 | 6733.19 |
| `tx_flush_dirty` | net | 162482 | 2.4/39 | 2984.57 | 2984.57 | 33.2% | 18.37 | 10.24 | 131.07 | 3294.13 |
| `rx_quic_h3` | quic | 156036 | 5.1/128 | 5096.69 | 2796.43 | 31.1% | 32.66 | 24.58 | 163.84 | 15973.44 |
| `json_parse` | cpu | 239279 | 3795.8/7369 | 1881.90 | 1881.90 | 20.9% | 7.87 | 7.17 | 40.96 | 1198.45 |
| `rx_recvmmsg` | net | 156036 | 5.1/128 | 871.71 | 871.71 | 9.7% | 5.59 | 4.10 | 40.96 | 1573.25 |
| `resp_format` | cpu | 231417 | 149.0/153 | 162.15 | 162.15 | 1.8% | 0.70 | 0.51 | 5.12 | 1141.29 |
| `req_total` | req | 239279 | 206.7/404 | 2300.26 | 145.91 | 1.6% | 9.61 | 8.19 | 49.15 | 1199.14 |
| `store_hit` | store | 231161 | 0.0/0 | 67.74 | 67.74 | 0.8% | 0.29 | 0.22 | 1.28 | 342.54 |
| `sink_stage` | sink | 142362 | 2.5/6 | 42.15 | 42.15 | 0.5% | 0.30 | 0.26 | 0.64 | 155.13 |
| `timer_expire` | quic | 91814 | 32.0/40 | 7.30 | 7.30 | 0.1% | 0.08 | 0.06 | 0.16 | 82.88 |
| `store_precomp` | store | 256 | 0.0/0 | 0.40 | 0.40 | 0.0% | 1.58 | 1.02 | 5.12 | 143.32 |
| `sink_flush` | sink | 21568 | 6.6/32 | 38.20 | 0.00 | 0.0% | 1.77 | 0.32 | 32.77 | 268.67 |

### Startup Breakdown

| Startup Stage | Count | Total (ms) | p50 (ms) | Max (ms) |
|---|---:|---:|---:|---:|
| `startup_store` | 1 | 593.03 | 593.03 | 593.03 |
| `startup_manifest` | 1 | 3.55 | 3.55 | 3.55 |

### Per-Worker Utilization & Skew (`server-trace`)

| Worker | Requests | Active (ms) | Idle (ms) | Active % | Sink Flush (ms) | RX QUIC/H3 (ms) | TX Flush (ms) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `worker-0` | 59501 | 2443.7 | 4245.0 | 36.5% | 8.7 | 1401.4 | 796.9 |
| `worker-1` | 74476 | 2565.1 | 4125.1 | 38.3% | 12.1 | 1455.8 | 845.3 |
| `worker-2` | 45489 | 1795.3 | 4897.7 | 26.8% | 7.7 | 993.3 | 617.3 |
| `worker-3` | 59813 | 2194.4 | 4489.5 | 32.8% | 9.7 | 1246.3 | 725.1 |

### Per-Model Latency Attribution

| Model | Count | Total (ms) | Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `churn/v1` | 132976 | 1202.57 | 55.2% | 9.04 | 8.19 | 49.15 | 1012.34 |
| `credit/v1` | 20349 | 316.11 | 14.5% | 15.54 | 14.34 | 65.54 | 261.69 |
| `default/v1` | 22747 | 207.65 | 9.5% | 9.13 | 8.19 | 49.15 | 335.51 |
| `spend/v5` | 19386 | 159.39 | 7.3% | 8.22 | 7.17 | 40.96 | 1025.46 |
| `limit/v5` | 8061 | 107.19 | 4.9% | 13.30 | 12.29 | 57.34 | 264.51 |
| `credit/v9` | 11847 | 73.77 | 3.4% | 6.23 | 5.12 | 40.96 | 1145.90 |
| `upsell/v8` | 7840 | 72.80 | 3.3% | 9.29 | 8.19 | 57.34 | 186.52 |
| `fraud/v9` | 8211 | 39.49 | 1.8% | 4.81 | 4.10 | 32.77 | 119.24 |

## Visual Profile Artifacts

- **Unified Bottleneck Dashboard (open in browser)**: `profiles/bottleneck_view.html`
- **On-CPU FlameGraph SVG**: `profiles/cpu_flamegraph.svg`
- **Differential FlameGraph SVG (vs baseline)**: `profiles/cpu_diff.svg`
- **Firefox Profiler Capture (drag to profiler.firefox.com)**: `profiles/firefox_profile.perf.gz`
- **Perfetto Timeline Trace (drag to ui.perfetto.dev)**: `profiles/trace_perfetto.json`

## Diagnostic Flags

`WORKER_CPU_SKEW`, `LOW_CPU_UTIL_OFFCPU_STALL`, `WIRE_QUEUE_GAP_CHECK_QLOG`, `SINK_IO_DOMINATED`

