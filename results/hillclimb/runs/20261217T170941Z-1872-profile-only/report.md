# Hill-Climb Iteration Report (profile-only)

- **Run Dir**: `/work/results/hillclimb/runs/20261217T170941Z-1872-profile-only`
- **Timestamp**: `2026-12-17T17:11:16Z`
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

- **`server-prof` loadgen** (128 conns): **49061.8 RPS**, p50=2752 us, p99=7552 us, max=28632 us, err=0.0000%
- **`server-trace` loadgen** (128 conns): **50818.6 RPS**, p50=2720 us, p99=5376 us, max=13809 us, err=0.0000%
- **CPU Efficiency (`perf stat`)**: **2.02 / 4 CPUs (50.5%)**, ctx_switches=30147/s
- **Client-vs-Server Latency Gap**: client p50=2720 us vs server pipeline p50=49 us (req=8.2 us, sink_flush=6 us) -> **gap=2671 us (98.2%)**

## Syscall Rates & Latency (from `strace`)

total=0.6005/req, recvmmsg=0.1762, sendmmsg=0.1721, pread64=0.0, io_uring_enter=0.0, write=0.0651, writev=0.0, futex=0.1255, epoll_wait=0.0509

| Syscall | % Time | Total (s) | Avg (us/call) | Calls | Calls/Req | Errors |
|---|---:|---:|---:|---:|---:|---:|
| `write` | 38.6% | 6.549 | 1126 | 5815 | 0.0651 | 0 |
| `futex` | 29.5% | 4.992 | 445 | 11212 | 0.1255 | 5173 |
| `sendmmsg` | 15.6% | 2.648 | 172 | 15373 | 0.1721 | 0 |
| `recvmmsg` | 12.1% | 2.044 | 129 | 15742 | 0.1762 | 1222 |
| `epoll_pwait2` | 3.6% | 0.618 | 135 | 4550 | 0.0509 | 0 |
| `read` | 0.6% | 0.096 | 99 | 966 | 0.0108 | 479 |

## Memory, I/O & Worker Skew

rss_mib=81.41, cgroup_current_mib=75.25, cgroup_peak_mib=77.29, cgroup_anon_mib=0.98, cgroup_file_mib=71.46, pgmajfault_delta=34, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.471

## Top CPU Hotspots

| CPU % | Symbol |
|---:|---|
| 4.98% | `parse_infer_features_avx2` |
| 4.94% | `parse_infer_features_avx2` |
| 4.15% | `parse_infer_features_avx2` |
| 2.79% | `parse_infer_features_avx2` |
| 0.73% | `0xffffffffb1250733` |
| 0.69% | `0xffffffffb1250733` |
| 0.68% | `0xffffffffb02e6c0d` |
| 0.63% | `0xffffffffb0309303` |
| 0.56% | `0xffffffffb02e6c0d` |
| 0.55% | `0xffffffffb02e6c0d` |
| 0.51% | `0xffffffffb02c5d09` |

## Wall-Clock Stage Latency & Off-CPU Breakdown (`server-trace`, Exclusive vs Inclusive)

- Disjoint Worker Wall Time: active=**8985.7 ms (31.6%)**, idle (`epoll_wait`)=**19422.0 ms**, startup=**701.7 ms**

| Stage | Cat | Count | Avg/Max Arg | Incl (ms) | Excl (ms) | Active Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `sink_write_io` | offcpu | 14452 | 973.9/7306 | 13880.01 | 13880.01 | 154.5% | 960.42 | 1048.58 | 1835.01 | 7280.75 |
| `tx_flush_dirty` | net | 159826 | 2.5/37 | 2859.97 | 2859.97 | 31.8% | 17.89 | 10.24 | 131.07 | 4356.46 |
| `rx_quic_h3` | quic | 154912 | 5.2/92 | 5052.02 | 2815.50 | 31.3% | 32.61 | 24.58 | 163.84 | 26607.67 |
| `json_parse` | cpu | 243461 | 3795.9/7369 | 1875.44 | 1875.44 | 20.9% | 7.70 | 7.17 | 40.96 | 3251.71 |
| `rx_recvmmsg` | net | 154912 | 5.2/92 | 896.67 | 896.67 | 10.0% | 5.79 | 4.10 | 40.96 | 1192.26 |
| `resp_format` | cpu | 235473 | 149.0/153 | 155.23 | 155.23 | 1.7% | 0.66 | 0.51 | 4.10 | 368.51 |
| `req_total` | req | 243461 | 206.7/404 | 2236.51 | 146.50 | 1.6% | 9.19 | 8.19 | 49.15 | 3256.01 |
| `sink_stage` | sink | 144857 | 2.5/6 | 42.57 | 42.57 | 0.5% | 0.29 | 0.26 | 0.64 | 528.08 |
| `store_hit` | store | 235217 | 0.0/0 | 16.53 | 16.53 | 0.2% | 0.07 | 0.06 | 0.19 | 263.75 |
| `timer_expire` | quic | 89732 | 32.5/37 | 8.15 | 8.15 | 0.1% | 0.09 | 0.06 | 0.26 | 191.32 |
| `store_precomp` | store | 256 | 0.0/0 | 0.25 | 0.25 | 0.0% | 0.96 | 0.90 | 2.05 | 17.06 |
| `sink_flush` | sink | 12781 | 11.3/31 | 168.91 | 0.00 | 0.0% | 13.21 | 6.14 | 98.30 | 2537.03 |

### Startup Breakdown

| Startup Stage | Count | Total (ms) | p50 (ms) | Max (ms) |
|---|---:|---:|---:|---:|
| `startup_store` | 1 | 697.13 | 697.13 | 697.13 |
| `startup_manifest` | 1 | 4.53 | 4.53 | 4.53 |

### Per-Worker Utilization & Skew (`server-trace`)

| Worker | Requests | Active (ms) | Idle (ms) | Active % | Sink Flush (ms) | RX QUIC/H3 (ms) | TX Flush (ms) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `worker-0` | 48219 | 2002.6 | 5101.7 | 28.2% | 31.8 | 1142.6 | 628.3 |
| `worker-1` | 69895 | 2442.4 | 4652.5 | 34.4% | 45.6 | 1376.0 | 775.9 |
| `worker-2` | 65882 | 2361.9 | 4734.0 | 33.3% | 46.4 | 1327.8 | 748.2 |
| `worker-3` | 59465 | 2178.8 | 4933.8 | 30.6% | 45.1 | 1205.5 | 707.5 |

### Per-Model Latency Attribution

| Model | Count | Total (ms) | Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `churn/v1` | 135305 | 1178.30 | 55.6% | 8.71 | 8.19 | 40.96 | 3255.54 |
| `credit/v1` | 20694 | 308.79 | 14.6% | 14.92 | 14.34 | 57.34 | 1069.23 |
| `default/v1` | 23164 | 200.64 | 9.5% | 8.66 | 8.19 | 40.96 | 1525.16 |
| `spend/v5` | 19725 | 152.49 | 7.2% | 7.73 | 7.17 | 40.96 | 487.42 |
| `limit/v5` | 8209 | 107.35 | 5.1% | 13.08 | 12.29 | 57.34 | 631.56 |
| `credit/v9` | 12061 | 67.84 | 3.2% | 5.62 | 5.12 | 32.77 | 272.87 |
| `upsell/v8` | 7980 | 67.51 | 3.2% | 8.46 | 8.19 | 40.96 | 343.64 |
| `fraud/v9` | 8335 | 38.03 | 1.8% | 4.56 | 4.10 | 28.67 | 267.81 |

## Visual Profile Artifacts

- **Unified Bottleneck Dashboard (open in browser)**: `profiles/bottleneck_view.html`
- **On-CPU FlameGraph SVG**: `profiles/cpu_flamegraph.svg`
- **Differential FlameGraph SVG (vs baseline)**: `profiles/cpu_diff.svg`
- **Firefox Profiler Capture (drag to profiler.firefox.com)**: `profiles/firefox_profile.perf.gz`
- **Perfetto Timeline Trace (drag to ui.perfetto.dev)**: `profiles/trace_perfetto.json`

## Diagnostic Flags

`LOCK_CONTENTION_FUTEX`, `WORKER_CPU_SKEW`, `WIRE_QUEUE_GAP_CHECK_QLOG`, `SINK_IO_DOMINATED`

