# Hill-Climb Iteration Report (full-gate)

- **Run Dir**: `/work/results/hillclimb/runs/20261217T174723Z-527-full-gate`
- **Timestamp**: `2026-12-17T17:54:51Z`
- **Git**: `34ad93f` (dirty=True)
- **Verdict**: **KEEP (New Best)**
- **vs Best (full-gate)**: Phase 1 score `192.4861` vs `180.3223` (`+6.75%`)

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
| 1 | 164.9 | 45908.8 | 278.40x | 294912 | 5632 | 52.36x | 3407872 | 9600 | 354.99x | PASS |
| 2 | 288.0 | 85298.0 | 296.17x | 421888 | 3072 | 137.33x | 3801088 | 6912 | 549.93x | PASS |
| 4 | 435.6 | 49202.8 | 112.95x | 290816 | 5120 | 56.80x | 3276800 | 10624 | 308.43x | PASS |

- **Phase 1 Composite**: `192.4861` | **Phase 2 Estimate**: `250.9434` | **Scaling 2c**: `0.929` | **Scaling 4c**: `0.2679`

## Diagnostic Flags

`NONE`

