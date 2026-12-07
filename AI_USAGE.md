# AI usage disclosure

See `submission-and-ai-policy.md` for what is required. All AI sessions that contributed to this repository are logged below with exact model IDs and unedited native transcripts under `transcripts/`.

## Summary

| Tool | Model ID(s) | Sessions | Input tokens | Output tokens | Cache read / write tokens | Cost (USD) | How totals were obtained |
|---|---|---:|---:|---:|---:|---:|---|
| Antigravity | `gemini-4-neon-high` | 1 (main) | 71 730 | 6 401 | 182 816 / 0 | not exposed | Exact sum from `transcripts/2026-12-07-antigravity-main-setup.jsonl` (`transcripts/usage/2026-12-07-setup-usage.json`) |
| Antigravity | `gemini-4-neon-medium` | 1 (main) | 236 355 | 5 375 | 233 676 / 0 | not exposed | Exact sum from `transcripts/2026-12-07-antigravity-main-setup.jsonl` (`transcripts/usage/2026-12-07-setup-usage.json`) |
| Antigravity | `gemini-4-carbon-high` | 1 (main) | 900 225 | 57 602 | 1 834 797 / 0 | not exposed | Exact sum from `transcripts/2026-12-07-antigravity-main-setup.jsonl` (`transcripts/usage/2026-12-07-setup-usage.json`) |
| Antigravity | `gemini-4-hydrogen-high` | 1 (main) | 1 176 814 | 33 336 | 4 495 992 / 0 | not exposed | Exact sum from `transcripts/2026-12-07-antigravity-main-setup.jsonl` (`transcripts/usage/2026-12-07-setup-usage.json`) |

Note: Seven specialist subagent invocations occurred across the setup and hill-climb lab sprints (conversation IDs `c27866f6-3824-4e01-8f64-2bd77d220725`, `38805e98-5a37-4cc0-9e26-768ae0cc28e6`, `8f3966f2-d900-4e7b-a3fc-f973fa6a8034`, `5c6cbb22-5ee7-4a24-af29-6382968caab5`, `ba7178a5-baef-4860-997f-33fd8145f248`, `be14fc22-2f15-42bb-9269-4582f04586f3`, `362234b8-8fa8-4b28-adcf-37140bfb2c74`). Their native `transcript_full.jsonl` files reside in separate Antigravity brain directories outside the agent sandbox; copy them into `transcripts/` on the host and run `python3 tests/sync_ai_usage.py` to reconcile subagent token totals before tagging.

## Session log

| Date | Tool / model | Transcript file | Tokens in / out | Goal of session | What was kept |
|---|---|---|---|---|---|
| 2026-12-07 | antigravity / `gemini-4-neon-high`, `gemini-4-neon-medium`, `gemini-4-carbon-high`, `gemini-4-hydrogen-high` | `transcripts/2026-12-07-antigravity-main-setup.jsonl` | 2 385 124 / 102 714 | Understand competition rules, design subagent org, flatten starter kit, scaffold C17 R3/R9 foundation + PC-safety guardrails, and build the containerized hill-climbing & multi-profiler lab (`tests/hillclimb/`) | Flattened starter repo (`c3a1071`), `include/*.h`, `src/*.c`, `Makefile` (+ sanitizer/profiler targets), `Dockerfile.build`, `hackathon.toml`, `run_tests.sh`, `tests/safe_dev.sh`, `tests/pc_guardrails.md`, `tests/sync_ai_usage.py`, `tests/hillclimb/*` |

## Narrative

- **What AI was used for vs. human direction:** The human co-founder directed the competition strategy review, approved selecting a winning architecture with strict personal-PC safety guardrails, questioned C17 vs Rust/Zig/C++ safety tradeoffs, and commissioned an automated hill-climbing test environment with a dedicated profiler subagent. Antigravity audited `tools/rulecheck/rulecheck.py`, `tools/rulecheck/profiles.py`, `kit/reference.py`, `kit/qualify.py`, and the Phase 1/2 specifications, recommended C17 with mandatory sanitizers, and orchestrated specialist subagents to scaffold the C17 foundation, PC-safe dev wrappers, and the `tests/hillclimb/` containerized multi-profiler lab (`perf`, `strace`, `/proc` & cgroup telemetry, `ASan`/`UBSan`, `-fanalyzer`, and scaled-physics `cold-io` mode).
- **What was caught/corrected during setup:** While inspecting `rulecheck`, we found that Rust's `-F unsafe_code` and lexical allocation rules (`PROFILES["rust"]`) complicate zero-copy syscalls and SIMD, and that on Windows the starter kit was unpacked inside a nested subdirectory (`candidate-starter-kit/candidate-starter-kit/`) without Git or LF line endings. We flattened the repo before the initial commit, added `.gitattributes` to force LF line endings across C/shell/build files, eliminated Windows UDP-NAT jitter by running `loadgen` and `conformance.py` inside a `--network container:<srv>` lab container, and added scaled `cold-io` (1.5 GiB store inside a 1 GiB cgroup) so personal-PC iteration reproduces full-scale page-cache eviction without 7 GiB disk churn.
- **Independent verification performed:** Verified LF-only line endings (`hasCR=False`), absence of R3 allocation calls outside `src/alloc.c`/`include/alloc.h`, and absence of network-fetch commands in `Makefile` and `Dockerfile.build`. Full `docker build`, `rulecheck`, sanitizer, and hill-climb runs remain to be executed once Docker Desktop is started with `.wslconfig` caps.

## Redactions

| File | What was redacted and why |
|---|---|
| None | All transcripts are committed unedited in native JSONL format. |
