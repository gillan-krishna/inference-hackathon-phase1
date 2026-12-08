# Hill-Climb Iteration Report (cold-io)

- **Run Dir**: `/work/results/hillclimb/runs/20261208T043755Z-45-cold-io`
- **Timestamp**: `2026-12-08T04:43:23Z`
- **Git**: `93fa89d` (dirty=True)
- **Verdict**: **REVERT (Regression)**
- **vs Best (cold-io)**: Phase 1 score `31.4833` vs `37.1302` (`-15.21%`)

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
| 1 | 164.3 | 5544.0 | 33.74x | 237568 | 19968 | 11.90x | 3014656 | 53760 | 56.08x | PASS |
| 2 | 270.8 | 9938.5 | 36.70x | 251904 | 11904 | 21.16x | 2654208 | 27648 | 96.00x | PASS |
| 4 | 407.4 | 10011.0 | 24.57x | 227328 | 12032 | 18.89x | 1785856 | 23296 | 76.66x | PASS |

- **Phase 1 Composite**: `31.4833` | **Phase 2 Estimate**: `40.6622` | **Scaling 2c**: `0.8963` | **Scaling 4c**: `0.4514`

## Syscall Rates (per Request)

total=0.3907, recvmmsg=0.0364, sendmmsg=0.0365, pread64=0.0466, io_uring_enter=0.0, write=0.118, writev=0.0, futex=0.0797, epoll_wait=0.0353

## Memory, I/O & Worker Skew

rss_mib=127.93, cgroup_current_mib=2.17, cgroup_peak_mib=40.55, cgroup_anon_mib=0.98, cgroup_file_mib=0.0, pgmajfault_delta=0, phys_read_bytes_per_req=18245.96, worker_cpu_skew_ratio=1.441

## Diagnostic Flags

`LOCK_CONTENTION_FUTEX`, `WORKER_CPU_SKEW`, `PAGE_CACHE_THRASHING`

