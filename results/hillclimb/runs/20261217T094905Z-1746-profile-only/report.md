# Hill-Climb Iteration Report (profile-only)

- **Run Dir**: `/work/results/hillclimb/runs/20261217T094905Z-1746-profile-only`
- **Timestamp**: `2026-12-17T09:50:21Z`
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

- **`server-prof` loadgen** (128 conns): **45503.6 RPS**, p50=2592 us, p99=11136 us, max=58523 us, err=0.0000%
- **CPU Efficiency (`perf stat`)**: **2.16 / 4 CPUs (54.1%)**, ctx_switches=24202/s

## Syscall Rates & Latency (from `strace`)

total=0.5227/req, recvmmsg=0.1621, sendmmsg=0.1726, pread64=0.0, io_uring_enter=0.0, write=0.1092, writev=0.0, futex=0.016, epoll_wait=0.0441

| Syscall | % Time | Total (s) | Avg (us/call) | Calls | Calls/Req | Errors |
|---|---:|---:|---:|---:|---:|---:|
| `write` | 60.8% | 11.161 | 1071 | 10421 | 0.1092 | 0 |
| `sendmmsg` | 16.3% | 2.996 | 181 | 16475 | 0.1726 | 0 |
| `recvmmsg` | 11.9% | 2.190 | 141 | 15472 | 0.1621 | 610 |
| `futex` | 7.1% | 1.297 | 847 | 1530 | 0.0160 | 91 |
| `epoll_pwait2` | 2.9% | 0.524 | 124 | 4214 | 0.0441 | 0 |
| `read` | 1.0% | 0.187 | 105 | 1772 | 0.0186 | 870 |
| `poll` | 0.1% | 0.016 | 1202 | 13 | 0.0001 | 0 |

## Memory, I/O & Worker Skew

rss_mib=79.16, cgroup_current_mib=47.24, cgroup_peak_mib=49.57, cgroup_anon_mib=0.98, cgroup_file_mib=43.61, pgmajfault_delta=12, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=9.139

## Top CPU Hotspots

| CPU % | Symbol |
|---:|---|
| 14.72% | `parse_infer_features_avx2` |
| 3.00% | `0xffffffffb02e6c0d` |
| 2.56% | `0xffffffffb1250733` |
| 2.26% | `0xffffffffb1250f2b` |
| 1.90% | `0xffffffffb0309303` |
| 1.58% | `0xffffffffb02c5d09` |
| 1.21% | `conn_write_pkt` |
| 1.04% | `conn_recv_pkt` |
| 0.99% | `0xffffffffb0ab446b` |
| 0.87% | `worker_thread_main` |
| 0.85% | `L_AES_GCM_decrypt_vaes_loop_256` |
| 0.85% | `nghttp3_map_find` |
| 0.85% | `ngtcp2_map_find` |
| 0.81% | `format_double_fast.part.0` |
| 0.81% | `ngtcp2_rtb_recv_ack` |

## Visual Profile Artifacts

- **Unified Bottleneck Dashboard (open in browser)**: `profiles/bottleneck_view.html`
- **On-CPU FlameGraph SVG**: `profiles/cpu_flamegraph.svg`
- **Differential FlameGraph SVG (vs baseline)**: `profiles/cpu_diff.svg`
- **Firefox Profiler Capture (drag to profiler.firefox.com)**: `profiles/firefox_profile.perf.gz`

## Diagnostic Flags

`WORKER_CPU_SKEW`

