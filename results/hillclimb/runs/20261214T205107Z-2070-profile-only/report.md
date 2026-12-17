# Hill-Climb Iteration Report (profile-only)

- **Run Dir**: `/work/results/hillclimb/runs/20261214T205107Z-2070-profile-only`
- **Timestamp**: `2026-12-14T20:52:40Z`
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

- **`server-prof` loadgen** (128 conns): **18063.2 RPS**, p50=6976 us, p99=10624 us, max=15671 us, err=0.0000%
- **`server-trace` loadgen** (128 conns): **18636.2 RPS**, p50=6784 us, p99=9728 us, max=13584 us, err=0.0000%
- **CPU Efficiency (`perf stat`)**: **0.76 / 4 CPUs (19.0%)**, ctx_switches=9488/s
- **Client-vs-Server Latency Gap**: client p50=6784 us vs server pipeline p50=3546 us (req=7.2 us, sink_flush=3146 us) -> **gap=3238 us (47.7%)**

## Syscall Rates & Latency (from `strace`)

total=0.3466/req, recvmmsg=0.0462, sendmmsg=0.0453, pread64=0.0, io_uring_enter=0.0, write=0.1188, writev=0.0102, futex=0.113, epoll_wait=0.0131

| Syscall | % Time | Total (s) | Avg (us/call) | Calls | Calls/Req | Errors |
|---|---:|---:|---:|---:|---:|---:|
| `write` | 56.7% | 2.091 | 335 | 6241 | 0.1188 | 0 |
| `futex` | 22.3% | 0.821 | 138 | 5934 | 0.1130 | 442 |
| `sendmmsg` | 10.1% | 0.373 | 156 | 2382 | 0.0453 | 0 |
| `recvmmsg` | 6.9% | 0.255 | 105 | 2427 | 0.0462 | 91 |
| `writev` | 3.0% | 0.111 | 206 | 535 | 0.0102 | 0 |
| `epoll_pwait2` | 1.0% | 0.038 | 54 | 688 | 0.0131 | 0 |

## Memory, I/O & Worker Skew

rss_mib=63.81, cgroup_current_mib=74.01, cgroup_peak_mib=76.48, cgroup_anon_mib=0.98, cgroup_file_mib=70.61, pgmajfault_delta=34, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.127

## Top CPU Hotspots

| CPU % | Symbol |
|---:|---|
| 15.46% | `parse_infer_features_avx2` |
| 10.25% | `0xffffffff822e6c0d` |
| 6.93% | `0xffffffff83250733` |
| 2.56% | `sink_submit_and_flush` |
| 2.13% | `0xffffffff82309303` |
| 1.11% | `nghttp3_map_find` |
| 1.05% | `ngtcp2_map_find` |
| 0.99% | `0xffffffff822c5d09` |
| 0.96% | `0xffffffff82ab446b` |
| 0.82% | `L_AES_GCM_decrypt_vaes_loop_256` |
| 0.73% | `ngtcp2_ksl_range_exclusive_search` |
| 0.73% | `ngtcp2_rtb_recv_ack` |
| 0.67% | `conn_recv_pkt` |
| 0.67% | `0xffffffff83250f2b` |
| 0.64% | `ngtcp2_opl_pop` |

## Wall-Clock Stage Latency & Off-CPU Breakdown (`server-trace`, Exclusive vs Inclusive)

- Disjoint Worker Wall Time: active=**19985.1 ms (83.2%)**, idle (`epoll_wait`)=**4047.2 ms**, startup=**554.5 ms**

| Stage | Cat | Count | Avg/Max Arg | Incl (ms) | Excl (ms) | Active Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `sink_write_io` | offcpu | 15909 | 283.6/1742 | 12117.11 | 12117.11 | 60.6% | 761.65 | 786.43 | 1310.72 | 9773.25 |
| `sink_futex_wait` | offcpu | 8729 | 1.9/3 | 4259.03 | 4259.03 | 21.3% | 487.92 | 458.75 | 1835.01 | 9924.88 |
| `sink_writev_io` | offcpu | 1245 | 649.7/2755 | 943.35 | 943.35 | 4.7% | 757.71 | 786.43 | 1310.72 | 2812.44 |
| `rx_quic_h3` | quic | 5850 | 51.5/119 | 1519.80 | 783.42 | 3.9% | 259.80 | 262.14 | 655.36 | 18728.12 |
| `tx_flush_dirty` | net | 5954 | 15.6/38 | 713.61 | 713.61 | 3.6% | 119.85 | 131.07 | 327.68 | 1621.43 |
| `json_parse` | cpu | 91994 | 3796.5/7369 | 618.44 | 618.44 | 3.1% | 6.72 | 6.14 | 24.58 | 373.27 |
| `sink_flush` | sink | 5761 | 9.5/26 | 17546.03 | 226.54 | 1.1% | 3045.66 | 3145.73 | 5242.88 | 12588.27 |
| `rx_recvmmsg` | net | 5850 | 51.5/119 | 205.25 | 205.25 | 1.0% | 35.09 | 40.96 | 98.30 | 203.75 |
| `req_total` | req | 91994 | 206.6/404 | 736.38 | 43.06 | 0.2% | 8.01 | 7.17 | 32.77 | 376.07 |
| `resp_format` | cpu | 89000 | 149.0/153 | 41.12 | 41.12 | 0.2% | 0.46 | 0.38 | 1.54 | 177.80 |
| `store_hit` | store | 88886 | 0.0/0 | 23.71 | 23.71 | 0.1% | 0.27 | 0.26 | 1.02 | 107.97 |
| `sink_stage` | sink | 54651 | 2.5/6 | 9.94 | 9.94 | 0.1% | 0.18 | 0.16 | 0.51 | 109.50 |
| `timer_expire` | quic | 1657 | 29.1/38 | 0.39 | 0.39 | 0.0% | 0.23 | 0.08 | 2.05 | 34.15 |
| `store_precomp` | store | 114 | 0.0/0 | 0.12 | 0.12 | 0.0% | 1.05 | 0.90 | 3.07 | 14.31 |

### Startup Breakdown

| Startup Stage | Count | Total (ms) | p50 (ms) | Max (ms) |
|---|---:|---:|---:|---:|
| `startup_store` | 1 | 549.96 | 549.96 | 549.96 |
| `startup_manifest` | 1 | 4.57 | 4.57 | 4.57 |

### Per-Worker Utilization & Skew (`server-trace`)

| Worker | Requests | Active (ms) | Idle (ms) | Active % | Sink Flush (ms) | RX QUIC/H3 (ms) | TX Flush (ms) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `worker-0` | 23415 | 4989.8 | 1001.1 | 83.3% | 4328.5 | 420.6 | 186.8 |
| `worker-1` | 25710 | 4991.8 | 1021.1 | 83.0% | 4344.7 | 402.3 | 188.4 |
| `worker-2` | 20239 | 5012.6 | 1002.5 | 83.3% | 4461.5 | 340.6 | 165.8 |
| `worker-3` | 22630 | 4990.9 | 1022.5 | 83.0% | 4411.3 | 356.3 | 172.7 |

### Per-Model Latency Attribution

| Model | Count | Total (ms) | Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `churn/v1` | 51086 | 382.74 | 54.7% | 7.49 | 7.17 | 28.67 | 375.62 |
| `credit/v1` | 7841 | 104.95 | 15.0% | 13.38 | 12.29 | 49.15 | 131.07 |
| `default/v1` | 8783 | 66.98 | 9.6% | 7.63 | 7.17 | 24.58 | 146.76 |
| `spend/v5` | 7441 | 50.91 | 7.3% | 6.84 | 7.17 | 20.48 | 115.30 |
| `limit/v5` | 3114 | 35.69 | 5.1% | 11.46 | 12.29 | 49.15 | 92.99 |
| `credit/v9` | 4582 | 23.00 | 3.3% | 5.02 | 5.12 | 14.34 | 76.78 |
| `upsell/v8` | 3001 | 22.97 | 3.3% | 7.66 | 7.17 | 24.58 | 121.15 |
| `fraud/v9` | 3152 | 12.04 | 1.7% | 3.82 | 3.58 | 12.29 | 125.88 |

## Visual Profile Artifacts

- **Unified Bottleneck Dashboard (open in browser)**: `profiles/bottleneck_view.html`
- **On-CPU FlameGraph SVG**: `profiles/cpu_flamegraph.svg`
- **Differential FlameGraph SVG (vs baseline)**: `profiles/cpu_diff.svg`
- **Firefox Profiler Capture (drag to profiler.firefox.com)**: `profiles/firefox_profile.perf.gz`
- **Perfetto Timeline Trace (drag to ui.perfetto.dev)**: `profiles/trace_perfetto.json`

## Diagnostic Flags

`LOCK_CONTENTION_FUTEX`, `LOW_CPU_UTIL_OFFCPU_STALL`, `WIRE_QUEUE_GAP_CHECK_QLOG`, `SINK_IO_DOMINATED`

