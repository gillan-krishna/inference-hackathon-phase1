# Hill-Climb Iteration Report (cold-io)

- **Run Dir**: `/work/results/hillclimb/runs/20261218T043626Z-363-cold-io`
- **Timestamp**: `2026-12-18T04:42:55Z`
- **Git**: `0000b52` (dirty=True)
- **Verdict**: **KEEP (New Best)**
- **vs Best (cold-io)**: Phase 1 score `106.1742` vs `49.6336` (`+113.92%`)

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
| 1 | 164.3 | 26224.5 | 159.61x | 237568 | 4928 | 48.21x | 3014656 | 9728 | 309.89x | PASS |
| 2 | 270.8 | 30540.1 | 112.78x | 251904 | 4672 | 53.92x | 2654208 | 10752 | 246.86x | PASS |
| 4 | 407.4 | 30454.1 | 74.75x | 227328 | 4864 | 46.74x | 1785856 | 10112 | 176.61x | PASS |

- **Phase 1 Composite**: `106.1742` | **Phase 2 Estimate**: `137.9850` | **Scaling 2c**: `0.5823` | **Scaling 4c**: `0.2903`

## Diagnostic Flags

`NONE`

