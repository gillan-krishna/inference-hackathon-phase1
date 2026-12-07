# AI usage disclosure

See `submission-and-ai-policy.md` for what is required. All AI sessions that contributed to this repository are logged below with exact model IDs and unedited native transcripts under `transcripts/`.

## Summary

| Tool | Model ID(s) | Sessions | Input tokens | Output tokens | Cache read / write tokens | Cost (USD) | How totals were obtained |
|---|---|---:|---:|---:|---:|---:|---|
| Antigravity | `gemini-4-neon-high` | 1 (main) | 71 730 | 6 401 | 182 816 / 0 | not exposed | Exact sum from `transcripts/2026-12-07-antigravity-main-setup.jsonl` (`transcripts/usage/2026-12-07-setup-usage.json`) |
| Antigravity | `gemini-4-carbon-high` | 1 (main) | 432 344 | 38 072 | 1 834 797 / 0 | not exposed | Exact sum from `transcripts/2026-12-07-antigravity-main-setup.jsonl` (`transcripts/usage/2026-12-07-setup-usage.json`) |
| Antigravity | `gemini-4-hydrogen-high` | 1 (main) | 470 394 | 18 967 | 2 140 131 / 0 | not exposed | Exact sum from `transcripts/2026-12-07-antigravity-main-setup.jsonl` (`transcripts/usage/2026-12-07-setup-usage.json`) |

Note: Five specialist subagents were invoked during the setup sprint (conversation IDs `c27866f6-3824-4e01-8f64-2bd77d220725`, `38805e98-5a37-4cc0-9e26-768ae0cc28e6`, `8f3966f2-d900-4e7b-a3fc-f973fa6a8034`, `5c6cbb22-5ee7-4a24-af29-6382968caab5`, `ba7178a5-baef-4860-997f-33fd8145f248`). Their native `transcript_full.jsonl` files reside in separate Antigravity brain directories outside the agent sandbox; copy them into `transcripts/` on the host and run `python3 tests/sync_ai_usage.py` to reconcile subagent token totals before tagging.

## Session log

| Date | Tool / model | Transcript file | Tokens in / out | Goal of session | What was kept |
|---|---|---|---|---|---|
| 2026-12-07 | antigravity / `gemini-4-neon-high`, `gemini-4-carbon-high`, `gemini-4-hydrogen-high` | `transcripts/2026-12-07-antigravity-main-setup.jsonl` | 974 468 / 63 440 | Understand competition rules, design subagent org, flatten starter kit, initialize git repo, and scaffold C17 R3/R9 foundation + PC-safety guardrails | Flattened starter repo (`c3a1071`), `include/*.h`, `src/*.c`, `Makefile`, `Dockerfile.build`, `hackathon.toml`, `run_tests.sh`, `tests/safe_dev.sh`, `tests/pc_guardrails.md`, `tests/sync_ai_usage.py` |

## Narrative

- **What AI was used for vs. human direction:** The human co-founder directed the competition strategy review, approved selecting a winning architecture with strict personal-PC safety guardrails, and commissioned the repo setup. Antigravity audited `tools/rulecheck/rulecheck.py`, `tools/rulecheck/profiles.py`, `kit/reference.py`, `kit/qualify.py`, and the Phase 1/2 specifications, recommended C17 over Rust/GC runtimes due to `rulecheck`'s `-F unsafe_code` and strict receiver checks, and orchestrated 5 specialist subagents to scaffold the C17 foundation, R3 single-file allocator (`src/alloc.c`), strict R9 build contract (`Makefile` + digest-pinned `Dockerfile.build`), and PC-safe Docker wrappers (`tests/safe_dev.sh`).
- **What was caught/corrected during setup:** While inspecting `rulecheck`, we found that Rust's `-F unsafe_code` and lexical allocation rules (`PROFILES["rust"]`) complicate zero-copy syscalls and SIMD, and that on Windows the starter kit was unpacked inside a nested subdirectory (`candidate-starter-kit/candidate-starter-kit/`) without Git or LF line endings. We flattened the repo before the initial commit, added `.gitattributes` to force LF line endings across C/shell/build files, and avoided launching Docker Desktop automatically during setup so WSL 2 stays capped under `.wslconfig`.
- **Independent verification performed:** Verified LF-only line endings (`hasCR=False`), absence of R3 allocation calls outside `src/alloc.c`/`include/alloc.h`, and absence of network-fetch commands in `Makefile` and `Dockerfile.build`. Full `docker build --network=none` and `rulecheck` execution remain to be run once Docker Desktop is started with `.wslconfig` caps.

## Redactions

| File | What was redacted and why |
|---|---|
| None | All transcripts are committed unedited in native JSONL format. |
