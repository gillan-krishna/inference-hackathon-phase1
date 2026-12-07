# Hill-Climb Iteration Report (cold-io)

- **Run Dir**: `/work/results/hillclimb/runs/20261207T192459Z-1575-cold-io`
- **Timestamp**: `2026-12-07T19:42:33Z`
- **Git**: `c47611b` (dirty=True)
- **Verdict**: **KEEP (New Best)**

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
| 1 | 164.3 | 6633.6 | 40.37x | 237568 | 18944 | 12.54x | 3014656 | 34816 | 86.59x | PASS |
| 2 | 270.8 | 9631.1 | 35.57x | 251904 | 13184 | 19.11x | 2654208 | 24320 | 109.14x | PASS |
| 4 | 407.4 | 11052.3 | 27.13x | 227328 | 11264 | 20.18x | 1785856 | 17920 | 99.66x | PASS |

- **Phase 1 Composite**: `37.1302` | **Phase 2 Estimate**: `47.8205` | **Scaling 2c**: `0.7259` | **Scaling 4c**: `0.4165`

## Syscall Rates (per Request)

total=0.3696, recvmmsg=0.0357, sendmmsg=0.0369, pread64=0.0306, io_uring_enter=0.0, write=0.1216, writev=0.0, futex=0.0745, epoll_wait=0.036

## Memory, I/O & Worker Skew

rss_mib=126.46, cgroup_current_mib=2.33, cgroup_peak_mib=40.44, cgroup_anon_mib=0.97, cgroup_file_mib=0.0, pgmajfault_delta=0, phys_read_bytes_per_req=3001.82, worker_cpu_skew_ratio=1.067

## Diagnostic Flags

`LOCK_CONTENTION_FUTEX`

