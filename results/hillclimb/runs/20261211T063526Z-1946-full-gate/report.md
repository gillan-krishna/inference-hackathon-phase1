# Hill-Climb Iteration Report (full-gate)

- **Run Dir**: `/work/results/hillclimb/runs/20261211T063526Z-1946-full-gate`
- **Timestamp**: `2026-12-11T06:43:41Z`
- **Git**: `eab17e3` (dirty=True)
- **Verdict**: **REVERT (Regression)**
- **vs Best (full-gate)**: Phase 1 score `114.6642` vs `129.0065` (`-11.12%`)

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
| 1 | 164.9 | 25078.6 | 152.08x | 294912 | 9984 | 29.54x | 3407872 | 15744 | 216.46x | PASS |
| 2 | 288.0 | 35373.8 | 122.83x | 421888 | 7360 | 57.32x | 3801088 | 11008 | 345.30x | PASS |
| 4 | 435.6 | 36240.0 | 83.20x | 290816 | 6976 | 41.69x | 3276800 | 11520 | 284.44x | PASS |

- **Phase 1 Composite**: `114.6642` | **Phase 2 Estimate**: `148.5652` | **Scaling 2c**: `0.7053` | **Scaling 4c**: `0.3613`

## Syscall Rates (per Request)

total=0.2184, recvmmsg=0.0358, sendmmsg=0.0235, pread64=0.0, io_uring_enter=0.0, write=0.074, writev=0.0, futex=0.0624, epoll_wait=0.0226

## Memory, I/O & Worker Skew

rss_mib=83.77, cgroup_current_mib=2.92, cgroup_peak_mib=39.9, cgroup_anon_mib=0.98, cgroup_file_mib=0.0, pgmajfault_delta=0, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.163

## Diagnostic Flags

`LOCK_CONTENTION_FUTEX`

