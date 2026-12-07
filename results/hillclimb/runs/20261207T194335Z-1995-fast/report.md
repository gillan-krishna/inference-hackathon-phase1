# Hill-Climb Iteration Report (fast)

- **Run Dir**: `/work/results/hillclimb/runs/20261207T194335Z-1995-fast`
- **Timestamp**: `2026-12-07T19:48:13Z`
- **Git**: `c47611b` (dirty=True)
- **Verdict**: **REVERT (Regression)**
- **vs Best (fast)**: Phase 1 score `86.7281` vs `89.7720` (`-3.39%`)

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
| 1 | 195.9 | 18455.3 | 94.21x | 311296 | 7104 | 43.82x | 3637248 | 10880 | 334.31x | PASS |
| 2 | 327.8 | 22153.2 | 67.58x | 208896 | 5888 | 35.48x | 2719744 | 8832 | 307.94x | PASS |
| 4 | 516.4 | 18877.2 | 36.56x | 147456 | 6656 | 22.15x | 1556480 | 9856 | 157.92x | PASS |

- **Phase 1 Composite**: `86.7281` | **Phase 2 Estimate**: `111.4224` | **Scaling 2c**: `0.6002` | **Scaling 4c**: `0.2557`

## Syscall Rates (per Request)

total=0.353, recvmmsg=0.0372, sendmmsg=0.0385, pread64=0.0, io_uring_enter=0.0, write=0.1232, writev=0.0, futex=0.0818, epoll_wait=0.0367

## Memory, I/O & Worker Skew

rss_mib=102.45, cgroup_current_mib=2.16, cgroup_peak_mib=23.21, cgroup_anon_mib=0.97, cgroup_file_mib=0.0, pgmajfault_delta=0, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.389

## Diagnostic Flags

`LOCK_CONTENTION_FUTEX`, `WORKER_CPU_SKEW`

