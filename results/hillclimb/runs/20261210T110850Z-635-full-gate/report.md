# Hill-Climb Iteration Report (full-gate)

- **Run Dir**: `/work/results/hillclimb/runs/20261210T110850Z-635-full-gate`
- **Timestamp**: `2026-12-10T11:20:15Z`
- **Git**: `e456fa5` (dirty=True)
- **Verdict**: **REVERT (Regression)**
- **vs Best (full-gate)**: Phase 1 score `57.6087` vs `129.0065` (`-55.34%`)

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
| 1 | 164.9 | 18657.2 | 113.14x | 294912 | 13056 | 22.59x | 3407872 | 30208 | 112.81x | PASS |
| 2 | 288.0 | 20056.6 | 69.64x | 421888 | 11520 | 36.62x | 3801088 | 33792 | 112.48x | PASS |
| 4 | 435.6 | 17528.0 | 40.24x | 290816 | 13312 | 21.85x | 3276800 | 35328 | 92.75x | PASS |

- **Phase 1 Composite**: `57.6087` | **Phase 2 Estimate**: `75.1616` | **Scaling 2c**: `0.5375` | **Scaling 4c**: `0.2349`

## Syscall Rates (per Request)

total=0.2688, recvmmsg=0.0412, sendmmsg=0.0289, pread64=0.0, io_uring_enter=0.0, write=0.082, writev=0.0, futex=0.0673, epoll_wait=0.0277

## Memory, I/O & Worker Skew

rss_mib=34.72, cgroup_current_mib=2.7, cgroup_peak_mib=41.2, cgroup_anon_mib=0.98, cgroup_file_mib=0.0, pgmajfault_delta=0, phys_read_bytes_per_req=0.0, worker_cpu_skew_ratio=1.144

## Diagnostic Flags

`LOCK_CONTENTION_FUTEX`

