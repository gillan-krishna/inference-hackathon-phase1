# Hill-Climb Iteration Report (fast)

- **Run Dir**: `/work/results/hillclimb/runs/20261217T173908Z-905-fast`
- **Timestamp**: `2026-12-17T17:44:44Z`
- **Git**: `34ad93f` (dirty=True)
- **Verdict**: **KEEP (New Best)**
- **vs Best (fast)**: Phase 1 score `185.1214` vs `177.7949` (`+4.12%`)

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
| 1 | 195.9 | 42984.1 | 219.42x | 311296 | 3104 | 100.29x | 3637248 | 5888 | 617.74x | PASS |
| 2 | 327.8 | 66070.2 | 201.56x | 208896 | 2080 | 100.43x | 2719744 | 4992 | 544.82x | PASS |
| 4 | 516.4 | 52022.1 | 100.74x | 147456 | 2592 | 56.89x | 1556480 | 5056 | 307.85x | PASS |

- **Phase 1 Composite**: `185.1214` | **Phase 2 Estimate**: `239.7574` | **Scaling 2c**: `0.7685` | **Scaling 4c**: `0.3026`

## Profiling Workload, CPU Efficiency & Latency Gap

- **`server-prof` loadgen** (128 conns): **54349.2 RPS**, p50=2560 us, p99=5184 us, max=11959 us, err=0.0000%
- **`server-trace` loadgen** (128 conns): **53031.4 RPS**, p50=2592 us, p99=4992 us, max=10777 us, err=0.0000%
- **CPU Efficiency (`perf stat`)**: **2.00 / 4 CPUs (50.0%)**, ctx_switches=34884/s
- **Client-vs-Server Latency Gap**: client p50=2592 us vs server pipeline p50=48 us (req=7.2 us, sink_flush=6 us) -> **gap=2544 us (98.1%)**

## Syscall Rates & Latency (from `strace`)

total=0.6034/req, recvmmsg=0.1973, sendmmsg=0.1924, pread64=0.0, io_uring_enter=0.0, write=0.0588, writev=0.0, futex=0.1305, epoll_wait=0.0195

| Syscall | % Time | Total (s) | Avg (us/call) | Calls | Calls/Req | Errors |
|---|---:|---:|---:|---:|---:|---:|
| `write` | 39.4% | 7.244 | 1089 | 6647 | 0.0588 | 0 |
| `futex` | 29.8% | 5.476 | 371 | 14745 | 0.1305 | 5546 |
| `sendmmsg` | 16.7% | 3.061 | 140 | 21738 | 0.1924 | 0 |
| `recvmmsg` | 12.2% | 2.237 | 100 | 22293 | 0.1973 | 1148 |
| `epoll_pwait2` | 1.7% | 0.309 | 140 | 2203 | 0.0195 | 0 |
| `read` | 0.2% | 0.046 | 84 | 549 | 0.0049 | 272 |

## Memory, I/O & Worker Skew

rss_mib=85.14, cgroup_current_mib=46.73, cgroup_peak_mib=49.3, cgroup_anon_mib=0.98, cgroup_file_mib=43.53, pgmajfault_delta=12, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.59

## Top CPU Hotspots

| CPU % | Symbol |
|---:|---|
| 5.07% | `parse_infer_features_avx2` |
| 4.23% | `parse_infer_features_avx2` |
| 3.80% | `parse_infer_features_avx2` |
| 2.70% | `parse_infer_features_avx2` |
| 0.87% | `0xffffffffb1250733` |
| 0.78% | `0xffffffffb1250733` |
| 0.70% | `0xffffffffb02e6c0d` |
| 0.66% | `0xffffffffb02c5d09` |
| 0.64% | `0xffffffffb1250733` |
| 0.63% | `0xffffffffb02e6c0d` |
| 0.61% | `0xffffffffb02e6c0d` |
| 0.60% | `0xffffffffb1250733` |
| 0.53% | `0xffffffffb0309303` |
| 0.52% | `0xffffffffb02e6c0d` |
| 0.50% | `0xffffffffb0309303` |

## Wall-Clock Stage Latency & Off-CPU Breakdown (`server-trace`, Exclusive vs Inclusive)

- Disjoint Worker Wall Time: active=**8541.7 ms (31.8%)**, idle (`epoll_wait`)=**18328.1 ms**, startup=**611.3 ms**

| Stage | Cat | Count | Avg/Max Arg | Incl (ms) | Excl (ms) | Active Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `sink_write_io` | offcpu | 16017 | 955.8/6983 | 13955.72 | 13955.72 | 163.4% | 871.31 | 917.50 | 1310.72 | 7260.81 |
| `rx_quic_h3` | quic | 173274 | 1.6/46 | 5004.10 | 2756.86 | 32.3% | 28.88 | 24.58 | 131.07 | 14788.92 |
| `tx_flush_dirty` | net | 178700 | 2.4/33 | 2733.15 | 2733.15 | 32.0% | 15.29 | 10.24 | 114.69 | 1191.98 |
| `json_parse` | cpu | 264912 | 3795.0/7369 | 1901.07 | 1901.07 | 22.3% | 7.18 | 6.14 | 40.96 | 887.05 |
| `rx_recvmmsg` | net | 173274 | 1.6/46 | 623.20 | 623.20 | 7.3% | 3.60 | 3.07 | 24.58 | 2821.81 |
| `req_total` | req | 264912 | 206.7/404 | 2247.24 | 159.57 | 1.9% | 8.48 | 7.17 | 40.96 | 890.02 |
| `resp_format` | cpu | 256216 | 149.0/153 | 122.97 | 122.97 | 1.4% | 0.48 | 0.38 | 2.56 | 218.13 |
| `sink_stage` | sink | 157626 | 2.5/6 | 46.84 | 46.84 | 0.6% | 0.30 | 0.26 | 0.64 | 146.23 |
| `store_hit` | store | 255916 | 0.0/0 | 16.50 | 16.50 | 0.2% | 0.06 | 0.05 | 0.16 | 101.16 |
| `timer_expire` | quic | 98131 | 31.9/36 | 8.17 | 8.17 | 0.1% | 0.08 | 0.06 | 0.16 | 125.88 |
| `store_precomp` | store | 300 | 0.0/0 | 0.29 | 0.29 | 0.0% | 0.96 | 0.77 | 3.58 | 59.97 |
| `sink_flush` | sink | 14620 | 10.8/31 | 173.13 | 0.00 | 0.0% | 11.84 | 6.14 | 81.92 | 247.54 |

### Startup Breakdown

| Startup Stage | Count | Total (ms) | p50 (ms) | Max (ms) |
|---|---:|---:|---:|---:|
| `startup_store` | 1 | 607.60 | 607.60 | 607.60 |
| `startup_manifest` | 1 | 3.68 | 3.68 | 3.68 |

### Per-Worker Utilization & Skew (`server-trace`)

| Worker | Requests | Active (ms) | Idle (ms) | Active % | Sink Flush (ms) | RX QUIC/H3 (ms) | TX Flush (ms) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `worker-0` | 65825 | 2232.3 | 4486.0 | 33.2% | 33.3 | 1339.3 | 697.9 |
| `worker-1` | 52408 | 1774.7 | 4947.0 | 26.4% | 44.7 | 1017.5 | 578.8 |
| `worker-2` | 73789 | 2285.0 | 4429.9 | 34.0% | 47.1 | 1331.5 | 735.9 |
| `worker-3` | 72890 | 2249.7 | 4465.2 | 33.5% | 48.0 | 1315.8 | 720.4 |

### Per-Model Latency Attribution

| Model | Count | Total (ms) | Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `churn/v1` | 147259 | 1186.78 | 55.9% | 8.06 | 7.17 | 40.96 | 889.61 |
| `credit/v1` | 22447 | 310.85 | 14.6% | 13.85 | 12.29 | 57.34 | 465.68 |
| `default/v1` | 25174 | 198.75 | 9.4% | 7.89 | 7.17 | 40.96 | 269.26 |
| `spend/v5` | 21485 | 150.59 | 7.1% | 7.01 | 6.14 | 40.96 | 248.04 |
| `limit/v5` | 8947 | 107.56 | 5.1% | 12.02 | 12.29 | 49.15 | 263.85 |
| `upsell/v8` | 8669 | 67.82 | 3.2% | 7.82 | 7.17 | 40.96 | 221.07 |
| `credit/v9` | 13143 | 66.43 | 3.1% | 5.05 | 5.12 | 24.58 | 254.62 |
| `fraud/v9` | 9092 | 35.13 | 1.7% | 3.86 | 3.58 | 14.34 | 193.87 |

## Visual Profile Artifacts

- **Unified Bottleneck Dashboard (open in browser)**: `profiles/bottleneck_view.html`
- **On-CPU FlameGraph SVG**: `profiles/cpu_flamegraph.svg`
- **Differential FlameGraph SVG (vs baseline)**: `profiles/cpu_diff.svg`
- **Firefox Profiler Capture (drag to profiler.firefox.com)**: `profiles/firefox_profile.perf.gz`
- **Perfetto Timeline Trace (drag to ui.perfetto.dev)**: `profiles/trace_perfetto.json`

## Diagnostic Flags

`LOCK_CONTENTION_FUTEX`, `WORKER_CPU_SKEW`, `WIRE_QUEUE_GAP_CHECK_QLOG`, `SINK_IO_DOMINATED`

