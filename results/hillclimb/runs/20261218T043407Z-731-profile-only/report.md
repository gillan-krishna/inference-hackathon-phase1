# Hill-Climb Iteration Report (profile-only)

- **Run Dir**: `/work/results/hillclimb/runs/20261218T043407Z-731-profile-only`
- **Timestamp**: `2026-12-18T04:35:42Z`
- **Git**: `0000b52` (dirty=True)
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

- **`server-prof` loadgen** (128 conns): **44334.8 RPS**, p50=2976 us, p99=8576 us, max=14064 us, err=0.0000%
- **`server-trace` loadgen** (128 conns): **41308.9 RPS**, p50=3072 us, p99=10496 us, max=20952 us, err=0.0000%
- **CPU Efficiency (`perf stat`)**: **1.83 / 4 CPUs (45.7%)**, ctx_switches=33820/s
- **Client-vs-Server Latency Gap**: client p50=3072 us vs server pipeline p50=51 us (req=8.2 us, sink_flush=4 us) -> **gap=3021 us (98.4%)**

## Syscall Rates & Latency (from `strace`)

total=0.6342/req, recvmmsg=0.2136, sendmmsg=0.2025, pread64=0.0, io_uring_enter=0.0, write=0.0577, writev=0.0, futex=0.1249, epoll_wait=0.0272

| Syscall | % Time | Total (s) | Avg (us/call) | Calls | Calls/Req | Errors |
|---|---:|---:|---:|---:|---:|---:|
| `write` | 41.8% | 7.311 | 1156 | 6319 | 0.0577 | 0 |
| `futex` | 27.6% | 4.826 | 352 | 13683 | 0.1249 | 5216 |
| `sendmmsg` | 15.7% | 2.746 | 123 | 22180 | 0.2025 | 0 |
| `recvmmsg` | 12.0% | 2.109 | 90 | 23394 | 0.2136 | 1994 |
| `epoll_pwait2` | 2.6% | 0.450 | 151 | 2974 | 0.0272 | 0 |
| `read` | 0.4% | 0.065 | 71 | 904 | 0.0083 | 451 |

## Memory, I/O & Worker Skew

rss_mib=202.28, cgroup_current_mib=47.21, cgroup_peak_mib=49.46, cgroup_anon_mib=0.98, cgroup_file_mib=43.48, pgmajfault_delta=12, phys_read_bytes_per_req=810.44, worker_cpu_skew_ratio=1.186

## Top CPU Hotspots

| CPU % | Symbol |
|---:|---|
| 4.10% | `parse_infer_features_avx2` |
| 3.54% | `parse_infer_features_avx2` |
| 3.25% | `parse_infer_features_avx2` |
| 3.24% | `0xffffffff812e6c0d` |
| 2.93% | `parse_infer_features_avx2` |
| 1.71% | `0xffffffff82250733` |
| 1.61% | `0xffffffff82250733` |
| 1.52% | `0xffffffff82250733` |
| 1.48% | `0xffffffff82250733` |
| 1.10% | `0xffffffff81309303` |
| 0.90% | `0xffffffff82250f2b` |
| 0.78% | `0xffffffff812c5d09` |
| 0.50% | `0xffffffff812e6c0d` |

## Wall-Clock Stage Latency & Off-CPU Breakdown (`server-trace`, Exclusive vs Inclusive)

- Disjoint Worker Wall Time: active=**6916.8 ms (24.3%)**, idle (`epoll_wait`)=**21497.9 ms**, startup=**41.1 ms**

| Stage | Cat | Count | Avg/Max Arg | Incl (ms) | Excl (ms) | Active Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `store_cold_pread` | offcpu | 38147 | 402.5/2048 | 53152.90 | 53152.90 | 768.5% | 1393.37 | 1310.72 | 4194.30 | 11657.98 |
| `sink_write_io` | offcpu | 9432 | 1109.0/6369 | 16034.92 | 16034.92 | 231.8% | 1700.06 | 1572.86 | 5242.88 | 6912.61 |
| `tx_flush_dirty` | net | 117479 | 2.6/35 | 2270.87 | 2270.87 | 32.8% | 19.33 | 10.24 | 163.84 | 1397.26 |
| `rx_quic_h3` | quic | 104022 | 1.8/70 | 4157.67 | 1944.77 | 28.1% | 39.97 | 28.67 | 229.38 | 21003.03 |
| `json_parse` | cpu | 180940 | 3793.4/7369 | 1299.29 | 1299.29 | 18.8% | 7.18 | 6.14 | 40.96 | 1931.40 |
| `rx_recvmmsg` | net | 104022 | 1.8/70 | 408.03 | 408.03 | 5.9% | 3.92 | 3.07 | 32.77 | 649.18 |
| `store_hit` | store | 136796 | 401.1/2048 | 134.74 | 134.74 | 1.9% | 0.98 | 0.77 | 5.12 | 257.85 |
| `resp_format` | cpu | 174959 | 149.0/153 | 102.56 | 102.56 | 1.5% | 0.59 | 0.38 | 5.12 | 226.79 |
| `sink_stage` | sink | 107677 | 2.5/6 | 35.42 | 35.42 | 0.5% | 0.33 | 0.26 | 0.64 | 980.98 |
| `timer_expire` | quic | 75111 | 31.7/36 | 7.52 | 7.52 | 0.1% | 0.10 | 0.06 | 0.38 | 52.68 |
| `req_total` | req | 180940 | 206.7/404 | 2212.90 | 0.00 | 0.0% | 12.23 | 8.19 | 81.92 | 1934.69 |
| `sink_flush` | sink | 7605 | 14.2/30 | 72.75 | 0.00 | 0.0% | 9.57 | 3.58 | 81.92 | 474.11 |

### Startup Breakdown

| Startup Stage | Count | Total (ms) | p50 (ms) | Max (ms) |
|---|---:|---:|---:|---:|
| `startup_store` | 1 | 35.99 | 35.99 | 35.99 |
| `startup_manifest` | 1 | 5.12 | 5.12 | 5.12 |

### Per-Worker Utilization & Skew (`server-trace`)

| Worker | Requests | Active (ms) | Idle (ms) | Active % | Sink Flush (ms) | RX QUIC/H3 (ms) | TX Flush (ms) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `worker-0` | 50066 | 2021.6 | 5065.2 | 28.5% | 16.9 | 1232.0 | 649.8 |
| `worker-1` | 41480 | 1559.8 | 5554.8 | 21.9% | 19.6 | 928.1 | 518.8 |
| `worker-2` | 42908 | 1638.5 | 5469.1 | 23.1% | 17.5 | 982.5 | 541.9 |
| `worker-3` | 46486 | 1697.0 | 5408.8 | 23.9% | 18.7 | 1015.0 | 560.4 |

### Per-Model Latency Attribution

| Model | Count | Total (ms) | Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `churn/v1` | 100606 | 1107.37 | 55.6% | 11.01 | 7.17 | 81.92 | 744.02 |
| `credit/v1` | 15299 | 266.16 | 13.4% | 17.40 | 12.29 | 98.30 | 1934.26 |
| `default/v1` | 17216 | 190.99 | 9.6% | 11.09 | 7.17 | 81.92 | 640.90 |
| `spend/v5` | 14631 | 151.58 | 7.6% | 10.36 | 7.17 | 81.92 | 974.54 |
| `limit/v5` | 6076 | 92.20 | 4.6% | 15.17 | 12.29 | 81.92 | 192.26 |
| `credit/v9` | 9028 | 74.58 | 3.7% | 8.26 | 5.12 | 65.54 | 723.74 |
| `upsell/v8` | 5927 | 66.13 | 3.3% | 11.16 | 7.17 | 81.92 | 875.18 |
| `fraud/v9` | 6176 | 42.10 | 2.1% | 6.82 | 3.58 | 57.34 | 866.47 |

## Visual Profile Artifacts

- **Unified Bottleneck Dashboard (open in browser)**: `profiles/bottleneck_view.html`
- **On-CPU FlameGraph SVG**: `profiles/cpu_flamegraph.svg`
- **Differential FlameGraph SVG (vs baseline)**: `profiles/cpu_diff.svg`
- **Firefox Profiler Capture (drag to profiler.firefox.com)**: `profiles/firefox_profile.perf.gz`
- **Perfetto Timeline Trace (drag to ui.perfetto.dev)**: `profiles/trace_perfetto.json`

## Diagnostic Flags

`LOCK_CONTENTION_FUTEX`, `LOW_CPU_UTIL_OFFCPU_STALL`, `WIRE_QUEUE_GAP_CHECK_QLOG`, `SINK_IO_DOMINATED`

