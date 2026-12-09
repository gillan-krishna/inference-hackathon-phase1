# Hill-Climb Iteration Report (fast)

- **Run Dir**: `/work/results/hillclimb/runs/20261209T082502Z-18914-fast`
- **Timestamp**: `2026-12-09T08:30:10Z`
- **Git**: `f32beb1` (dirty=True)
- **Verdict**: **KEEP (Gate Progress)**
- **vs Best (fast)**: Phase 1 score `92.1543` vs `92.2262` (`-0.08%`)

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
| 1 | 195.9 | 19913.1 | 101.65x | 311296 | 6528 | 47.69x | 3637248 | 10112 | 359.70x | PASS |
| 2 | 327.8 | 23176.1 | 70.70x | 208896 | 5632 | 37.09x | 2719744 | 8320 | 326.89x | PASS |
| 4 | 516.4 | 19727.2 | 38.20x | 147456 | 6400 | 23.04x | 1556480 | 9472 | 164.32x | PASS |

- **Phase 1 Composite**: `92.1543` | **Phase 2 Estimate**: `118.4108` | **Scaling 2c**: `0.5819` | **Scaling 4c**: `0.2477`

## Syscall Rates (per Request)

total=0.3403, recvmmsg=0.0414, sendmmsg=0.0375, pread64=0.0, io_uring_enter=0.0, write=0.1182, writev=0.0, futex=0.0721, epoll_wait=0.0361

## Memory, I/O & Worker Skew

rss_mib=100.64, cgroup_current_mib=28.37, cgroup_peak_mib=48.89, cgroup_anon_mib=0.98, cgroup_file_mib=25.71, pgmajfault_delta=19, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.275

## Diagnostic Flags

`LOCK_CONTENTION_FUTEX`

