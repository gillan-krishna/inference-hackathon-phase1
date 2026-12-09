# Hill-Climb Iteration Report (full-gate)

- **Run Dir**: `/work/results/hillclimb/runs/20261209T083237Z-21111-full-gate`
- **Timestamp**: `2026-12-09T08:41:37Z`
- **Git**: `f32beb1` (dirty=True)
- **Verdict**: **KEEP (New Best)**
- **vs Best (full-gate)**: Phase 1 score `129.0065` vs `126.8812` (`+1.68%`)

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
| 1 | 164.9 | 32446.7 | 196.77x | 294912 | 7680 | 38.40x | 3407872 | 10496 | 324.68x | PASS |
| 2 | 288.0 | 35558.0 | 123.47x | 421888 | 7552 | 55.86x | 3801088 | 11264 | 337.45x | PASS |
| 4 | 435.6 | 36782.9 | 84.44x | 290816 | 7040 | 41.31x | 3276800 | 11264 | 290.91x | PASS |

- **Phase 1 Composite**: `129.0065` | **Phase 2 Estimate**: `167.1338` | **Scaling 2c**: `0.5479` | **Scaling 4c**: `0.2834`

## Syscall Rates (per Request)

total=0.2, recvmmsg=0.0337, sendmmsg=0.0211, pread64=0.0, io_uring_enter=0.0, write=0.0669, writev=0.0, futex=0.0393, epoll_wait=0.0197

## Memory, I/O & Worker Skew

rss_mib=132.57, cgroup_current_mib=2.7, cgroup_peak_mib=41.3, cgroup_anon_mib=0.98, cgroup_file_mib=0.0, pgmajfault_delta=0, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.178

## Diagnostic Flags

`NONE`

