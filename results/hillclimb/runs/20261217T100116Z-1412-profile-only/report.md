# Hill-Climb Iteration Report (profile-only)

- **Run Dir**: `/work/results/hillclimb/runs/20261217T100116Z-1412-profile-only`
- **Timestamp**: `2026-12-17T10:02:37Z`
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

- **`server-prof` loadgen** (128 conns): **51681.4 RPS**, p50=2912 us, p99=5504 us, max=14042 us, err=0.0000%
- **`server-trace` loadgen** (128 conns): **50266.1 RPS**, p50=2944 us, p99=5248 us, max=10816 us, err=0.0000%
- **CPU Efficiency (`perf stat`)**: **2.09 / 4 CPUs (52.2%)**, ctx_switches=33132/s
- **Client-vs-Server Latency Gap**: client p50=2944 us vs server pipeline p50=43 us (req=8.2 us, sink_flush=0 us) -> **gap=2901 us (98.5%)**

## Syscall Rates & Latency (from `strace`)

total=0.5582/req, recvmmsg=0.1859, sendmmsg=0.183, pread64=0.0, io_uring_enter=0.0, write=0.1014, writev=0.0, futex=0.026, epoll_wait=0.052

| Syscall | % Time | Total (s) | Avg (us/call) | Calls | Calls/Req | Errors |
|---|---:|---:|---:|---:|---:|---:|
| `write` | 59.1% | 10.653 | 994 | 10716 | 0.1014 | 0 |
| `sendmmsg` | 15.4% | 2.770 | 143 | 19348 | 0.1830 | 0 |
| `recvmmsg` | 12.3% | 2.210 | 112 | 19656 | 0.1859 | 1194 |
| `futex` | 9.0% | 1.629 | 591 | 2753 | 0.0260 | 264 |
| `epoll_pwait2` | 3.7% | 0.667 | 121 | 5493 | 0.0520 | 0 |
| `read` | 0.5% | 0.086 | 82 | 1041 | 0.0098 | 516 |

## Memory, I/O & Worker Skew

rss_mib=81.22, cgroup_current_mib=47.07, cgroup_peak_mib=49.08, cgroup_anon_mib=0.98, cgroup_file_mib=43.42, pgmajfault_delta=12, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.231

## Top CPU Hotspots

| CPU % | Symbol |
|---:|---|
| 4.90% | `parse_infer_features_avx2` |
| 4.67% | `parse_infer_features_avx2` |
| 3.97% | `parse_infer_features_avx2` |
| 3.70% | `parse_infer_features_avx2` |
| 0.92% | `0xffffffffb02e6c0d` |
| 0.86% | `0xffffffffb02c5d09` |
| 0.81% | `0xffffffffb02e6c0d` |
| 0.69% | `0xffffffffb02e6c0d` |
| 0.61% | `0xffffffffb02e6c0d` |
| 0.54% | `0xffffffffb1250733` |
| 0.53% | `0xffffffffb1250733` |

## Wall-Clock Stage Latency & Off-CPU Breakdown (`server-trace`, Exclusive vs Inclusive)

- Disjoint Worker Wall Time: active=**8713.3 ms (31.8%)**, idle (`epoll_wait`)=**18661.1 ms**, startup=**596.8 ms**

| Stage | Cat | Count | Avg/Max Arg | Incl (ms) | Excl (ms) | Active Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `sink_write_io` | offcpu | 21335 | 678.2/5075 | 18236.08 | 18236.08 | 209.3% | 854.75 | 917.50 | 1310.72 | 6864.39 |
| `tx_flush_dirty` | net | 168335 | 2.4/29 | 2844.15 | 2844.15 | 32.6% | 16.90 | 10.24 | 131.07 | 1291.33 |
| `rx_quic_h3` | quic | 162993 | 5.1/69 | 4944.16 | 2609.16 | 29.9% | 30.33 | 24.58 | 163.84 | 13574.78 |
| `json_parse` | cpu | 250292 | 3795.6/7369 | 1926.08 | 1926.08 | 22.1% | 7.70 | 7.17 | 40.96 | 922.35 |
| `rx_recvmmsg` | net | 162993 | 5.1/69 | 873.97 | 873.97 | 10.0% | 5.36 | 4.10 | 40.96 | 1332.97 |
| `resp_format` | cpu | 242085 | 149.0/153 | 155.01 | 155.01 | 1.8% | 0.64 | 0.51 | 3.07 | 194.39 |
| `req_total` | req | 250292 | 206.7/404 | 2335.00 | 145.77 | 1.7% | 9.33 | 8.19 | 49.15 | 930.79 |
| `store_hit` | store | 241812 | 0.0/0 | 66.27 | 66.27 | 0.8% | 0.27 | 0.22 | 2.56 | 157.22 |
| `sink_stage` | sink | 148940 | 2.5/6 | 41.60 | 41.60 | 0.5% | 0.28 | 0.26 | 0.64 | 181.85 |
| `timer_expire` | quic | 94933 | 32.3/34 | 8.36 | 8.36 | 0.1% | 0.09 | 0.06 | 0.16 | 170.72 |
| `store_precomp` | store | 273 | 0.0/0 | 0.27 | 0.27 | 0.0% | 0.99 | 0.90 | 2.05 | 33.66 |
| `sink_flush` | sink | 11345 | 13.1/26 | 42.64 | 0.00 | 0.0% | 3.76 | 0.38 | 40.96 | 137.68 |

### Startup Breakdown

| Startup Stage | Count | Total (ms) | p50 (ms) | Max (ms) |
|---|---:|---:|---:|---:|
| `startup_store` | 1 | 592.93 | 592.93 | 592.93 |
| `startup_manifest` | 1 | 3.87 | 3.87 | 3.87 |

### Per-Worker Utilization & Skew (`server-trace`)

| Worker | Requests | Active (ms) | Idle (ms) | Active % | Sink Flush (ms) | RX QUIC/H3 (ms) | TX Flush (ms) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `worker-0` | 54703 | 2141.4 | 4705.9 | 31.3% | 8.6 | 1223.8 | 693.0 |
| `worker-2` | 66399 | 2233.4 | 4606.9 | 32.6% | 11.3 | 1261.5 | 734.7 |
| `worker-1` | 64359 | 2141.5 | 4702.5 | 31.3% | 11.3 | 1213.3 | 700.0 |
| `worker-3` | 64831 | 2196.9 | 4645.8 | 32.1% | 11.4 | 1245.6 | 716.5 |

### Per-Model Latency Attribution

| Model | Count | Total (ms) | Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `churn/v1` | 139139 | 1225.01 | 55.2% | 8.80 | 8.19 | 40.96 | 930.61 |
| `credit/v1` | 21241 | 323.32 | 14.6% | 15.22 | 14.34 | 65.54 | 838.12 |
| `default/v1` | 23820 | 211.82 | 9.6% | 8.89 | 8.19 | 49.15 | 159.52 |
| `spend/v5` | 20266 | 161.96 | 7.3% | 7.99 | 7.17 | 40.96 | 362.32 |
| `limit/v5` | 8451 | 111.13 | 5.0% | 13.15 | 12.29 | 57.34 | 188.46 |
| `credit/v9` | 12392 | 72.46 | 3.3% | 5.85 | 5.12 | 28.67 | 129.75 |
| `upsell/v8` | 8198 | 72.13 | 3.3% | 8.80 | 8.19 | 40.96 | 191.24 |
| `fraud/v9` | 8578 | 39.45 | 1.8% | 4.60 | 4.10 | 20.48 | 253.42 |

## Visual Profile Artifacts

- **Unified Bottleneck Dashboard (open in browser)**: `profiles/bottleneck_view.html`
- **On-CPU FlameGraph SVG**: `profiles/cpu_flamegraph.svg`
- **Differential FlameGraph SVG (vs baseline)**: `profiles/cpu_diff.svg`
- **Firefox Profiler Capture (drag to profiler.firefox.com)**: `profiles/firefox_profile.perf.gz`
- **Perfetto Timeline Trace (drag to ui.perfetto.dev)**: `profiles/trace_perfetto.json`

## Diagnostic Flags

`WIRE_QUEUE_GAP_CHECK_QLOG`, `SINK_IO_DOMINATED`

