# Hill-Climb Iteration Report (cold-io)

- **Run Dir**: `/work/results/hillclimb/runs/20261208T032338Z-927-cold-io`
- **Timestamp**: `2026-12-08T03:28:56Z`
- **Git**: `77ad943` (dirty=True)
- **Verdict**: **KEEP (Gate Progress)**
- **vs Best (cold-io)**: Phase 1 score `37.0928` vs `37.1302` (`-0.10%`)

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
| 1 | 164.3 | 8452.5 | 51.45x | 237568 | 13440 | 17.68x | 3014656 | 41984 | 71.80x | PASS |
| 2 | 270.8 | 10876.0 | 40.16x | 251904 | 10880 | 23.15x | 2654208 | 25856 | 102.65x | PASS |
| 4 | 407.4 | 10615.1 | 26.06x | 227328 | 11392 | 19.96x | 1785856 | 21504 | 83.05x | PASS |

- **Phase 1 Composite**: `37.0928` | **Phase 2 Estimate**: `48.0308` | **Scaling 2c**: `0.6434` | **Scaling 4c**: `0.314`

## Syscall Rates (per Request)

total=0.4167, recvmmsg=0.0384, sendmmsg=0.0378, pread64=0.0596, io_uring_enter=0.0, write=0.1229, writev=0.0, futex=0.0831, epoll_wait=0.0367

## Memory, I/O & Worker Skew

rss_mib=125.88, cgroup_current_mib=2.24, cgroup_peak_mib=40.25, cgroup_anon_mib=0.98, cgroup_file_mib=0.0, pgmajfault_delta=0, phys_read_bytes_per_req=18780.13, worker_cpu_skew_ratio=1.453

## Diagnostic Flags

`LOCK_CONTENTION_FUTEX`, `WORKER_CPU_SKEW`, `PAGE_CACHE_THRASHING`

