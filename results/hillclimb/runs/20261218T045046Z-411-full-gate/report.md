# Hill-Climb Iteration Report (full-gate)

- **Run Dir**: `/work/results/hillclimb/runs/20261218T045046Z-411-full-gate`
- **Timestamp**: `2026-12-18T05:00:08Z`
- **Git**: `0000b52` (dirty=True)
- **Verdict**: **REVERT (Regression)**
- **vs Best (full-gate)**: Phase 1 score `135.2430` vs `192.4861` (`-29.74%`)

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
| 1 | 164.9 | 32095.5 | 194.64x | 294912 | 8064 | 36.57x | 3407872 | 14464 | 235.61x | PASS |
| 2 | 288.0 | 57073.7 | 198.17x | 421888 | 4608 | 91.56x | 3801088 | 13184 | 288.31x | PASS |
| 4 | 435.6 | 49953.3 | 114.68x | 290816 | 5120 | 56.80x | 3276800 | 12288 | 266.67x | PASS |

- **Phase 1 Composite**: `135.2430` | **Phase 2 Estimate**: `176.6258` | **Scaling 2c**: `0.8891` | **Scaling 4c**: `0.3891`

## Diagnostic Flags

`NONE`

