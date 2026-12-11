# Hill-Climb Iteration Report (cold-io)

- **Run Dir**: `/work/results/hillclimb/runs/20261211T062907Z-791-cold-io`
- **Timestamp**: `2026-12-11T06:33:45Z`
- **Git**: `eab17e3` (dirty=True)
- **Verdict**: **KEEP (New Best)**
- **vs Best (cold-io)**: Phase 1 score `41.4723` vs `37.1302` (`+11.69%`)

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
| 1 | 164.3 | 7901.1 | 48.09x | 237568 | 14720 | 16.14x | 3014656 | 32768 | 92.00x | PASS |
| 2 | 270.8 | 13303.4 | 49.13x | 251904 | 8832 | 28.52x | 2654208 | 22528 | 117.82x | PASS |
| 4 | 407.4 | 11540.8 | 28.33x | 227328 | 10624 | 21.40x | 1785856 | 19200 | 93.01x | PASS |

- **Phase 1 Composite**: `41.4723` | **Phase 2 Estimate**: `53.6476` | **Scaling 2c**: `0.8419` | **Scaling 4c**: `0.3652`

## Syscall Rates (per Request)

total=0.3872, recvmmsg=0.0401, sendmmsg=0.041, pread64=0.0076, io_uring_enter=0.0, write=0.129, writev=0.0, futex=0.1283, epoll_wait=0.04

## Memory, I/O & Worker Skew

rss_mib=89.13, cgroup_current_mib=28.99, cgroup_peak_mib=66.36, cgroup_anon_mib=0.98, cgroup_file_mib=25.71, pgmajfault_delta=19, phys_read_bytes_per_req=23601.31, worker_cpu_skew_ratio=2.116

## Diagnostic Flags

`LOCK_CONTENTION_FUTEX`, `WORKER_CPU_SKEW`, `PAGE_CACHE_THRASHING`

