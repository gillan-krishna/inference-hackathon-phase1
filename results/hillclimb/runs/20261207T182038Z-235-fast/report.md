# Hill-Climb Iteration Report (fast)

- **Run Dir**: `/work/results/hillclimb/runs/20261207T182038Z-235-fast`
- **Timestamp**: `2026-12-07T18:25:20Z`
- **Git**: `f607078` (dirty=True)
- **Verdict**: **KEEP (New Best)**
- **vs Best (fast)**: Phase 1 score `89.2650` vs `76.4670` (`+16.74%`)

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
| 1 | 195.9 | 17871.9 | 91.23x | 311296 | 7360 | 42.30x | 3637248 | 10496 | 346.54x | PASS |
| 2 | 327.8 | 22467.3 | 68.54x | 208896 | 5760 | 36.27x | 2719744 | 8832 | 307.94x | PASS |
| 4 | 516.4 | 21397.3 | 41.44x | 147456 | 5888 | 25.04x | 1556480 | 8832 | 176.23x | PASS |

- **Phase 1 Composite**: `89.2650` | **Phase 2 Estimate**: `114.6471` | **Scaling 2c**: `0.6286` | **Scaling 4c**: `0.2993`

## Syscall Rates (per Request)

total=0.2801, recvmmsg=0.0381, sendmmsg=0.0402, pread64=0.0, io_uring_enter=0.0, write=0.1273, writev=0.0, futex=0.0002, epoll_wait=0.0386

## Memory, I/O & Worker Skew

rss_mib=102.47, cgroup_current_mib=2.21, cgroup_peak_mib=23.41, cgroup_anon_mib=0.98, cgroup_file_mib=0.0, pgmajfault_delta=0, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.134

## Diagnostic Flags

`NONE`

