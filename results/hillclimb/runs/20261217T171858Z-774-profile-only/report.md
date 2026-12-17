# Hill-Climb Iteration Report (profile-only)

- **Run Dir**: `/work/results/hillclimb/runs/20261217T171858Z-774-profile-only`
- **Timestamp**: `2026-12-17T17:20:35Z`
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

- **`server-prof` loadgen** (128 conns): **48674.6 RPS**, p50=2816 us, p99=6464 us, max=14594 us, err=0.0000%
- **`server-trace` loadgen** (128 conns): **48784.7 RPS**, p50=2816 us, p99=6272 us, max=14511 us, err=0.0000%
- **CPU Efficiency (`perf stat`)**: **2.00 / 4 CPUs (49.9%)**, ctx_switches=29174/s
- **Client-vs-Server Latency Gap**: client p50=2816 us vs server pipeline p50=49 us (req=8.2 us, sink_flush=6 us) -> **gap=2767 us (98.3%)**

## Syscall Rates & Latency (from `strace`)

total=0.6259/req, recvmmsg=0.1854, sendmmsg=0.1824, pread64=0.0, io_uring_enter=0.0, write=0.0677, writev=0.0, futex=0.1258, epoll_wait=0.053

| Syscall | % Time | Total (s) | Avg (us/call) | Calls | Calls/Req | Errors |
|---|---:|---:|---:|---:|---:|---:|
| `write` | 39.0% | 7.334 | 1215 | 6032 | 0.0677 | 0 |
| `futex` | 28.8% | 5.419 | 483 | 11208 | 0.1258 | 5367 |
| `sendmmsg` | 15.5% | 2.913 | 179 | 16249 | 0.1824 | 0 |
| `recvmmsg` | 12.2% | 2.301 | 139 | 16521 | 0.1854 | 1108 |
| `epoll_pwait2` | 3.8% | 0.712 | 150 | 4721 | 0.0530 | 0 |
| `read` | 0.6% | 0.110 | 105 | 1037 | 0.0116 | 516 |

## Memory, I/O & Worker Skew

rss_mib=81.07, cgroup_current_mib=47.07, cgroup_peak_mib=49.32, cgroup_anon_mib=0.98, cgroup_file_mib=43.34, pgmajfault_delta=11, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.33

## Top CPU Hotspots

| CPU % | Symbol |
|---:|---|
| 4.55% | `parse_infer_features_avx2` |
| 3.16% | `parse_infer_features_avx2` |
| 2.98% | `parse_infer_features_avx2` |
| 2.87% | `parse_infer_features_avx2` |
| 0.83% | `0xffffffffb1250733` |
| 0.72% | `scan_and_eval_json_number_slow.constprop.0` |
| 0.68% | `0xffffffffb02c5d09` |
| 0.67% | `0xffffffffb02e6c0d` |
| 0.66% | `0xffffffffb0309303` |
| 0.65% | `0xffffffffb1250733` |
| 0.62% | `0xffffffffb02e6c0d` |
| 0.62% | `0xffffffffb1250733` |
| 0.59% | `0xffffffffb0309303` |
| 0.59% | `0xffffffffb1250733` |

## Wall-Clock Stage Latency & Off-CPU Breakdown (`server-trace`, Exclusive vs Inclusive)

- Disjoint Worker Wall Time: active=**8753.0 ms (31.7%)**, idle (`epoll_wait`)=**18828.3 ms**, startup=**893.4 ms**

| Stage | Cat | Count | Avg/Max Arg | Incl (ms) | Excl (ms) | Active Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `sink_write_io` | offcpu | 14098 | 977.4/6617 | 13991.01 | 13991.01 | 159.8% | 992.41 | 1048.58 | 2097.15 | 7519.91 |
| `tx_flush_dirty` | net | 157575 | 2.5/32 | 2804.44 | 2804.44 | 32.0% | 17.80 | 10.24 | 163.84 | 1626.95 |
| `rx_quic_h3` | quic | 152552 | 5.2/103 | 4897.86 | 2747.86 | 31.4% | 32.11 | 24.58 | 163.84 | 29773.38 |
| `json_parse` | cpu | 238262 | 3795.5/7369 | 1788.30 | 1788.30 | 20.4% | 7.51 | 6.14 | 40.96 | 2546.55 |
| `rx_recvmmsg` | net | 152552 | 5.2/103 | 889.38 | 889.38 | 10.2% | 5.83 | 4.10 | 40.96 | 1042.02 |
| `resp_format` | cpu | 230450 | 149.0/153 | 156.91 | 156.91 | 1.8% | 0.68 | 0.51 | 4.10 | 222.70 |
| `req_total` | req | 238262 | 206.7/404 | 2150.00 | 144.81 | 1.6% | 9.02 | 8.19 | 49.15 | 2551.14 |
| `sink_stage` | sink | 141807 | 2.5/6 | 42.18 | 42.18 | 0.5% | 0.30 | 0.26 | 0.64 | 195.87 |
| `store_hit` | store | 230200 | 0.0/0 | 17.43 | 17.43 | 0.2% | 0.08 | 0.05 | 0.26 | 113.37 |
| `timer_expire` | quic | 88819 | 32.5/35 | 8.54 | 8.54 | 0.1% | 0.10 | 0.08 | 0.22 | 168.65 |
| `store_precomp` | store | 250 | 0.0/0 | 0.37 | 0.37 | 0.0% | 1.47 | 0.77 | 1.54 | 159.83 |
| `sink_flush` | sink | 12188 | 11.6/29 | 152.78 | 0.00 | 0.0% | 12.54 | 6.14 | 98.30 | 514.98 |

### Startup Breakdown

| Startup Stage | Count | Total (ms) | p50 (ms) | Max (ms) |
|---|---:|---:|---:|---:|
| `startup_store` | 1 | 888.16 | 888.16 | 888.16 |
| `startup_manifest` | 1 | 5.23 | 5.23 | 5.23 |

### Per-Worker Utilization & Skew (`server-trace`)

| Worker | Requests | Active (ms) | Idle (ms) | Active % | Sink Flush (ms) | RX QUIC/H3 (ms) | TX Flush (ms) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `worker-0` | 55938 | 2175.5 | 4719.7 | 31.6% | 30.5 | 1233.1 | 684.2 |
| `worker-1` | 56340 | 2046.5 | 4859.1 | 29.6% | 43.0 | 1127.1 | 666.9 |
| `worker-2` | 62899 | 2263.6 | 4626.9 | 32.9% | 40.0 | 1257.8 | 733.4 |
| `worker-3` | 63085 | 2267.5 | 4622.5 | 32.9% | 39.3 | 1279.8 | 720.0 |

### Per-Model Latency Attribution

| Model | Count | Total (ms) | Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `churn/v1` | 132483 | 1139.13 | 56.0% | 8.60 | 8.19 | 40.96 | 2550.63 |
| `credit/v1` | 20233 | 295.01 | 14.5% | 14.58 | 14.34 | 65.54 | 1361.27 |
| `default/v1` | 22644 | 186.90 | 9.2% | 8.25 | 7.17 | 40.96 | 543.77 |
| `spend/v5` | 19295 | 145.62 | 7.2% | 7.55 | 7.17 | 40.96 | 418.38 |
| `limit/v5` | 8023 | 101.49 | 5.0% | 12.65 | 12.29 | 57.34 | 296.09 |
| `credit/v9` | 11798 | 65.83 | 3.2% | 5.58 | 5.12 | 32.77 | 215.87 |
| `upsell/v8` | 7821 | 64.58 | 3.2% | 8.26 | 7.17 | 40.96 | 469.45 |
| `fraud/v9` | 8153 | 35.10 | 1.7% | 4.31 | 4.10 | 16.38 | 191.72 |

## Visual Profile Artifacts

- **Unified Bottleneck Dashboard (open in browser)**: `profiles/bottleneck_view.html`
- **On-CPU FlameGraph SVG**: `profiles/cpu_flamegraph.svg`
- **Differential FlameGraph SVG (vs baseline)**: `profiles/cpu_diff.svg`
- **Firefox Profiler Capture (drag to profiler.firefox.com)**: `profiles/firefox_profile.perf.gz`
- **Perfetto Timeline Trace (drag to ui.perfetto.dev)**: `profiles/trace_perfetto.json`

## Diagnostic Flags

`LOCK_CONTENTION_FUTEX`, `LOW_CPU_UTIL_OFFCPU_STALL`, `WIRE_QUEUE_GAP_CHECK_QLOG`, `SINK_IO_DOMINATED`

