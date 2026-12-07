# Hill-Climb Iteration Report (full-gate)

- **Run Dir**: `/work/results/hillclimb/runs/20261207T185021Z-1809-full-gate`
- **Timestamp**: `2026-12-07T19:03:07Z`
- **Git**: `c47611b` (dirty=True)
- **Verdict**: **REJECT (Safety/Gate Failure)**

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
| sigkill_pass | FAIL |
| nginx_20pct_gate | PASS |

## A/B Performance vs Stock Nginx

| Cores | Base RPS | Cand RPS | Thr Ratio | Base p50 (us) | Cand p50 (us) | p50 Ratio | Base p99 (us) | Cand p99 (us) | p99 Ratio | >=1.20x |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| 1 | 164.9 | 10251.3 | 62.17x | 294912 | 23040 | 12.80x | 3407872 | 44032 | 77.40x | PASS |
| 2 | 288.0 | 14638.2 | 50.83x | 421888 | 17920 | 23.54x | 3801088 | 34816 | 109.18x | PASS |
| 4 | 435.6 | 20010.4 | 45.94x | 290816 | 12672 | 22.95x | 3276800 | 21760 | 150.59x | PASS |

- **Phase 1 Composite**: `48.5435` | **Phase 2 Estimate**: `62.8476` | **Scaling 2c**: `0.714` | **Scaling 4c**: `0.488`

## Syscall Rates (per Request)

total=0.1894, recvmmsg=0.0347, sendmmsg=0.0226, pread64=0.018, io_uring_enter=0.0, write=0.0725, writev=0.0, futex=0.0004, epoll_wait=0.0211

## Memory, I/O & Worker Skew

rss_mib=132.41, cgroup_current_mib=2.72, cgroup_peak_mib=39.84, cgroup_anon_mib=0.97, cgroup_file_mib=0.0, pgmajfault_delta=0, phys_read_bytes_per_req=2332.92, worker_cpu_skew_ratio=1.098

## Diagnostic Flags

`NONE`

