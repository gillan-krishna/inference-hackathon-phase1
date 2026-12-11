# Hill-Climb Iteration Report (full-gate)

- **Run Dir**: `/work/results/hillclimb/runs/20261211T064543Z-22794-full-gate`
- **Timestamp**: `2026-12-11T06:56:32Z`
- **Git**: `eab17e3` (dirty=True)
- **Verdict**: **REVERT (Regression)**
- **vs Best (full-gate)**: Phase 1 score `126.9551` vs `129.0065` (`-1.59%`)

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
| 1 | 164.9 | 35705.9 | 216.53x | 294912 | 6976 | 42.28x | 3407872 | 10496 | 324.68x | PASS |
| 2 | 288.0 | 33405.7 | 115.99x | 421888 | 7872 | 53.59x | 3801088 | 12032 | 315.91x | PASS |
| 4 | 435.6 | 34353.5 | 78.86x | 290816 | 7360 | 39.51x | 3276800 | 12288 | 266.67x | PASS |

- **Phase 1 Composite**: `126.9551` | **Phase 2 Estimate**: `164.6519` | **Scaling 2c**: `0.4678` | **Scaling 4c**: `0.2405`

## Syscall Rates (per Request)

total=0.2186, recvmmsg=0.0357, sendmmsg=0.0233, pread64=0.0, io_uring_enter=0.0, write=0.0737, writev=0.0, futex=0.0637, epoll_wait=0.0221

## Memory, I/O & Worker Skew

rss_mib=85.88, cgroup_current_mib=2.94, cgroup_peak_mib=40.17, cgroup_anon_mib=0.98, cgroup_file_mib=0.0, pgmajfault_delta=0, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.248

## Diagnostic Flags

`LOCK_CONTENTION_FUTEX`

