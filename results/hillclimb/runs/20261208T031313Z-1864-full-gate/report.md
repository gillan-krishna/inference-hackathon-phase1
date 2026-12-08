# Hill-Climb Iteration Report (full-gate)

- **Run Dir**: `/work/results/hillclimb/runs/20261208T031313Z-1864-full-gate`
- **Timestamp**: `2026-12-08T03:23:04Z`
- **Git**: `77ad943` (dirty=True)
- **Verdict**: **KEEP (New Best)**
- **vs Best (full-gate)**: Phase 1 score `101.6565` vs `48.7965` (`+108.33%`)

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
| 1 | 164.9 | 28833.9 | 174.86x | 294912 | 8576 | 34.39x | 3407872 | 14336 | 237.71x | PASS |
| 2 | 288.0 | 29476.9 | 102.35x | 421888 | 8448 | 49.94x | 3801088 | 18688 | 203.40x | PASS |
| 4 | 435.6 | 34629.8 | 79.50x | 290816 | 7232 | 40.21x | 3276800 | 15232 | 215.13x | PASS |

- **Phase 1 Composite**: `101.6565` | **Phase 2 Estimate**: `132.2547` | **Scaling 2c**: `0.5112` | **Scaling 4c**: `0.3003`

## Syscall Rates (per Request)

total=0.2172, recvmmsg=0.0357, sendmmsg=0.0225, pread64=0.0, io_uring_enter=0.0, write=0.0678, writev=0.0, futex=0.0478, epoll_wait=0.0218

## Memory, I/O & Worker Skew

rss_mib=130.57, cgroup_current_mib=2.67, cgroup_peak_mib=42.05, cgroup_anon_mib=0.98, cgroup_file_mib=0.0, pgmajfault_delta=0, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.219

## Diagnostic Flags

`NONE`

