# Hill-Climb Iteration Report (fast)

- **Run Dir**: `/work/results/hillclimb/runs/20261207T173751Z-273-fast`
- **Timestamp**: `2026-12-07T17:42:17Z`
- **Git**: `8a2f9b2` (dirty=True)
- **Verdict**: **KEEP (New Best)**
- **vs Best (fast)**: Phase 1 score `41.5888` vs `24.6837` (`+68.49%`)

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
| 1 | 195.9 | 7593.2 | 38.76x | 311296 | 16640 | 18.71x | 3637248 | 29440 | 123.55x | PASS |
| 2 | 327.8 | 12024.2 | 36.68x | 208896 | 10496 | 19.90x | 2719744 | 19712 | 137.97x | PASS |
| 4 | 516.4 | 13759.0 | 26.64x | 147456 | 8960 | 16.46x | 1556480 | 15360 | 101.33x | PASS |

- **Phase 1 Composite**: `41.5888` | **Phase 2 Estimate**: `53.4085` | **Scaling 2c**: `0.7918` | **Scaling 4c**: `0.453`

## Syscall Rates (per Request)

total=0.3273, recvmmsg=0.0389, sendmmsg=0.0383, pread64=0.0542, io_uring_enter=0.0, write=0.1235, writev=0.0, futex=0.0003, epoll_wait=0.0369

## Memory, I/O & Worker Skew

rss_mib=84.66, cgroup_current_mib=28.55, cgroup_peak_mib=49.01, cgroup_anon_mib=0.98, cgroup_file_mib=25.75, pgmajfault_delta=20, phys_read_bytes_per_req=2075.53, worker_cpu_skew_ratio=1.115

## Diagnostic Flags

`NONE`

