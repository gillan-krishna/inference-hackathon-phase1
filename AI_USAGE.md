# AI usage disclosure

See `submission-and-ai-policy.md` for what is required. All AI sessions that contributed to this repository are logged below with exact model IDs and unedited native transcripts under `transcripts/`.

## Summary

| Tool | Model ID(s) | Sessions | Input tokens | Output tokens | Cache read / write tokens | Cost (USD) | How totals were obtained |
|---|---|---:|---:|---:|---:|---:|---|
| Antigravity | `gemini-4-neon-high` | 1 (main) | 71 730 | 6 401 | 182 816 / 0 | not exposed | Exact sum from `transcripts/2026-12-07-antigravity-main-setup.jsonl` (`transcripts/usage/2026-12-07-setup-usage.json`) |
| Antigravity | `gemini-4-neon-medium` | 1 (main) | 236 355 | 5 375 | 233 676 / 0 | not exposed | Exact sum from `transcripts/2026-12-07-antigravity-main-setup.jsonl` (`transcripts/usage/2026-12-07-setup-usage.json`) |
| Antigravity | `gemini-4-carbon-high` | 1 (main) | 2 607 002 | 140 759 | 10 699 475 / 0 | not exposed | Exact sum from `transcripts/2026-12-07-antigravity-main-setup.jsonl` (`transcripts/usage/2026-12-07-setup-usage.json`) |
| Antigravity | `gemini-4-hydrogen-high` | 1 (main) | 4 035 950 | 135 995 | 42 544 581 / 0 | not exposed | Exact sum from `transcripts/2026-12-07-antigravity-main-setup.jsonl` (`transcripts/usage/2026-12-07-setup-usage.json`) |

Note: Eleven specialist subagent invocations occurred across the setup, hill-climb lab, Sprint 1 HTTP/3 server implementation, and Iteration 1 profiling sprints (conversation IDs `c27866f6-3824-4e01-8f64-2bd77d220725`, `38805e98-5a37-4cc0-9e26-768ae0cc28e6`, `8f3966f2-d900-4e7b-a3fc-f973fa6a8034`, `5c6cbb22-5ee7-4a24-af29-6382968caab5`, `ba7178a5-baef-4860-997f-33fd8145f248`, `be14fc22-2f15-42bb-9269-4582f04586f3`, `362234b8-8fa8-4b28-adcf-37140bfb2c74`, `2871bea1-d5f9-4cf4-9d0a-3a52e7e49a6b`, `5d068948-0c7d-4d9d-9746-89787a97a936`, `d0fd21e6-9364-453e-aa19-611bc00c80f5`, and `fbd85d5b-becc-467d-a727-e63e63ac63df`). Their native `transcript_full.jsonl` files reside in separate Antigravity brain directories outside the agent sandbox; copy them into `transcripts/` on the host and run `python3 tests/sync_ai_usage.py` to reconcile subagent token totals before tagging.

## Session log

| Date | Tool / model | Transcript file | Tokens in / out | Goal of session | What was kept |
|---|---|---|---|---|---|
| 2026-12-07 | antigravity / `gemini-4-neon-high`, `gemini-4-neon-medium`, `gemini-4-carbon-high`, `gemini-4-hydrogen-high` | `transcripts/2026-12-07-antigravity-main-setup.jsonl` | 6 951 037 / 288 530 | Understand competition rules, design subagent org, flatten starter kit, scaffold C17 R3/R9 foundation + hill-climb lab, implement Sprint 1 HTTP/3 server (`ngtcp2`+`nghttp3`+`wolfSSL`), verify conformance/sanitizers/`rulecheck`, benchmark vs `nginx` at 1/2/4 cores, and profile Iteration 1 bottlenecks | Flattened repo (`c3a1071`), R3/R9 foundation (`2c1937a`), `tests/hillclimb/` lab (`3ace454`), pinned submodules (`ngtcp2` `v1.26.0`, `nghttp3` `v1.19.0`, `wolfssl` `v5.9.4-stable`), `vendor/quic-headers/`, `src/*.c`, `include/*.h`, `Dockerfile.build`, `Makefile`, `results/hillclimb/` Iteration 1 artifacts |

## Narrative

- **What AI was used for vs. human direction:** The human co-founder directed the competition strategy review, approved selecting a winning architecture with strict personal-PC safety guardrails, questioned C17 vs Rust/Zig/C++ safety tradeoffs, commissioned the containerized hill-climbing test environment with a dedicated profiler subagent, and initiated the Iteration 1 baseline benchmark against the 63k RPS @ 8 cores target. Antigravity implemented the full C17 HTTP/3 server (`alloc.c`, `store.c`, `sink.c`, `protocol.c`, `transport.c`, `main.c`) using vendored `ngtcp2`, `nghttp3`, and `wolfSSL`, ran the offline `FROM scratch` build, executed live `ASan`/`UBSan` conformance + `rulecheck` + 1/2/4-core A/B benchmarks vs `nginx`, and ran `hillclimb-profiler` (`fbd85d5b-becc-467d-a727-e63e63ac63df`) to diagnose Iteration 2 bottlenecks.
- **What was caught/corrected:** Trimmed wolfSSL configure flags (`--disable-rng-autofork --disable-webclient --disable-ocsp* --disable-crl* --disable-jobserver`) plus `-ffunction-sections -fdata-sections -Wl,--gc-sections` to eliminate GNU `ld` static-link `dlopen`/`getaddrinfo` warnings and `make` jobserver warnings; handled Windows MSYS path conversion and `-f` binary checks in `tests/hillclimb/run_hillclimb.sh`; rebuilt `hillclimb-lab:local` `/opt/deps` to fix `server-prof`/`server-asan` TLS handshakes; verified `SO_REUSEPORT` worker skew (`170.0x`), `wolfSSL_RAND_bytes` `getpid`/`getrandom` overhead (`45.8%` of syscalls), unbatched sink writes (`34.1%` of syscall time), and direct-mapped cache aliasing (`5.37%` steady-state misses) via `hillclimb-profiler`.
- **Independent verification performed:** Verified offline `--network=none` static `Dockerfile.build` with zero warnings, `rulecheck` (`R3 PASS`, `R9 PASS`), `run_tests.sh` (`PASS`), `gcc -fanalyzer` (`PASS`), live `ASan`/`UBSan` + `kit/conformance.py` (`0` MUST failures, `10/10` SHOULD pass), and 1/2/4-core A/B benchmarks vs `starter-baseline-nginx:h3` (**23.0x–24.7x** throughput, **11.4x–16.5x** p50, **56.4x–65.6x** p99).

## Redactions

| File | What was redacted and why |
|---|---|
| None | All transcripts are committed unedited in native JSONL format. |
