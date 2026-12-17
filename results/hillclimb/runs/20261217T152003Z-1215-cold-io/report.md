# Hill-Climb Iteration Report (cold-io)

- **Run Dir**: `/work/results/hillclimb/runs/20261217T152003Z-1215-cold-io`
- **Timestamp**: `2026-12-17T15:23:59Z`
- **Git**: `34ad93f` (dirty=True)
- **Verdict**: **KEEP (New Best)**
- **vs Best (cold-io)**: Phase 1 score `49.6336` vs `41.4723` (`+19.68%`)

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
| 1 | 164.3 | 8112.0 | 49.37x | 237568 | 14464 | 16.42x | 3014656 | 38912 | 77.47x | PASS |
| 2 | 270.8 | 17016.8 | 62.84x | 251904 | 6592 | 38.21x | 2654208 | 22528 | 117.82x | PASS |
| 4 | 407.4 | 24296.4 | 59.64x | 227328 | 5056 | 44.96x | 1785856 | 16384 | 109.00x | PASS |

- **Phase 1 Composite**: `49.6336` | **Phase 2 Estimate**: `64.7076` | **Scaling 2c**: `1.0489` | **Scaling 4c**: `0.7488`

## Diagnostic Flags

`NONE`

