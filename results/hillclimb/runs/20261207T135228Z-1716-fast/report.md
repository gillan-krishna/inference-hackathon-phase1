# Hill-Climb Iteration Report (fast)

- **Run Dir**: `/work/results/hillclimb/runs/20261207T135228Z-1716-fast`
- **Timestamp**: `2026-12-07T13:57:07Z`
- **Git**: `b7b3b74` (dirty=True)
- **Verdict**: **REVERT (Regression)**
- **vs Best (fast)**: Phase 1 score `21.7137` vs `24.6837` (`-12.03%`)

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
| 1 | 195.9 | 4144.0 | 21.15x | 311296 | 29696 | 10.48x | 3637248 | 67584 | 53.82x | PASS |
| 2 | 327.8 | 6777.1 | 20.67x | 208896 | 18176 | 11.49x | 2719744 | 41472 | 65.58x | PASS |
| 4 | 516.4 | 11213.5 | 21.71x | 147456 | 8576 | 17.19x | 1556480 | 38912 | 40.00x | PASS |

- **Phase 1 Composite**: `21.7137` | **Phase 2 Estimate**: `27.9503` | **Scaling 2c**: `0.8177` | **Scaling 4c**: `0.6765`

## Syscall Rates (per Request)

total=0.4007, recvmmsg=0.0567, sendmmsg=0.0677, pread64=0.0521, io_uring_enter=0.0, write=0.182, writev=0.0, futex=0.0001, epoll_wait=0.0229

## Memory, I/O & Worker Skew

rss_mib=68.89, cgroup_current_mib=2.68, cgroup_peak_mib=22.86, cgroup_anon_mib=0.98, cgroup_file_mib=0.0, pgmajfault_delta=0, phys_read_bytes_per_req=2415.5, worker_cpu_skew_ratio=162.0

## Diagnostic Flags

`WORKER_CPU_SKEW`

