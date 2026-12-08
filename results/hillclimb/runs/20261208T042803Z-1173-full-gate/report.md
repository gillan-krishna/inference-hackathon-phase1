# Hill-Climb Iteration Report (full-gate)

- **Run Dir**: `/work/results/hillclimb/runs/20261208T042803Z-1173-full-gate`
- **Timestamp**: `2026-12-08T04:37:19Z`
- **Git**: `93fa89d` (dirty=True)
- **Verdict**: **KEEP (New Best)**
- **vs Best (full-gate)**: Phase 1 score `126.8812` vs `101.6565` (`+24.81%`)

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
| 1 | 164.9 | 32332.8 | 196.08x | 294912 | 7744 | 38.08x | 3407872 | 10496 | 324.68x | PASS |
| 2 | 288.0 | 34725.8 | 120.58x | 421888 | 7872 | 53.59x | 3801088 | 12032 | 315.91x | PASS |
| 4 | 435.6 | 36591.2 | 84.00x | 290816 | 7040 | 41.31x | 3276800 | 11264 | 290.91x | PASS |

- **Phase 1 Composite**: `126.8812` | **Phase 2 Estimate**: `164.4054` | **Scaling 2c**: `0.537` | **Scaling 4c**: `0.2829`

## Syscall Rates (per Request)

total=0.2028, recvmmsg=0.0337, sendmmsg=0.021, pread64=0.0, io_uring_enter=0.0, write=0.0679, writev=0.0, futex=0.039, epoll_wait=0.0202

## Memory, I/O & Worker Skew

rss_mib=132.47, cgroup_current_mib=2.22, cgroup_peak_mib=40.16, cgroup_anon_mib=0.98, cgroup_file_mib=0.0, pgmajfault_delta=0, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.19

## Diagnostic Flags

`NONE`

