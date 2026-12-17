# Hill-Climb Iteration Report (full-gate)

- **Run Dir**: `/work/results/hillclimb/runs/20261217T152434Z-1609-full-gate`
- **Timestamp**: `2026-12-17T15:32:05Z`
- **Git**: `34ad93f` (dirty=True)
- **Verdict**: **KEEP (New Best)**
- **vs Best (full-gate)**: Phase 1 score `180.3223` vs `129.0065` (`+39.78%`)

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
| 1 | 164.9 | 43539.2 | 264.03x | 294912 | 6464 | 45.62x | 3407872 | 9728 | 350.32x | PASS |
| 2 | 288.0 | 77980.9 | 270.77x | 421888 | 3424 | 123.22x | 3801088 | 7360 | 516.45x | PASS |
| 4 | 435.6 | 46182.6 | 106.02x | 290816 | 5440 | 53.46x | 3276800 | 11648 | 281.32x | PASS |

- **Phase 1 Composite**: `180.3223` | **Phase 2 Estimate**: `234.9531` | **Scaling 2c**: `0.8955` | **Scaling 4c**: `0.2652`

## Diagnostic Flags

`NONE`

