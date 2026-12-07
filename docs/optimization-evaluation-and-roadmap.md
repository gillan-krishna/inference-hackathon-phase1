# Scoring Matrix Evaluation & Staged Optimization Roadmap

This document evaluates the research in `docs/scoring-strategy-report.md` against our **Stage 1 (`S1-c17-base`, commit `9cd74cb`)** C17 HTTP/3 server (`ngtcp2` + `nghttp3` + `wolfSSL`) and empirical telemetry from `results/hillclimb/runs/20261207T122913Z-212-fast/`, and defines our ordered optimization roadmap (`S0`–`S6`).

---

## 1. Scoring-Matrix Priority Assessment

### Competition Matrix Reality (Phase 1 vs. Phase 2)
- **Phase 1 (70 pts) is throughput & latency dominated (`B2` / `B3` / `B4` normalized vs. competitors, plus `B1` vs. nginx baseline),** while maintaining strict correctness (`conformance` 0 MUST fails, SHOULD pass rate, bounded error rate) and survivability (`C12` slow client, `C18` `SIGKILL` sink durability, 512 MiB / bounded RSS under `cold-io`).
- **Two key structural drivers from telemetry:**
  1. **Closed-loop `256 / latency` coupling:** At 256 concurrent closed-loop connections (`clean` sweep), cutting tail/median latency raises RPS proportionally, so UDP/QUIC handshake + RTT + framing + crypto latency fixes lift **both** `B2` (RPS) and `B3`/`B4` (`p50`/`p99`) simultaneously.
  2. **Deterministic ~40–43% score floor (`A1`–`A4`, `B1`, conformance, durability):** Already secured by `S1-c17-base` (`0` MUST failures, `10/10` SHOULD pass, `23.01x–24.72x` throughput and `11.36x–65.58x` latency improvements over stock `nginx`, `0` sanitizer/analyzer issues).

### Stage 1 (`S1-c17-base`) Empirical Baseline (`20261207T122913Z-212-fast`, commit `9cd74cb`)
- **Per-core throughput & latency (`fast` mode):**
  - `1c`: `4,507.1 RPS` (`p50 = 27.39 ms`, `p99 = 64.51 ms`)
  - `2c`: `7,874.5 RPS` (`p50 = 14.59 ms`, `p99 = 41.47 ms`)
  - `4c`: `12,765.0 RPS` (`p50 = 8.96 ms`, `p99 = 25.09 ms`)
  - Phase 1 composite score vs. nginx: **`24.68367`**
- **Zero-slow closed-loop (`clean`, `--connections 256 --slow 0`):**
  - `1c`: `3,924.0 RPS` | `2c`: `8,435.2 RPS` (`4,217.6 RPS/core`, projecting `33.7k` at 8c) | `4c` (2c loadgen): `14,936.3 RPS` (`p50 = 14.98 ms`, `p99 = 41.47 ms`)
- **Primary Bottlenecks Identified by `hillclimb-profiler` (`fbd85d5b`):**
  1. **`WORKER_CPU_SKEW = 170.0`:** One/subset of workers handles nearly all load due to `loadgen` `n_endpoints = connections / 16` 4-tuple hashing & UDP socket distribution.
  2. **`getpid + getrandom = 45.8%` of syscalls (`0.4512` RNG syscalls/req = `(6293 + 4716) / 24402`):** wolfSSL DRBG/reseed + non-cached PRNG syscalls firing per request/connection.
  3. **`write() = 34.1%` of syscall time (`0.2034` `write/req`):** Synchronous sink/WAL or log/pipe writes inside the request critical path.
  4. **`728 mprotect` calls:** Repeated stack/heap guard or TLS buffer page-protection churn.
  5. **`5.37% pread64` cache misses (`2,297.26` physical read bytes/req):** Entity lookup misses hitting disk even on the working set.
  6. **Missing wolfSSL ASM/fast crypto & libc `strtod`/`snprintf` formatting:** `dependencies/wolfssl/configure.ac` shows `--enable-intelasm` (`-DUSE_INTEL_SPEEDUP`) was NOT enabled in `Dockerfile.build`/`tests/hillclimb/Dockerfile.lab`; `src/protocol.c` falls back to `strtod()` in `eval_json_number` and calls two `snprintf("%.17g")` calls per response in `format_infer_ok_json`; `src/transport.c` uses `initial_rtt = 50u * NGTCP2_MILLISECONDS` and `NULL` custom allocator in `ngtcp2_conn_server_new`.

---

## 2. Critical Evaluation Matrix (`docs/scoring-strategy-report.md` vs. Stage 1 Telemetry & Codebase)

| Research Proposal (`scoring-strategy-report.md`) | Telemetry / Codebase Evidence (`S1-c17-base`) | Verdict | Target Stage | Notes & Constraints |
|---|---|---|---|---|
| **Worker CPU load balancing (`SO_REUSEPORT` skew / eBPF / connection-ID or packet steering)** | `worker_cpu_skew_ratio = 170.0`; `loadgen` uses `n_endpoints = connections/16` (16 4-tuples -> severe RSS/hash skew across workers) | **CRITICAL / ADOPT** | **S3** | Must solve without breaking UDP connected-socket semantics or single-node 4-tuple pinning; evaluate QUIC CID-aware steering or shared/rebalanced UDP rx dispatch |
| **Eliminate `getpid` / `getrandom` syscalls in TLS/QUIC path** | `(6293 + 4716)/24402 = 0.4512` RNG syscalls/req (**45.8%** of total syscalls) | **ADOPT IMMEDIATELY** | **S2** | Seed per-worker PRNG once at startup / thread-local DRBG / `RDRAND` or `ngtcp2` stateless reset & CID generation without syscall per op |
| **Enable wolfSSL `--enable-intelasm` (`-DUSE_INTEL_SPEEDUP`) & fast crypto (`AES-NI`/`AVX2`/SP ASM)** | Checked `Dockerfile.build` & `dependencies/wolfssl/configure.ac`: `--enable-intelasm` was omitted in Stage 1 | **ADOPT IMMEDIATELY** | **S2** | Keep `-mno-avx512*` / baseline ISA safe for Rosetta 2 / unknown host CPUs (`caught trap`: SIMD `SIGILL`); benchmark AES-GCM + X25519 gains |
| **Custom arena / slab allocator for `ngtcp2`, `nghttp3`, and `wolfSSL` (`NULL` allocator today + `728 mprotect`)** | `src/transport.c` passes `NULL` to `ngtcp2_conn_server_new`; telemetry shows `728 mprotect` calls; strict **R3** requires allocations via `src/alloc.c` | **ADOPT IMMEDIATELY** | **S2** | Route `ngtcp2_mem`, `nghttp3_mem`, and wolfSSL XMALLOC hooks through R3-compliant `src/alloc.c` slab/arena pools to cut `malloc`/`mprotect` |
| **Batching / deferring `write()` off the hot loop (`io_uring` / grouped WAL commit / ring buffer)** | `write_per_req = 0.2034` (**34.1%** of syscall time); `C18` `SIGKILL` sink durability must still hold | **ADOPT (HIGH IMPACT)** | **S4** | Preserve `C18` zero-loss durability under `SIGKILL` (group commit / mmap ring / async flush + durability fence before ACK where required) |
| **Replace `strtod()` + `snprintf("%.17g")` with fast table-driven float parser & Ryu/Dragonbox/fast serializer** | `src/protocol.c`: `eval_json_number` calls `strtod()` and `format_infer_ok_json` runs two `snprintf("%.17g")` per inference OK response | **ADOPT (HIGH IMPACT)** | **S5** | Must match exact JSON numeric round-trip & `reference.py` error precedence (`400` before `404`, manifest rule order `0..R-1`) |
| **QUIC transport tuning (`initial_rtt`, `sendmmsg`/`recvmmsg`/GSO/GRO, `UDP_SEGMENT`)** | `src/transport.c` hardcodes `initial_rtt = 50ms`; `0.9847` syscalls/req at 4c leaves large headroom via `recvmmsg` + UDP GSO | **ADOPT** | **S3** | Lower `initial_rtt` for LAN/loopback, batch rx/tx with `recvmmsg`/`sendmmsg` + GSO, ensure gVisor/Kata fallback if `UDP_SEGMENT` `ENOPROTOOPT` |
| **`io_uring` (`DEFER_TASKRUN` / NAPI) & `SO_BUSY_POLL`** | Kernel/sandbox compatibility trap identified in report (`gVisor` / Kata / container seccomp) | **DEFER / GUARDED** | **S3/S4** | Probe `io_uring_setup` at startup with clean fallback to `epoll` + `recvmmsg`/`sendmmsg`; never depend solely on `io_uring` |
| **Zero-copy `pread64` / `O_DIRECT` + in-memory cache / eviction tuning (`cold-io`)** | `pread64_per_req = 0.0537` (`2,297.26` B/req physical read); report warns `O_DIRECT` `EINVAL` trap & `alloc.c` lazy `mmap` | **ADOPT WITH FALLBACK** | **S4** | Tune `src/store.c` hot-entity cache + alignment-safe `pread` + `O_DIRECT` fallback so both `fast` (hot) and `cold-io` (1 GiB cgroup) excel |
| **Tree ensemble vectorization / compiled tree evaluation (`QuickScorer` / flat array)** | Manifest rule/tree hot path runs per request alongside JSON parsing | **ADOPT** | **S5** | Strictly **NO quantization or pruning** (Phase 2 §7.4 ban); exact IEEE-754 float64 parity against `reference.py` |
| **Compiler / Linker PGO + LTO (`-flto`, `-fprofile-generate`/`-fprofile-use`)** | Currently Stage 1 uses `-O3 -Wl,--gc-sections` without LTO or PGO | **ADOPT LAST** | **S6** | Apply after hot paths stabilize in S2–S5; verify strict C17 flags & reproducible Docker build |

---

## 3. Ordered Staged Optimization Roadmap (`S0`–`S6`)

Every stage must pass `rulecheck` (R3/R9), `-fanalyzer`, `ASan/UBSan`, `conformance.py` (`0` MUST fails), and log telemetry via `tests/hillclimb/log_stage.py` so every code change maps directly to measurable throughput/latency/syscall deltas.

| Stage ID | Slug | Primary Target / Modifications | Key Expected Telemetry Moves | Dependencies / Gates |
|---|---|---|---|---|
| **S0** | `S0-nginx` | Stock `nginx` HTTP/3 baseline (`starter-baseline-nginx:h3`) across 1c/2c/4c | Reference floor (`195.9 / 327.8 / 516.4` RPS) | Baseline gate |
| **S1** | `S1-c17-base` | Initial C17 server (`ngtcp2` + `nghttp3` + `wolfSSL`, `9cd74cb`), `-O3` + `--gc-sections` | `4.5k / 7.9k / 12.8k` RPS (`fast`), `14.9k` RPS (`clean` 4c); exposes RNG/write/skew bottlenecks | **Done** (`24.68x` composite vs S0) |
| **S2** | `S2-rng-arena-asm` | Eliminate `getpid`/`getrandom` hot-path syscalls; enable wolfSSL `--enable-intelasm`; wire `src/alloc.c` arena/slab into `ngtcp2`/`nghttp3`/`wolfSSL` to slash `mprotect`/malloc | `rng_syscalls_per_req` ~`0.45 -> ~0.00`, `mprotect` `728 -> <20`, `2–3x` crypto speedup | Must stay ISA-safe (`no-avx512` trap check) + R3 clean |
| **S3** | `S3-udp-skew-batch` | Fix `WORKER_CPU_SKEW = 170.0` (QUIC CID routing / multi-socket rebalance); `recvmmsg`/`sendmmsg` + GSO; tune `initial_rtt` (`50ms -> <=2ms` + backoff) | `worker_cpu_skew_ratio` `170.0 -> <1.5`, linear scaling toward 4c/8c, lower `p50`/`p99` | Must handle `ENOPROTOOPT` / container fallback cleanly |
| **S4** | `S4-sink-store-io` | Group-commit / batched `write()` in `src/sink.c`; hot-cache + prefetch + guarded `O_DIRECT` / page-aligned I/O in `src/store.c`; probe `io_uring` w/ `epoll` fallback | `write_per_req` `0.203 -> <0.02`, `pread64_per_req` reduced, `cold-io` + `C18 SIGKILL` green | `full-gate` (`C12`, `C18`, `cold-io`) mandatory |
| **S5** | `S5-proto-infer-simd` | Replace `strtod` & `snprintf("%.17g")` in `src/protocol.c` with fast exact parser/formatter; cache/flatten tree inference (`QuickScorer`-style, exact `fp64`) | Cut per-request CPU userspace time, tighter `p99` | Zero numeric drift vs `reference.py`; no quantization (§7.4) |
| **S6** | `S6-pgo-lto-polish` | Full PGO (`-fprofile-generate` / `-fprofile-use`) + Thin/Full LTO, binary size trim, final `full-gate` + 8-core projection validation | Peak 8c RPS toward >= `63k+` target & low tail latency | Final freeze check (`run_tests.sh`, `rulecheck`) |
