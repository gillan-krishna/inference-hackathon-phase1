# Hill-Climb Iteration Report (cold-io)

- **Run Dir**: `/work/results/hillclimb/runs/20261217T175519Z-875-cold-io`
- **Timestamp**: `2026-12-17T17:59:19Z`
- **Git**: `34ad93f` (dirty=True)
- **Verdict**: **REVERT (Regression)**
- **vs Best (cold-io)**: Phase 1 score `48.7377` vs `49.6336` (`-1.80%`)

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
| 1 | 164.3 | 7367.0 | 44.84x | 237568 | 15744 | 15.09x | 3014656 | 37888 | 79.57x | PASS |
| 2 | 270.8 | 16568.8 | 61.18x | 251904 | 6720 | 37.49x | 2654208 | 23552 | 112.70x | PASS |
| 4 | 407.4 | 24368.3 | 59.81x | 227328 | 5120 | 44.40x | 1785856 | 15744 | 113.43x | PASS |

- **Phase 1 Composite**: `48.7377` | **Phase 2 Estimate**: `63.4908` | **Scaling 2c**: `1.1245` | **Scaling 4c**: `0.8269`

## Diagnostic Flags

`NONE`

