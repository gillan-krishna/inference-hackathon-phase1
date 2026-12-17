# Hill-Climb Iteration Report (profile-only)

- **Run Dir**: `/work/results/hillclimb/runs/20261217T100529Z-493-profile-only`
- **Timestamp**: `2026-12-17T10:06:55Z`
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

- **`server-prof` loadgen** (128 conns): **46405.4 RPS**, p50=3040 us, p99=8832 us, max=53880 us, err=0.0000%
- **`server-trace` loadgen** (128 conns): **46748.7 RPS**, p50=3264 us, p99=5760 us, max=20637 us, err=0.0000%
- **CPU Efficiency (`perf stat`)**: **2.19 / 4 CPUs (54.6%)**, ctx_switches=29523/s
- **Client-vs-Server Latency Gap**: client p50=3264 us vs server pipeline p50=50 us (req=10.2 us, sink_flush=0 us) -> **gap=3214 us (98.5%)**

## Syscall Rates & Latency (from `strace`)

total=0.5811/req, recvmmsg=0.1963, sendmmsg=0.1952, pread64=0.0, io_uring_enter=0.0, write=0.1016, writev=0.0, futex=0.0251, epoll_wait=0.0534

| Syscall | % Time | Total (s) | Avg (us/call) | Calls | Calls/Req | Errors |
|---|---:|---:|---:|---:|---:|---:|
| `write` | 60.3% | 11.543 | 1046 | 11035 | 0.1016 | 0 |
| `sendmmsg` | 15.6% | 2.981 | 140 | 21209 | 0.1952 | 0 |
| `recvmmsg` | 12.2% | 2.340 | 109 | 21332 | 0.1963 | 1058 |
| `futex` | 8.1% | 1.542 | 565 | 2727 | 0.0251 | 258 |
| `epoll_pwait2` | 3.3% | 0.628 | 108 | 5799 | 0.0534 | 0 |
| `read` | 0.5% | 0.095 | 90 | 1048 | 0.0096 | 522 |

## Memory, I/O & Worker Skew

rss_mib=81.22, cgroup_current_mib=46.75, cgroup_peak_mib=49.41, cgroup_anon_mib=0.98, cgroup_file_mib=43.4, pgmajfault_delta=14, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.312

## Top CPU Hotspots

| CPU % | Symbol |
|---:|---|
| 3.23% | `parse_infer_features_avx2` |
| 2.71% | `scan_and_eval_json_number_ptr.constprop.0` |
| 2.20% | `parse_infer_features_avx2` |
| 2.13% | `parse_infer_features_avx2` |
| 2.07% | `parse_infer_features_avx2` |
| 1.75% | `scan_and_eval_json_number_ptr.constprop.0` |
| 1.74% | `scan_and_eval_json_number_ptr.constprop.0` |
| 1.64% | `scan_and_eval_json_number_ptr.constprop.0` |
| 0.96% | `0xffffffffb02e6c0d` |
| 0.74% | `0xffffffffb02e6c0d` |
| 0.70% | `0xffffffffb02e6c0d` |
| 0.69% | `0xffffffffb02c5d09` |
| 0.66% | `0xffffffffb1250733` |
| 0.66% | `0xffffffffb1250733` |
| 0.54% | `0xffffffffb02e6c0d` |

## Wall-Clock Stage Latency & Off-CPU Breakdown (`server-trace`, Exclusive vs Inclusive)

- Disjoint Worker Wall Time: active=**8838.1 ms (32.4%)**, idle (`epoll_wait`)=**18438.8 ms**, startup=**686.4 ms**

| Stage | Cat | Count | Avg/Max Arg | Incl (ms) | Excl (ms) | Active Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `sink_write_io` | offcpu | 18651 | 713.2/5176 | 18205.84 | 18205.84 | 206.0% | 976.13 | 1048.58 | 1572.86 | 7884.36 |
| `tx_flush_dirty` | net | 148687 | 2.5/32 | 2828.59 | 2828.59 | 32.0% | 19.02 | 10.24 | 163.84 | 4970.82 |
| `rx_quic_h3` | quic | 143586 | 5.3/108 | 5106.06 | 2600.79 | 29.4% | 35.56 | 28.67 | 163.84 | 17254.43 |
| `json_parse` | cpu | 230174 | 3795.8/7369 | 2097.08 | 2097.08 | 23.7% | 9.11 | 8.19 | 49.15 | 5094.70 |
| `rx_recvmmsg` | net | 143586 | 5.3/108 | 855.51 | 855.51 | 9.7% | 5.96 | 5.12 | 40.96 | 1285.85 |
| `resp_format` | cpu | 222613 | 149.0/153 | 151.62 | 151.62 | 1.7% | 0.68 | 0.64 | 2.05 | 987.12 |
| `req_total` | req | 230174 | 206.7/404 | 2505.27 | 138.85 | 1.6% | 10.88 | 10.24 | 49.15 | 5098.93 |
| `store_hit` | store | 222369 | 0.0/0 | 68.80 | 68.80 | 0.8% | 0.31 | 0.22 | 3.07 | 153.75 |
| `sink_stage` | sink | 136900 | 2.5/6 | 48.68 | 48.68 | 0.6% | 0.36 | 0.32 | 0.77 | 2904.55 |
| `timer_expire` | quic | 82676 | 32.0/36 | 7.16 | 7.16 | 0.1% | 0.09 | 0.06 | 0.19 | 119.20 |
| `store_precomp` | store | 244 | 0.0/0 | 0.24 | 0.24 | 0.0% | 0.98 | 0.90 | 1.54 | 25.42 |
| `sink_flush` | sink | 9860 | 13.9/28 | 40.77 | 0.00 | 0.0% | 4.13 | 0.45 | 49.15 | 159.05 |

### Startup Breakdown

| Startup Stage | Count | Total (ms) | p50 (ms) | Max (ms) |
|---|---:|---:|---:|---:|
| `startup_store` | 1 | 682.24 | 682.24 | 682.24 |
| `startup_manifest` | 1 | 4.12 | 4.12 | 4.12 |

### Per-Worker Utilization & Skew (`server-trace`)

| Worker | Requests | Active (ms) | Idle (ms) | Active % | Sink Flush (ms) | RX QUIC/H3 (ms) | TX Flush (ms) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `worker-0` | 55300 | 2380.3 | 4442.2 | 34.9% | 8.5 | 1401.0 | 744.6 |
| `worker-1` | 64947 | 2337.0 | 4478.2 | 34.3% | 12.0 | 1345.6 | 749.3 |
| `worker-2` | 52252 | 1989.0 | 4833.4 | 29.1% | 10.4 | 1137.4 | 644.8 |
| `worker-3` | 57675 | 2131.7 | 4685.0 | 31.3% | 9.9 | 1222.1 | 689.9 |

### Per-Model Latency Attribution

| Model | Count | Total (ms) | Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `churn/v1` | 127905 | 1307.07 | 54.9% | 10.22 | 10.24 | 49.15 | 5098.38 |
| `credit/v1` | 19561 | 347.22 | 14.6% | 17.75 | 16.38 | 81.92 | 519.29 |
| `default/v1` | 21874 | 229.42 | 9.6% | 10.49 | 10.24 | 49.15 | 3341.16 |
| `spend/v5` | 18653 | 180.13 | 7.6% | 9.66 | 10.24 | 49.15 | 567.94 |
| `limit/v5` | 7765 | 117.89 | 4.9% | 15.18 | 14.34 | 65.54 | 1738.17 |
| `credit/v9` | 11420 | 80.19 | 3.4% | 7.02 | 6.14 | 40.96 | 2608.88 |
| `upsell/v8` | 7565 | 79.76 | 3.3% | 10.54 | 10.24 | 49.15 | 2174.54 |
| `fraud/v9` | 7870 | 41.25 | 1.7% | 5.24 | 5.12 | 24.58 | 160.86 |

## Visual Profile Artifacts

- **Unified Bottleneck Dashboard (open in browser)**: `profiles/bottleneck_view.html`
- **On-CPU FlameGraph SVG**: `profiles/cpu_flamegraph.svg`
- **Differential FlameGraph SVG (vs baseline)**: `profiles/cpu_diff.svg`
- **Firefox Profiler Capture (drag to profiler.firefox.com)**: `profiles/firefox_profile.perf.gz`
- **Perfetto Timeline Trace (drag to ui.perfetto.dev)**: `profiles/trace_perfetto.json`

## Diagnostic Flags

`WIRE_QUEUE_GAP_CHECK_QLOG`, `SINK_IO_DOMINATED`

