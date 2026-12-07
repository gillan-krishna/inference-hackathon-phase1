# Hill-Climb Iteration Report (full-gate)

- **Run Dir**: `/work/results/hillclimb/runs/20261207T191422Z-1179-full-gate`
- **Timestamp**: `2026-12-07T19:22:56Z`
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
| slow_pass | PASS |
| sigkill_pass | PASS |
| nginx_20pct_gate | PASS |

## A/B Performance vs Stock Nginx

| Cores | Base RPS | Cand RPS | Thr Ratio | Base p50 (us) | Cand p50 (us) | p50 Ratio | Base p99 (us) | Cand p99 (us) | p99 Ratio | >=1.20x |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| 1 | 164.9 | 10399.4 | 63.06x | 294912 | 23040 | 12.80x | 3407872 | 40960 | 83.20x | PASS |
| 2 | 288.0 | 14471.5 | 50.25x | 421888 | 18176 | 23.21x | 3801088 | 34304 | 110.81x | PASS |
| 4 | 435.6 | 19891.4 | 45.66x | 290816 | 12800 | 22.72x | 3276800 | 22272 | 147.13x | PASS |

- **Phase 1 Composite**: `48.7965` | **Phase 2 Estimate**: `63.1598` | **Scaling 2c**: `0.6958` | **Scaling 4c**: `0.4782`

## Syscall Rates (per Request)

total=0.2162, recvmmsg=0.0344, sendmmsg=0.0209, pread64=0.014, io_uring_enter=0.0, write=0.0685, writev=0.0, futex=0.0398, epoll_wait=0.0195

## Memory, I/O & Worker Skew

rss_mib=132.48, cgroup_current_mib=2.48, cgroup_peak_mib=40.07, cgroup_anon_mib=0.98, cgroup_file_mib=0.0, pgmajfault_delta=0, phys_read_bytes_per_req=2337.7, worker_cpu_skew_ratio=1.063

## Diagnostic Flags

`NONE`

