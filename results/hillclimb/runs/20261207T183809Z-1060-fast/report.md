# Hill-Climb Iteration Report (fast)

- **Run Dir**: `/work/results/hillclimb/runs/20261207T183809Z-1060-fast`
- **Timestamp**: `2026-12-07T18:42:56Z`
- **Git**: `c47611b` (dirty=True)
- **Verdict**: **KEEP (New Best)**
- **vs Best (fast)**: Phase 1 score `89.7720` vs `89.2650` (`+0.57%`)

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
| 1 | 195.9 | 18067.1 | 92.23x | 311296 | 7168 | 43.43x | 3637248 | 10624 | 342.36x | PASS |
| 2 | 327.8 | 22343.1 | 68.16x | 208896 | 5824 | 35.87x | 2719744 | 8704 | 312.47x | PASS |
| 4 | 516.4 | 21451.1 | 41.54x | 147456 | 5888 | 25.04x | 1556480 | 8576 | 181.49x | PASS |

- **Phase 1 Composite**: `89.7720` | **Phase 2 Estimate**: `115.2960` | **Scaling 2c**: `0.6183` | **Scaling 4c**: `0.2968`

## Syscall Rates (per Request)

total=0.2779, recvmmsg=0.038, sendmmsg=0.0396, pread64=0.0, io_uring_enter=0.0, write=0.1263, writev=0.0, futex=0.0002, epoll_wait=0.0381

## Memory, I/O & Worker Skew

rss_mib=102.42, cgroup_current_mib=2.27, cgroup_peak_mib=23.32, cgroup_anon_mib=0.98, cgroup_file_mib=0.0, pgmajfault_delta=0, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.123

## Diagnostic Flags

`NONE`

