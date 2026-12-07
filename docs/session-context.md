# Project Context & Optimization Handoff

This document captures the complete engineering state, key discoveries, and next steps for our C17 HTTP/3 inference router submission so any future session can resume immediately without re-discovering prior findings.

---

## 1. Competition Objective & Hard Constraints

- **Target:** Maximize Phase 1 (70 pts) + Phase 2 (100 pts) scoring-matrix performance on an HTTP/3 (`QUIC v1`, TLS 1.3) JSON inference router with persistent entity store lookups and crash-durable sinks.
- **Competitive Benchmark:** Competitors are around `63,000+` RPS on 8 cores; our local Windows/WSL2 Docker Desktop workstation has 6 engine CPUs (`~20 GiB` RAM) and benchmarks at `1c / 2c / 4c` (plus 8-core linear projections).
- **Non-Negotiable Rules:**
  - **R3:** All heap allocations (`malloc`/`calloc`/`realloc`/`free`) restricted strictly to `src/alloc.c`; max 4 GiB.
  - **R9:** Static `linux/amd64` ELF produced offline via `docker build --network=none -f Dockerfile.build --output type=local,dest=build .`, vendored dependencies, all strict C17 warnings as errors (`-Werror`).
  - **Correctness & Durability:** `0` MUST failures in `kit/conformance.py` (`10/10` SHOULD passing today), `C12` slow-client survivability, `C18` `SIGKILL` sink durability, exact IEEE-754 `fp64` parity with `kit/reference.py` (no quantization/pruning per Phase 2 §7.4).
  - **Repo Hygiene:** Keep repo `<= 1 GiB`, strict LF (`\n`) line endings on all source/script/doc files (checked by `run_tests.sh`), do not modify root `REPORT.md` until final submission writeup.

---

## 2. Current Repository Architecture

- **Core C17 Server (`src/`, `include/`):**
  - `src/main.c` — CLI/env config, CPU affinity discovery, arena init/shutdown, signal handling.
  - `src/alloc.c` / `include/alloc.h` — Pre-allocated 64B-aligned arena (`SERVER_MEM_MB`) + 12-class (`32 B`–`64 KiB`) lock-free per-thread slab pool (`alloc_pool_*`) with ABA-free cross-thread remote-free drain and ASan redzone poisoning.
  - `src/transport.c` / `include/quic_sys.h` — Multi-worker `SO_REUSEPORT` UDP + `epoll` + `timerfd` + `recvmmsg`/`sendmmsg` event loop over `ngtcp2` (`v1.26.0`), `nghttp3` (`v1.19.0`), and `wolfSSL` (`v5.9.4-stable`), thread-local RFC 8439 ChaCha20 CSPRNG, `wolfSSL_SetAllocators` + `ngtcp2_mem` + `nghttp3_mem` wired to `alloc_pool_*`.
  - `src/protocol.c` — HTTP/3 `/v1/infer` JSON parser, manifest rule evaluator, response serializer.
  - `src/store.c` — Entity store mmap/pread lookup + cache.
  - `src/sink.c` — Durable append-only sink writer (`C17`/`C18`).
- **Build & Vendored Deps:**
  - `Dockerfile.build` — Offline static build (`gcc:14.2.0` digest-pinned, `wolfSSL` with `--enable-intelasm -DWOLFSSL_NO_GETPID -DWC_RNG_SEED_CB`, `nghttp3`, `ngtcp2`, `make release` with `-O3 -ffunction-sections -fdata-sections -Wl,--gc-sections`).
  - `vendor/quic-headers/` — Pre-generated `wolfssl/options.h` (SHA-256 `3a367b65492e47db3c5c81b25bc85248b11f0a58e14600f0a98e2e1c694ad560`), `ngtcp2/version.h`, `nghttp3/version.h` for offline `rulecheck`.
- **Hill-Climbing & Stage Tracking (`tests/hillclimb/`, `results/stages/`, `docs/`):**
  - `tests/hillclimb/run_hillclimb.sh` — Full PC-safe pipeline (`sanitize`, `fast`, `cold-io`, `full-gate`, `profile-only`) with optional `--stage-*` flags.
  - `tests/hillclimb/run_clean_sweep.sh` — Repeatable 1c/2c/4c `256`-connection zero-slow closed-loop sweep (`clean_{1,2,4}c.json`).
  - `tests/hillclimb/log_stage.py` — Upserts stage records into `results/stages/stage_metrics.{jsonl,csv}` and regenerates `docs/optimization-stages-log.md` with 4 Mermaid `xychart-beta` graphs.
  - `docs/scoring-strategy-report.md` — Deep scoring-matrix & trap analysis (session `e8e556b4-7530-499a-847a-f8ceaba4e18e`).
  - `docs/optimization-evaluation-and-roadmap.md` — Critical evaluation against S1 telemetry + `S0`–`S6` roadmap.
  - `docs/optimization-stages-log.md` — Auto-generated stage comparison tables, deltas, and graphs.

---

## 3. Completed Stages & Verified Telemetry

| Stage | Commit | 1c Fast / Clean RPS | 4c Fast / Clean RPS | 8c Proj RPS | 4c p50 / p99 (fast) | Syscalls/req | RNG/req | `mprotect` | Skew | Gates |
|---|---|---:|---:|---:|---|---:|---:|---:|---:|---|
| `S0-nginx` | `3ace454` | `195.9` / — | `516.4` / — | — | `147.46` / `1,556.48 ms` | — | — | — | — | ref |
| `S1-c17-base` | `9cd74cb` | `4,507.1` / `3,924.0` | `12,765.0` / `14,936.3` | `33,740.8` | `8.96` / `25.09 ms` | `0.9847` | `0.4512` | `728` | `170.0x` | PASS (`10/10`) |
| `S2-rng-arena-asm` | `94f2fc4` | `4,144.0` / `4,103.3` | `11,213.5` / `14,182.8` | `32,826.4` | `8.58` / `38.91 ms` | `0.4007` | `0.0000` | `0` | `162.0x` | PASS (`10/10`) |

### Hard-Won Root Causes & Workstation Gotchas (Do Not Re-Hit)
1. **`wolfSSL_Init()` overwrites `wc_SetSeed_Cb`:** Always register `wc_SetSeed_Cb(tr_wolfssl_seed_cb)` *after* `wolfSSL_Init()`. Before fixing this, `getrandom()` still fired `4,758` times; after moving it post-init, `getrandom()` dropped to `0`.
2. **`USE_INTEL_SPEEDUP` was already enabled in `S1`:** Adding `--enable-intelasm` confirmed full ASM dispatch (`-DUSE_INTEL_SPEEDUP`), while `-DWOLFSSL_NO_GETPID` cut `getpid` from `6,293 -> 0` and our R3 slab allocator cut `mprotect` from `728 -> 0` and `futex` from `173 -> 3`.
3. **WSL2 `vm.mmap_rnd_bits=32` + Debian Bookworm `libasan8` crash:** Causes `AddressSanitizer:DEADLYSIGNAL` infinite loop before `main()`. Fixed in `tests/hillclimb/run_hillclimb.sh` by launching the local ASan conformance server with `--security-opt seccomp=unconfined --entrypoint setarch ... x86_64 -R` and bounding failure logs (`--tail 200`).
4. **Git Bash on Windows path mangling:** Always set `export MSYS_NO_PATHCONV=1` and `export MSYS2_ARG_CONV_EXCL="*"` in bash scripts calling `docker run`.
5. **PC Safety & Line Endings:** Cap Docker builds with `--cpu-quota=400000`, run only one heavy build/benchmark at a time, and keep all repo text files LF-only (`run_tests.sh` fails on any `\r`).
6. **`perf_event_open` blocked in WSL2:** `perf record`/`perf stat` are unavailable (`perf_unavailable=1`); use `strace`, `/proc`, cgroup v2 stats, and `make release-gprof` (`gprof`) for userspace CPU hotspot profiling.

---

## 4. Immediate Next Steps (Stage 3 Onward)

1. **Profile 1-Core Userspace CPU (`make release-gprof`):** Currently `clean_1c = 4,103.3 RPS` (`~244 us/req` on 1 core), while syscalls are only `0.40/req` (~`35 us/req`). Run a 10-second `gprof` pass inside `hillclimb-lab:local` to identify the exact top userspace functions before writing Stage 3 code.
2. **Stage 3 (`S3-udp-skew-batch`):**
   - Eliminate `WORKER_CPU_SKEW = 162x–170x` (caused by `SO_REUSEPORT` 4-tuple hashing over `loadgen`'s `connections / 16` UDP endpoints) via deterministic QUIC CID routing / shared dispatch or balanced socket strategy.
   - Tune QUIC `initial_rtt` (currently `50 ms` in `src/transport.c`), add UDP GSO (`UDP_SEGMENT` with `ENOPROTOOPT` fallback), and optimize `recvmmsg`/`sendmmsg` batching.
3. **Stage 4 (`S4-sink-store-io`):**
   - Cut `write()` (`0.182/req`, `21.65%` of remaining syscall time) via grouped/batched durable sink commits in `src/sink.c` while keeping `C17` and `C18 SIGKILL` green.
   - Optimize `src/store.c` hot-entity caching + guarded `O_DIRECT` / prefetch (`pread64 = 0.052/req`) and verify `cold-io`.
4. **Stage 5 (`S5-proto-infer-simd`):**
   - Replace `strtod()` and two `snprintf("%.17g")` calls in `src/protocol.c` with fast exact float parser/serializer; optimize manifest/rule evaluation with exact `fp64` parity.
5. **Stage 6 (`S6-pgo-lto-polish`):**
   - PGO + LTO build, binary polish, and full `full-gate` + `cold-io` qualification.
