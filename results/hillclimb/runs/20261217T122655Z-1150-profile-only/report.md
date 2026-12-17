# Hill-Climb Iteration Report (profile-only)

- **Run Dir**: `/work/results/hillclimb/runs/20261217T122655Z-1150-profile-only`
- **Timestamp**: `2026-12-17T12:28:20Z`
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

- **`server-prof` loadgen** (128 conns): **50970.2 RPS**, p50=2688 us, p99=5504 us, max=16596 us, err=0.0000%
- **`server-trace` loadgen** (128 conns): **50205.4 RPS**, p50=2720 us, p99=5248 us, max=11545 us, err=0.0000%
- **CPU Efficiency (`perf stat`)**: **2.15 / 4 CPUs (53.7%)**, ctx_switches=32897/s
- **Client-vs-Server Latency Gap**: client p50=2720 us vs server pipeline p50=48 us (req=8.2 us, sink_flush=5 us) -> **gap=2672 us (98.2%)**

## Syscall Rates & Latency (from `strace`)

total=0.6223/req, recvmmsg=0.1836, sendmmsg=0.1815, pread64=0.0, io_uring_enter=0.0, write=0.0721, writev=0.0, futex=0.1242, epoll_wait=0.0514

| Syscall | % Time | Total (s) | Avg (us/call) | Calls | Calls/Req | Errors |
|---|---:|---:|---:|---:|---:|---:|
| `write` | 41.6% | 7.427 | 1067 | 6955 | 0.0721 | 0 |
| `futex` | 26.4% | 4.705 | 392 | 11987 | 0.1242 | 6681 |
| `sendmmsg` | 15.7% | 2.793 | 159 | 17509 | 0.1815 | 0 |
| `recvmmsg` | 12.3% | 2.204 | 124 | 17720 | 0.1836 | 1082 |
| `epoll_pwait2` | 3.5% | 0.632 | 127 | 4957 | 0.0514 | 0 |
| `read` | 0.5% | 0.089 | 96 | 922 | 0.0096 | 457 |

## Memory, I/O & Worker Skew

rss_mib=81.23, cgroup_current_mib=47.57, cgroup_peak_mib=49.48, cgroup_anon_mib=0.99, cgroup_file_mib=43.44, pgmajfault_delta=12, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.319

## Top CPU Hotspots

| CPU % | Symbol |
|---:|---|
| 5.09% | `parse_infer_features_avx2` |
| 4.41% | `parse_infer_features_avx2` |
| 3.97% | `parse_infer_features_avx2` |
| 3.23% | `parse_infer_features_avx2` |
| 0.75% | `0xffffffffb02e6c0d` |
| 0.73% | `0xffffffffb02e6c0d` |
| 0.61% | `0xffffffffb1250733` |
| 0.59% | `0xffffffffb1250733` |
| 0.58% | `0xffffffffb02e6c0d` |
| 0.57% | `0xffffffffb02e6c0d` |
| 0.57% | `0xffffffffb1250733` |
| 0.56% | `0xffffffffb1250733` |
| 0.52% | `0xffffffffb02c5d09` |

## Wall-Clock Stage Latency & Off-CPU Breakdown (`server-trace`, Exclusive vs Inclusive)

- Disjoint Worker Wall Time: active=**9042.9 ms (33.8%)**, idle (`epoll_wait`)=**17753.3 ms**, startup=**635.5 ms**

| Stage | Cat | Count | Avg/Max Arg | Incl (ms) | Excl (ms) | Active Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `sink_write_io` | offcpu | 16705 | 862.3/5812 | 14892.67 | 14892.67 | 164.7% | 891.51 | 917.50 | 1310.72 | 7662.30 |
| `tx_flush_dirty` | net | 165239 | 2.4/40 | 2940.63 | 2940.63 | 32.5% | 17.80 | 10.24 | 131.07 | 3806.37 |
| `rx_quic_h3` | quic | 160026 | 5.1/71 | 5055.60 | 2724.77 | 30.1% | 31.59 | 24.58 | 163.84 | 16468.56 |
| `json_parse` | cpu | 249196 | 3795.9/7369 | 1908.03 | 1908.03 | 21.1% | 7.66 | 7.17 | 40.96 | 3078.03 |
| `rx_recvmmsg` | net | 160026 | 5.1/71 | 894.95 | 894.95 | 9.9% | 5.59 | 4.10 | 40.96 | 472.56 |
| `resp_format` | cpu | 241027 | 149.0/153 | 158.15 | 158.15 | 1.8% | 0.66 | 0.51 | 4.10 | 628.83 |
| `req_total` | req | 249196 | 206.7/404 | 2330.83 | 150.82 | 1.7% | 9.35 | 8.19 | 49.15 | 3080.21 |
| `store_hit` | store | 240750 | 0.0/0 | 69.89 | 69.89 | 0.8% | 0.29 | 0.22 | 2.05 | 232.40 |
| `sink_stage` | sink | 148240 | 2.5/6 | 43.68 | 43.68 | 0.5% | 0.29 | 0.26 | 0.64 | 181.84 |
| `timer_expire` | quic | 92792 | 32.0/42 | 7.79 | 7.79 | 0.1% | 0.08 | 0.06 | 0.16 | 110.24 |
| `store_precomp` | store | 277 | 0.0/0 | 0.25 | 0.25 | 0.0% | 0.89 | 0.90 | 3.58 | 7.11 |
| `sink_flush` | sink | 13734 | 10.8/33 | 143.90 | 0.00 | 0.0% | 10.48 | 5.12 | 81.92 | 1052.47 |

### Startup Breakdown

| Startup Stage | Count | Total (ms) | p50 (ms) | Max (ms) |
|---|---:|---:|---:|---:|
| `startup_store` | 1 | 632.31 | 632.31 | 632.31 |
| `startup_manifest` | 1 | 3.22 | 3.22 | 3.22 |

### Per-Worker Utilization & Skew (`server-trace`)

| Worker | Requests | Active (ms) | Idle (ms) | Active % | Sink Flush (ms) | RX QUIC/H3 (ms) | TX Flush (ms) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `worker-0` | 58413 | 2251.3 | 4451.4 | 33.6% | 27.6 | 1279.5 | 715.5 |
| `worker-1` | 52938 | 1988.9 | 4711.9 | 29.7% | 37.7 | 1099.4 | 655.5 |
| `worker-2` | 81093 | 2691.5 | 4001.6 | 40.2% | 42.5 | 1515.1 | 866.3 |
| `worker-3` | 56752 | 2111.2 | 4588.4 | 31.5% | 36.1 | 1161.5 | 703.3 |

### Per-Model Latency Attribution

| Model | Count | Total (ms) | Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `churn/v1` | 138495 | 1222.24 | 55.3% | 8.82 | 8.19 | 40.96 | 676.93 |
| `credit/v1` | 21171 | 322.20 | 14.6% | 15.22 | 14.34 | 57.34 | 3079.90 |
| `default/v1` | 23706 | 209.36 | 9.5% | 8.83 | 8.19 | 40.96 | 358.89 |
| `spend/v5` | 20171 | 162.64 | 7.4% | 8.06 | 7.17 | 40.96 | 229.09 |
| `limit/v5` | 8416 | 109.77 | 5.0% | 13.04 | 12.29 | 57.34 | 229.36 |
| `upsell/v8` | 8181 | 71.83 | 3.3% | 8.78 | 8.19 | 49.15 | 190.72 |
| `credit/v9` | 12345 | 71.64 | 3.2% | 5.80 | 5.12 | 32.77 | 114.75 |
| `fraud/v9` | 8542 | 39.90 | 1.8% | 4.67 | 4.10 | 28.67 | 227.34 |

## Visual Profile Artifacts

- **Unified Bottleneck Dashboard (open in browser)**: `profiles/bottleneck_view.html`
- **On-CPU FlameGraph SVG**: `profiles/cpu_flamegraph.svg`
- **Differential FlameGraph SVG (vs baseline)**: `profiles/cpu_diff.svg`
- **Firefox Profiler Capture (drag to profiler.firefox.com)**: `profiles/firefox_profile.perf.gz`
- **Perfetto Timeline Trace (drag to ui.perfetto.dev)**: `profiles/trace_perfetto.json`

## Diagnostic Flags

`LOCK_CONTENTION_FUTEX`, `WIRE_QUEUE_GAP_CHECK_QLOG`, `SINK_IO_DOMINATED`

