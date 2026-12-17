# Hill-Climb Iteration Report (profile-only)

- **Run Dir**: `/work/results/hillclimb/runs/20261217T121257Z-1599-profile-only`
- **Timestamp**: `2026-12-17T12:14:18Z`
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

- **`server-prof` loadgen** (128 conns): **49343.3 RPS**, p50=3072 us, p99=5952 us, max=15255 us, err=0.0000%
- **`server-trace` loadgen** (128 conns): **51117.5 RPS**, p50=2880 us, p99=5248 us, max=13854 us, err=0.0000%
- **CPU Efficiency (`perf stat`)**: **2.00 / 4 CPUs (50.1%)**, ctx_switches=30397/s
- **Client-vs-Server Latency Gap**: client p50=2880 us vs server pipeline p50=43 us (req=8.2 us, sink_flush=0 us) -> **gap=2837 us (98.5%)**

## Syscall Rates & Latency (from `strace`)

total=0.5871/req, recvmmsg=0.197, sendmmsg=0.1954, pread64=0.0, io_uring_enter=0.0, write=0.1031, writev=0.0, futex=0.0276, epoll_wait=0.0538

| Syscall | % Time | Total (s) | Avg (us/call) | Calls | Calls/Req | Errors |
|---|---:|---:|---:|---:|---:|---:|
| `write` | 59.8% | 11.013 | 1055 | 10434 | 0.1031 | 0 |
| `sendmmsg` | 15.6% | 2.876 | 145 | 19775 | 0.1954 | 0 |
| `recvmmsg` | 12.3% | 2.258 | 113 | 19934 | 0.1970 | 1034 |
| `futex` | 8.3% | 1.536 | 549 | 2796 | 0.0276 | 305 |
| `epoll_pwait2` | 3.5% | 0.635 | 116 | 5443 | 0.0538 | 0 |
| `read` | 0.5% | 0.090 | 87 | 1035 | 0.0102 | 513 |

## Memory, I/O & Worker Skew

rss_mib=81.21, cgroup_current_mib=46.96, cgroup_peak_mib=49.09, cgroup_anon_mib=0.98, cgroup_file_mib=43.43, pgmajfault_delta=13, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.634

## Top CPU Hotspots

| CPU % | Symbol |
|---:|---|
| 5.56% | `parse_infer_features_avx2` |
| 4.95% | `parse_infer_features_avx2` |
| 3.64% | `parse_infer_features_avx2` |
| 2.96% | `parse_infer_features_avx2` |
| 0.88% | `0xffffffffb1250733` |
| 0.86% | `0xffffffffb02e6c0d` |
| 0.83% | `0xffffffffb02e6c0d` |
| 0.82% | `0xffffffffb02c5d09` |
| 0.78% | `0xffffffffb02e6c0d` |

## Wall-Clock Stage Latency & Off-CPU Breakdown (`server-trace`, Exclusive vs Inclusive)

- Disjoint Worker Wall Time: active=**8586.8 ms (31.9%)**, idle (`epoll_wait`)=**18291.4 ms**, startup=**614.9 ms**

| Stage | Cat | Count | Avg/Max Arg | Incl (ms) | Excl (ms) | Active Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `sink_write_io` | offcpu | 21295 | 683.0/4792 | 18141.23 | 18141.23 | 211.3% | 851.90 | 917.50 | 1572.86 | 9955.25 |
| `tx_flush_dirty` | net | 166854 | 2.4/32 | 2805.31 | 2805.31 | 32.7% | 16.81 | 10.24 | 131.07 | 2709.65 |
| `rx_quic_h3` | quic | 161450 | 5.1/88 | 4872.59 | 2594.65 | 30.2% | 30.18 | 24.58 | 163.84 | 14457.54 |
| `json_parse` | cpu | 251581 | 3795.4/7369 | 1869.98 | 1869.98 | 21.8% | 7.43 | 7.17 | 40.96 | 732.54 |
| `rx_recvmmsg` | net | 161450 | 5.1/88 | 856.49 | 856.49 | 10.0% | 5.30 | 4.10 | 40.96 | 700.23 |
| `resp_format` | cpu | 243323 | 149.0/153 | 150.86 | 150.86 | 1.8% | 0.62 | 0.51 | 2.56 | 253.35 |
| `req_total` | req | 251581 | 206.7/404 | 2277.93 | 145.96 | 1.7% | 9.05 | 8.19 | 49.15 | 1012.66 |
| `store_hit` | store | 243048 | 0.0/0 | 67.50 | 67.50 | 0.8% | 0.28 | 0.22 | 1.28 | 237.14 |
| `sink_stage` | sink | 149689 | 2.5/6 | 43.38 | 43.38 | 0.5% | 0.29 | 0.26 | 0.64 | 135.93 |
| `timer_expire` | quic | 93714 | 32.5/40 | 7.35 | 7.35 | 0.1% | 0.08 | 0.06 | 0.19 | 69.88 |
| `store_precomp` | store | 275 | 0.0/0 | 0.25 | 0.25 | 0.0% | 0.89 | 0.77 | 1.54 | 27.30 |
| `sink_flush` | sink | 11355 | 13.2/30 | 45.10 | 0.00 | 0.0% | 3.97 | 0.38 | 49.15 | 204.45 |

### Startup Breakdown

| Startup Stage | Count | Total (ms) | p50 (ms) | Max (ms) |
|---|---:|---:|---:|---:|
| `startup_store` | 1 | 610.80 | 610.80 | 610.80 |
| `startup_manifest` | 1 | 4.10 | 4.10 | 4.10 |

### Per-Worker Utilization & Skew (`server-trace`)

| Worker | Requests | Active (ms) | Idle (ms) | Active % | Sink Flush (ms) | RX QUIC/H3 (ms) | TX Flush (ms) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `worker-0` | 53141 | 2086.6 | 4632.8 | 31.1% | 8.6 | 1194.0 | 675.7 |
| `worker-1` | 70496 | 2266.7 | 4458.0 | 33.7% | 13.7 | 1282.0 | 742.0 |
| `worker-2` | 49534 | 1764.4 | 4956.8 | 26.2% | 10.0 | 986.3 | 591.5 |
| `worker-3` | 78410 | 2469.1 | 4243.7 | 36.8% | 12.8 | 1410.3 | 796.1 |

### Per-Model Latency Attribution

| Model | Count | Total (ms) | Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `churn/v1` | 139861 | 1194.05 | 55.3% | 8.54 | 8.19 | 40.96 | 734.93 |
| `credit/v1` | 21333 | 313.82 | 14.5% | 14.71 | 14.34 | 65.54 | 542.47 |
| `default/v1` | 23958 | 207.02 | 9.6% | 8.64 | 8.19 | 40.96 | 327.39 |
| `spend/v5` | 20361 | 159.21 | 7.4% | 7.82 | 7.17 | 40.96 | 207.79 |
| `limit/v5` | 8486 | 106.86 | 5.0% | 12.59 | 12.29 | 57.34 | 220.56 |
| `credit/v9` | 12471 | 69.79 | 3.2% | 5.60 | 5.12 | 28.67 | 155.33 |
| `upsell/v8` | 8241 | 69.24 | 3.2% | 8.40 | 8.19 | 40.96 | 222.02 |
| `fraud/v9` | 8612 | 38.67 | 1.8% | 4.49 | 4.10 | 24.58 | 141.08 |

## Visual Profile Artifacts

- **Unified Bottleneck Dashboard (open in browser)**: `profiles/bottleneck_view.html`
- **On-CPU FlameGraph SVG**: `profiles/cpu_flamegraph.svg`
- **Differential FlameGraph SVG (vs baseline)**: `profiles/cpu_diff.svg`
- **Firefox Profiler Capture (drag to profiler.firefox.com)**: `profiles/firefox_profile.perf.gz`
- **Perfetto Timeline Trace (drag to ui.perfetto.dev)**: `profiles/trace_perfetto.json`

## Diagnostic Flags

`WORKER_CPU_SKEW`, `WIRE_QUEUE_GAP_CHECK_QLOG`, `SINK_IO_DOMINATED`

