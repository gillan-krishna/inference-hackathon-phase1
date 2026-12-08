# Hill-Climb Iteration Report (fast)

- **Run Dir**: `/work/results/hillclimb/runs/20261208T041838Z-1001-fast`
- **Timestamp**: `2026-12-08T04:23:33Z`
- **Git**: `93fa89d` (dirty=True)
- **Verdict**: **KEEP (New Best)**
- **vs Best (fast)**: Phase 1 score `92.2262` vs `89.7720` (`+2.73%`)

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
| 1 | 195.9 | 19834.2 | 101.25x | 311296 | 6592 | 47.22x | 3637248 | 9856 | 369.04x | PASS |
| 2 | 327.8 | 23290.3 | 71.05x | 208896 | 5568 | 37.52x | 2719744 | 8320 | 326.89x | PASS |
| 4 | 516.4 | 18957.0 | 36.71x | 147456 | 6656 | 22.15x | 1556480 | 9728 | 160.00x | PASS |

- **Phase 1 Composite**: `92.2262` | **Phase 2 Estimate**: `118.4737` | **Scaling 2c**: `0.5871` | **Scaling 4c**: `0.2389`

## Syscall Rates (per Request)

total=0.347, recvmmsg=0.0392, sendmmsg=0.0372, pread64=0.0, io_uring_enter=0.0, write=0.1217, writev=0.0, futex=0.0781, epoll_wait=0.0357

## Memory, I/O & Worker Skew

rss_mib=100.78, cgroup_current_mib=2.17, cgroup_peak_mib=23.24, cgroup_anon_mib=0.98, cgroup_file_mib=0.0, pgmajfault_delta=0, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.026

## Diagnostic Flags

`LOCK_CONTENTION_FUTEX`

