# AI usage disclosure

See `submission-and-ai-policy.md` for what is required. All AI sessions and specialist subagent invocations that contributed to this repository are logged below with exact model IDs and complete, unedited native transcripts under `transcripts/`, reconciled via `python3 tests/sync_ai_usage.py --output-json transcripts/usage/phase1-usage.json`.

## Summary

| Tool | Model ID(s) | Sessions / Files | Input tokens | Output tokens | Cache read / write tokens | Cost (USD) | How totals were obtained |
|---|---|---:|---:|---:|---:|---:|---|
| Antigravity | `gemini-4-carbon-high` | 3 | 7 481 628 | 563 394 | 66 726 737 / 0 | not exposed | Exact sum from `transcripts/*.jsonl` (`transcripts/usage/phase1-usage.json`) |
| Antigravity | `gemini-4-carbon-medium` | 1 | 1 249 016 | 44 520 | 1 885 959 / 0 | not exposed | Exact sum from `transcripts/*.jsonl` (`transcripts/usage/phase1-usage.json`) |
| Antigravity | `gemini-4-hydrogen-high` | 16 | 38 666 307 | 1 838 076 | 315 400 438 / 0 | not exposed | Exact sum from `transcripts/*.jsonl` (`transcripts/usage/phase1-usage.json`) |
| Antigravity | `gemini-4-hydrogen-tiered-high` | 2 | 1 086 393 | 92 543 | 5 029 345 / 0 | not exposed | Exact sum from `transcripts/*.jsonl` (`transcripts/usage/phase1-usage.json`) |
| Antigravity | `gemini-4-neon-high` | 7 | 10 688 988 | 1 172 758 | 187 207 736 / 0 | not exposed | Exact sum from `transcripts/*.jsonl` (`transcripts/usage/phase1-usage.json`) |
| Antigravity | `gemini-4-neon-medium` | 4 | 1 295 238 | 94 683 | 16 766 912 / 0 | not exposed | Exact sum from `transcripts/*.jsonl` (`transcripts/usage/phase1-usage.json`) |
| **Team Total** | **6 model IDs** | **22 files (2 898 records)** | **60 467 570** | **3 805 974** | **593 017 127 / 0** | not exposed | `python3 tests/sync_ai_usage.py --output-json transcripts/usage/phase1-usage.json` |

## Session log

| Date | Tool / model(s) | Transcript file | Tokens in / out | Goal of session | What was kept |
|---|---|---|---:|---|---|
| 2026-12-07 | antigravity / `gemini-4-carbon-high`, `gemini-4-hydrogen-high`, `gemini-4-neon-high`, `gemini-4-neon-medium` | `transcripts/2026-12-07-antigravity-main-setup.jsonl` | 18 094 654 / 1 093 639 | Repo setup, R3/R9 C17 foundation, hill-climb harness, HTTP/3 server (`ngtcp2`+`nghttp3`+`wolfSSL`), Stages S1–S9 (zero-syscall RNG, R3 slab arena, cBPF DCID steering, cache-first store, AVX2/SWAR JSON, MPSC flat-combining sinks) | `c3a1071` through `4b45456` |
| 2026-12-07 | antigravity / `gemini-4-carbon-high`, `gemini-4-hydrogen-high`, `gemini-4-neon-high`, `gemini-4-neon-medium` | `transcripts/2026-12-07-antigravity-scoring-strategy.jsonl` | 1 605 434 / 79 203 | Phase 1 & Phase 2 scoring-matrix analysis, bottleneck & symmetry audit | `docs/scoring-strategy-report.md` |
| 2026-12-07 | antigravity / `gemini-4-hydrogen-high` | `transcripts/2026-12-07-antigravity-{2871bea1,362234b8,38805e98,5c6cbb22,5d068948,8f3966f2,ba7178a5,be14fc22,c27866f6,d0fd21e6,fbd85d5b}.jsonl` (11 subagent files) | 1 426 989 / 357 379 | Eleven specialist subagent sprints covering repo setup, hill-climb lab, Sprint 1 HTTP/3 modules, and Iteration 1–2 profiling | Integrated into `3ace454`–`94f2fc4` |
| 2026-12-08 | antigravity / `gemini-4-hydrogen-high`, `gemini-4-neon-high` | `transcripts/2026-12-08-antigravity-7ee9a4c8.jsonl` | 319 525 / 39 063 | Stage 7–8 AVX2 parser, direct wolfCrypt AEAD, SWAR numbers, and cold-io profiling | `93fa89d`, `f32beb1` |
| 2026-12-09 | antigravity / `gemini-4-hydrogen-high`, `gemini-4-neon-high`, `gemini-4-neon-medium` | `transcripts/2026-12-09-antigravity-{8e1290f1,b8060107}.jsonl` | 1 901 301 / 109 438 | Stage 9 MPSC flat-combining sinks + Stage 10 cleanup & Phase 2 playbook | `4b45456`, `e456fa5` |
| 2026-12-10 | antigravity / `gemini-4-carbon-high`, `gemini-4-carbon-medium`, `gemini-4-hydrogen-high`, `gemini-4-hydrogen-tiered-high`, `gemini-4-neon-high` | `transcripts/2026-12-10-antigravity-{5215bb33,61866975,8a182710,b324da8b}.jsonl` | 35 741 829 / 1 904 663 | Stage 11 lean wolfSSL, hybrid allocator experiments, local-FS lock-free sinks, `entrypoint.sh` contract | `d761672`, `eab17e3` |
| 2026-12-11 | antigravity / `gemini-4-neon-high`, `gemini-4-neon-medium` | `transcripts/2026-12-11-antigravity-{f34cf956,ae854787}.jsonl` | 1 377 838 / 222 589 | Multi-level kernel/syscall/I/O/storage/algorithmic profiling, S11 regression fix (zero-syscall 36-class arena slabs, transport RTT/flush tuning), 6–8 GiB adaptive-prefix AVX2 store pre-reducer, hybrid local-FS + flat-combining sinks, `REPORT.md` & `AI_USAGE.md` reconciliation | `src/alloc.c`, `src/transport.c`, `src/store.c`, `include/store.h`, `src/sink.c`, `include/sink.h`, `REPORT.md`, `AI_USAGE.md` |

## Narrative

- **What AI was used for vs. human direction:** The human author directed every architectural decision, competition strategy review, personal-PC guardrail, benchmarking run, and keep/revert verdict across Stages S0–S12. Antigravity implemented and profiled the C17 HTTP/3 server (`src/alloc.c`, `src/store.c`, `src/sink.c`, `src/protocol.c`, `src/transport.c`, `src/main.c`), vendored build (`Dockerfile.build`), and containerized hill-climb telemetry harness (`tests/hillclimb/`).
- **What was caught/corrected:** Every change was measured via `tests/hillclimb/run_hillclimb.sh` (`rulecheck`, `-fanalyzer`, ASan/UBSan, `kit/conformance.py`, 1/2/4-core A/B vs stock `nginx`, `cold-io`, C12 slow clients, C18 `SIGKILL` sinkcheck, `strace`, and cgroup telemetry). Regressions—such as Stage 11's hot-path `mmap`/`munmap` TLB shootdowns (`-55.3%`) and aggressive 1-core sink flushing (`-23%` on 1c)—were identified from raw `strace`/benchmark outputs and reverted or redesigned.
- **Independent verification performed:** Offline `docker build --network=none`, `rulecheck` (`R3 PASS`, `R9 PASS`), `gcc -fanalyzer` (`0` warnings), ASan/UBSan + `kit/conformance.py` (`0` MUST failures, `10/10` SHOULD pass), C12 slow-client gate (`PASS`), C18 `SIGKILL` durability (`0` errors), `cold-io` (`+11.7%` new best, `0.0076` `pread64`/req), and `full-gate` (`201.6×`–`216.5×` 1c throughput vs `nginx`, `9/9` gates `PASS`).

## Redactions

| File | What was redacted and why |
|---|---|
| None | All 22 transcripts are committed unedited in native JSONL format. |
