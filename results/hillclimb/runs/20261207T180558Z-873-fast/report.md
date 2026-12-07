# Hill-Climb Iteration Report (fast)

- **Run Dir**: `/work/results/hillclimb/runs/20261207T180558Z-873-fast`
- **Timestamp**: `2026-12-07T18:10:35Z`
- **Git**: `a348377` (dirty=True)
- **Verdict**: **KEEP (New Best)**
- **vs Best (fast)**: Phase 1 score `76.4670` vs `41.5888` (`+83.86%`)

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
| 1 | 195.9 | 14408.8 | 73.55x | 311296 | 9088 | 34.25x | 3637248 | 13056 | 278.59x | PASS |
| 2 | 327.8 | 19015.7 | 58.01x | 208896 | 6848 | 30.50x | 2719744 | 10240 | 265.60x | PASS |
| 4 | 516.4 | 20116.9 | 38.96x | 147456 | 6272 | 23.51x | 1556480 | 9088 | 171.27x | PASS |

- **Phase 1 Composite**: `76.4670` | **Phase 2 Estimate**: `98.1383` | **Scaling 2c**: `0.6599` | **Scaling 4c**: `0.349`

## Syscall Rates (per Request)

total=0.281, recvmmsg=0.0386, sendmmsg=0.0397, pread64=0.0, io_uring_enter=0.0, write=0.1271, writev=0.0, futex=0.0002, epoll_wait=0.0388

## Memory, I/O & Worker Skew

rss_mib=102.47, cgroup_current_mib=2.44, cgroup_peak_mib=22.89, cgroup_anon_mib=0.98, cgroup_file_mib=0.0, pgmajfault_delta=0, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.03

## Diagnostic Flags

`NONE`

