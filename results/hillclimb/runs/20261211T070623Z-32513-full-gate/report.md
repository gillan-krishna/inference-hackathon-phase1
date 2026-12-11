# Hill-Climb Iteration Report (full-gate)

- **Run Dir**: `/work/results/hillclimb/runs/20261211T070623Z-32513-full-gate`
- **Timestamp**: `2026-12-11T07:15:30Z`
- **Git**: `eab17e3` (dirty=True)
- **Verdict**: **REVERT (Regression)**
- **vs Best (full-gate)**: Phase 1 score `123.5910` vs `129.0065` (`-4.20%`)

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
| 1 | 164.9 | 33240.3 | 201.58x | 294912 | 7488 | 39.38x | 3407872 | 12032 | 283.23x | PASS |
| 2 | 288.0 | 34084.4 | 118.35x | 421888 | 7680 | 54.93x | 3801088 | 11776 | 322.78x | PASS |
| 4 | 435.6 | 34671.1 | 79.59x | 290816 | 7360 | 39.51x | 3276800 | 11776 | 278.26x | PASS |

- **Phase 1 Composite**: `123.5910` | **Phase 2 Estimate**: `160.2855` | **Scaling 2c**: `0.5127` | **Scaling 4c**: `0.2608`

## Syscall Rates (per Request)

total=0.2054, recvmmsg=0.0363, sendmmsg=0.0242, pread64=0.0, io_uring_enter=0.0, write=0.0697, writev=0.0, futex=0.0522, epoll_wait=0.023

## Memory, I/O & Worker Skew

rss_mib=85.9, cgroup_current_mib=2.32, cgroup_peak_mib=39.71, cgroup_anon_mib=0.98, cgroup_file_mib=0.0, pgmajfault_delta=0, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.366

## Diagnostic Flags

`LOCK_CONTENTION_FUTEX`, `WORKER_CPU_SKEW`

