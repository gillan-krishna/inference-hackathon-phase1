# Hill-Climb Iteration Report (profile-only)

- **Run Dir**: `/work/results/hillclimb/runs/20261217T095837Z-1045-profile-only`
- **Timestamp**: `2026-12-17T09:59:59Z`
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

- **`server-prof` loadgen** (128 conns): **49348.6 RPS**, p50=2976 us, p99=7680 us, max=16850 us, err=0.0000%
- **`server-trace` loadgen** (128 conns): **38585.0 RPS**, p50=3200 us, p99=11776 us, max=31199 us, err=0.0000%
- **CPU Efficiency (`perf stat`)**: **2.16 / 4 CPUs (54.0%)**, ctx_switches=33883/s
- **Client-vs-Server Latency Gap**: client p50=3200 us vs server pipeline p50=40 us (req=8.2 us, sink_flush=0 us) -> **gap=3160 us (98.7%)**

## Syscall Rates & Latency (from `strace`)

total=0.563/req, recvmmsg=0.1657, sendmmsg=0.2195, pread64=0.0, io_uring_enter=0.0, write=0.1003, writev=0.0, futex=0.0242, epoll_wait=0.0459

| Syscall | % Time | Total (s) | Avg (us/call) | Calls | Calls/Req | Errors |
|---|---:|---:|---:|---:|---:|---:|
| `write` | 59.7% | 10.866 | 1046 | 10388 | 0.1003 | 0 |
| `sendmmsg` | 17.8% | 3.239 | 142 | 22727 | 0.2195 | 0 |
| `recvmmsg` | 11.0% | 2.007 | 116 | 17159 | 0.1657 | 992 |
| `futex` | 8.2% | 1.502 | 598 | 2507 | 0.0242 | 260 |
| `epoll_pwait2` | 2.8% | 0.516 | 108 | 4753 | 0.0459 | 0 |
| `read` | 0.4% | 0.067 | 87 | 766 | 0.0074 | 381 |

## Memory, I/O & Worker Skew

rss_mib=81.27, cgroup_current_mib=47.24, cgroup_peak_mib=49.32, cgroup_anon_mib=0.98, cgroup_file_mib=43.45, pgmajfault_delta=12, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.153

## Top CPU Hotspots

| CPU % | Symbol |
|---:|---|
| 4.30% | `parse_infer_features_avx2` |
| 4.13% | `parse_infer_features_avx2` |
| 3.52% | `parse_infer_features_avx2` |
| 3.52% | `parse_infer_features_avx2` |
| 0.93% | `0xffffffffb02c5d09` |
| 0.84% | `0xffffffffb1250733` |
| 0.83% | `0xffffffffb02e6c0d` |
| 0.71% | `0xffffffffb02e6c0d` |
| 0.67% | `0xffffffffb02e6c0d` |
| 0.54% | `0xffffffffb1250733` |

## Wall-Clock Stage Latency & Off-CPU Breakdown (`server-trace`, Exclusive vs Inclusive)

- Disjoint Worker Wall Time: active=**7862.7 ms (29.2%)**, idle (`epoll_wait`)=**19060.0 ms**, startup=**625.8 ms**

| Stage | Cat | Count | Avg/Max Arg | Incl (ms) | Excl (ms) | Active Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `sink_write_io` | offcpu | 20046 | 566.9/6286 | 17408.54 | 17408.54 | 221.4% | 868.43 | 917.50 | 2097.15 | 9126.59 |
| `tx_flush_dirty` | net | 139328 | 2.5/34 | 2508.74 | 2508.74 | 31.9% | 18.01 | 7.17 | 163.84 | 5538.35 |
| `rx_quic_h3` | quic | 113105 | 5.9/128 | 4511.97 | 2408.96 | 30.6% | 39.89 | 24.58 | 229.38 | 20634.51 |
| `json_parse` | cpu | 196411 | 3793.8/7369 | 1736.85 | 1736.85 | 22.1% | 8.84 | 7.17 | 49.15 | 4677.01 |
| `rx_recvmmsg` | net | 113105 | 5.9/128 | 761.29 | 761.29 | 9.7% | 6.73 | 5.12 | 49.15 | 4240.09 |
| `resp_format` | cpu | 189942 | 149.0/153 | 132.67 | 132.67 | 1.7% | 0.70 | 0.51 | 5.12 | 972.01 |
| `req_total` | req | 196411 | 206.7/404 | 2103.01 | 131.94 | 1.7% | 10.71 | 8.19 | 57.34 | 4679.59 |
| `store_hit` | store | 189726 | 0.0/0 | 63.21 | 63.21 | 0.8% | 0.33 | 0.22 | 1.79 | 1970.82 |
| `sink_stage` | sink | 116915 | 2.5/6 | 38.14 | 38.14 | 0.5% | 0.33 | 0.26 | 0.64 | 436.28 |
| `timer_expire` | quic | 80187 | 31.9/34 | 31.08 | 31.08 | 0.4% | 0.39 | 0.08 | 3.58 | 157.93 |
| `store_precomp` | store | 216 | 0.0/0 | 0.20 | 0.20 | 0.0% | 0.94 | 0.90 | 4.00 | 4.00 |
| `sink_flush` | sink | 10214 | 11.4/33 | 49.62 | 0.00 | 0.0% | 4.86 | 0.38 | 57.34 | 516.63 |

### Startup Breakdown

| Startup Stage | Count | Total (ms) | p50 (ms) | Max (ms) |
|---|---:|---:|---:|---:|
| `startup_store` | 1 | 622.47 | 622.47 | 622.47 |
| `startup_manifest` | 1 | 3.36 | 3.36 | 3.36 |

### Per-Worker Utilization & Skew (`server-trace`)

| Worker | Requests | Active (ms) | Idle (ms) | Active % | Sink Flush (ms) | RX QUIC/H3 (ms) | TX Flush (ms) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `worker-1` | 51835 | 1878.5 | 4847.1 | 27.9% | 13.6 | 1080.9 | 593.4 |
| `worker-2` | 53828 | 2011.0 | 4708.0 | 29.9% | 13.8 | 1156.0 | 639.1 |
| `worker-3` | 42342 | 1633.4 | 5110.5 | 24.2% | 11.7 | 912.0 | 533.5 |
| `worker-0` | 48406 | 2339.8 | 4394.4 | 34.8% | 10.5 | 1363.0 | 742.7 |

### Per-Model Latency Attribution

| Model | Count | Total (ms) | Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `churn/v1` | 109216 | 1102.55 | 55.3% | 10.10 | 8.19 | 57.34 | 4415.68 |
| `credit/v1` | 16600 | 292.21 | 14.7% | 17.60 | 14.34 | 81.92 | 4679.31 |
| `default/v1` | 18711 | 193.41 | 9.7% | 10.34 | 8.19 | 65.54 | 3769.46 |
| `spend/v5` | 15920 | 145.54 | 7.3% | 9.14 | 7.17 | 49.15 | 3466.94 |
| `limit/v5` | 6605 | 100.31 | 5.0% | 15.19 | 12.29 | 81.92 | 1775.90 |
| `upsell/v8` | 6441 | 64.70 | 3.2% | 10.04 | 8.19 | 49.15 | 1624.22 |
| `credit/v9` | 9749 | 61.21 | 3.1% | 6.28 | 5.12 | 40.96 | 915.39 |
| `fraud/v9` | 6700 | 34.53 | 1.7% | 5.15 | 4.10 | 28.67 | 1033.36 |

## Visual Profile Artifacts

- **Unified Bottleneck Dashboard (open in browser)**: `profiles/bottleneck_view.html`
- **On-CPU FlameGraph SVG**: `profiles/cpu_flamegraph.svg`
- **Differential FlameGraph SVG (vs baseline)**: `profiles/cpu_diff.svg`
- **Firefox Profiler Capture (drag to profiler.firefox.com)**: `profiles/firefox_profile.perf.gz`
- **Perfetto Timeline Trace (drag to ui.perfetto.dev)**: `profiles/trace_perfetto.json`

## Diagnostic Flags

`WIRE_QUEUE_GAP_CHECK_QLOG`, `SINK_IO_DOMINATED`

