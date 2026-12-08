# Hill-Climb Iteration Report (fast)

- **Run Dir**: `/work/results/hillclimb/runs/20261208T030506Z-1848-fast`
- **Timestamp**: `2026-12-08T03:10:03Z`
- **Git**: `77ad943` (dirty=True)
- **Verdict**: **REVERT (Regression)**
- **vs Best (fast)**: Phase 1 score `89.5464` vs `89.7720` (`-0.25%`)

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
| 1 | 195.9 | 18817.4 | 96.06x | 311296 | 6912 | 45.04x | 3637248 | 9984 | 364.31x | PASS |
| 2 | 327.8 | 22976.2 | 70.09x | 208896 | 5632 | 37.09x | 2719744 | 8576 | 317.13x | PASS |
| 4 | 516.4 | 18798.4 | 36.40x | 147456 | 6656 | 22.15x | 1556480 | 10368 | 150.12x | PASS |

- **Phase 1 Composite**: `89.5464` | **Phase 2 Estimate**: `115.0214` | **Scaling 2c**: `0.6105` | **Scaling 4c**: `0.2497`

## Syscall Rates (per Request)

total=0.3482, recvmmsg=0.0361, sendmmsg=0.0379, pread64=0.0, io_uring_enter=0.0, write=0.1219, writev=0.0, futex=0.0808, epoll_wait=0.0363

## Memory, I/O & Worker Skew

rss_mib=102.73, cgroup_current_mib=26.93, cgroup_peak_mib=47.51, cgroup_anon_mib=0.98, cgroup_file_mib=24.31, pgmajfault_delta=19, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.122

## Diagnostic Flags

`LOCK_CONTENTION_FUTEX`

