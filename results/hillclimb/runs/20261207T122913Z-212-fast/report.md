# Hill-Climb Iteration Report (fast)

- **Run Dir**: `/work/results/hillclimb/runs/20261207T122913Z-212-fast`
- **Timestamp**: `2026-12-07T12:33:46Z`
- **Git**: `3ace454` (dirty=True)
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
| 1 | 195.9 | 4507.1 | 23.01x | 311296 | 27392 | 11.36x | 3637248 | 64512 | 56.38x | PASS |
| 2 | 327.8 | 7874.5 | 24.02x | 208896 | 14592 | 14.32x | 2719744 | 41472 | 65.58x | PASS |
| 4 | 516.4 | 12765.0 | 24.72x | 147456 | 8960 | 16.46x | 1556480 | 25088 | 62.04x | PASS |

- **Phase 1 Composite**: `24.6837` | **Phase 2 Estimate**: `31.7901` | **Scaling 2c**: `0.8736` | **Scaling 4c**: `0.708`

## Syscall Rates (per Request)

total=0.9847, recvmmsg=0.0654, sendmmsg=0.0926, pread64=0.0537, io_uring_enter=0.0, write=0.2034, writev=0.0, futex=0.0071, epoll_wait=0.0358

## Memory, I/O & Worker Skew

rss_mib=59.43, cgroup_current_mib=2.14, cgroup_peak_mib=22.98, cgroup_anon_mib=0.98, cgroup_file_mib=0.0, pgmajfault_delta=0, phys_read_bytes_per_req=2297.26, worker_cpu_skew_ratio=170.0

## Diagnostic Flags

`WORKER_CPU_SKEW`

