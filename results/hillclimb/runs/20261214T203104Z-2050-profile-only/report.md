# Hill-Climb Iteration Report (profile-only)

- **Run Dir**: `/work/results/hillclimb/runs/20261214T203104Z-2050-profile-only`
- **Timestamp**: `2026-12-14T20:34:54Z`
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

## Syscall Rates (per Request)

total=0.3416, recvmmsg=0.0455, sendmmsg=0.0443, pread64=0.0, io_uring_enter=0.0, write=0.1155, writev=0.0101, futex=0.113, epoll_wait=0.0

## Memory, I/O & Worker Skew

rss_mib=63.86, cgroup_current_mib=71.54, cgroup_peak_mib=73.18, cgroup_anon_mib=0.98, cgroup_file_mib=67.57, pgmajfault_delta=30, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.162

## Top CPU Hotspots

| CPU % | Symbol |
|---:|---|
| 15.33% | `parse_infer_features_avx2` |
| 10.00% | `0xffffffffa42e6c0d` |
| 7.17% | `0xffffffffa5250733` |
| 2.98% | `sink_submit_and_flush` |
| 2.49% | `0xffffffffa4309303` |
| 1.09% | `0xffffffffa42c5d09` |
| 0.95% | `nghttp3_map_find` |
| 0.92% | `conn_recv_pkt` |
| 0.89% | `ngtcp2_map_find` |
| 0.86% | `0xffffffffa4ab446b` |
| 0.83% | `ngtcp2_ksl_range_exclusive_search` |
| 0.75% | `L_AES_GCM_decrypt_vaes_loop_256` |
| 0.75% | `0xffffffffa5250f2b` |
| 0.72% | `conn_prepare_key_update` |
| 0.69% | `nghttp3_opl_pop` |

## Wall-Clock Stage Latency & Off-CPU Breakdown (`server-trace`)

| Stage | Cat | Count | Total (ms) | Share | Avg (us) | p50 (us) | p99 (us) | Max (us) |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| `sink_flush` | sink | 5760 | 17545.54 | 40.3% | 3046.10 | 3145.73 | 5242.88 | 11029.92 |
| `sink_write_io` | offcpu | 17002 | 13027.70 | 29.9% | 766.25 | 786.43 | 1310.72 | 6325.14 |
| `epoll_wait` | offcpu | 1645 | 4308.75 | 9.9% | 2619.30 | 2.56 | 16777.22 | 26457.22 |
| `sink_futex_wait` | offcpu | 8714 | 4288.69 | 9.8% | 492.16 | 458.75 | 1835.01 | 7016.39 |
| `rx_quic_h3` | quic | 5821 | 1542.66 | 3.5% | 265.02 | 262.14 | 655.36 | 18928.95 |
| `req_total` | req | 92385 | 760.79 | 1.7% | 8.23 | 7.17 | 32.77 | 989.92 |
| `tx_flush_dirty` | net | 5941 | 705.36 | 1.6% | 118.73 | 114.69 | 262.14 | 1462.71 |
| `json_parse` | cpu | 92385 | 617.85 | 1.4% | 6.69 | 6.14 | 20.48 | 985.74 |
| `startup_store` | startup | 1 | 478.01 | 1.1% | 478008.07 | 16777.22 | 16777.22 | 478008.07 |
| `rx_recvmmsg` | net | 5821 | 203.06 | 0.5% | 34.88 | 32.77 | 98.30 | 254.24 |
| `resp_format` | cpu | 89355 | 40.78 | 0.1% | 0.46 | 0.38 | 1.79 | 434.85 |
| `store_hit` | store | 89236 | 24.58 | 0.1% | 0.28 | 0.26 | 0.90 | 114.17 |
| `sink_stage` | sink | 54873 | 9.80 | 0.0% | 0.18 | 0.16 | 0.45 | 84.33 |
| `startup_manifest` | startup | 1 | 4.33 | 0.0% | 4329.96 | 4329.96 | 4329.96 | 4329.96 |
| `timer_expire` | quic | 1645 | 0.35 | 0.0% | 0.21 | 0.10 | 2.05 | 14.72 |
| `store_precomp` | store | 119 | 0.12 | 0.0% | 0.99 | 1.02 | 1.79 | 4.08 |

## Visual Profile Artifacts

- **Unified Bottleneck Dashboard (open in browser)**: `profiles/bottleneck_view.html`
- **On-CPU FlameGraph SVG**: `profiles/cpu_flamegraph.svg`
- **Firefox Profiler Capture (drag to profiler.firefox.com)**: `profiles/firefox_profile.perf.gz`
- **Perfetto Timeline Trace (drag to ui.perfetto.dev)**: `profiles/trace_perfetto.json`

## Diagnostic Flags

`LOCK_CONTENTION_FUTEX`

