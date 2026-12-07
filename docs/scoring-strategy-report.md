# Hackathon Scoring Strategy, Technical Playbook & Architecture Audit

> [!IMPORTANT]
> **Scope & Repository Hygiene:** This report synthesizes the complete scoring decomposition for Phase 1 (70 pts) and Phase 2 (100 pts), online systems/ML-compiler research (updated through 2025–2026), a critical audit against the current starter codebase, and asymmetric architectural breakthroughs. It is stored under `docs/` as an internal engineering reference so your competition deliverables ([REPORT.md](../REPORT.md), [DESIGN.md](../DESIGN.md), [RESULTS.md](../RESULTS.md)) stay clean and strictly benchmark-backed.

---

## 1. Executive Summary & Split Scoring Matrices

To smash the points structure rather than merely clear the baseline bar, every engineering hour must be allocated according to the **actual scoring formulas**, **hard gates**, and **hardware/harness physics**.

### 1.1 Phase 1 Matrix — 70 Points + 6 Hard Gates ([phase-1-http-server.md](../phase-1-http-server.md#L449-L479))

| Part | Sub-Component | Max Pts | % Share | Exact Scoring Formula / Rubric | Current Status & Primary Bottleneck |
|---|---|---:|---:|---|---|
| **Gates** | `rulecheck` (R3/R9), MUST C1–C18, ≥1.20× nginx on Tput/p50/p99 at **1, 2 & 4 cores**, git access/tag, AI disclosure, offline rebuild | Pass/Fail | Gate | Failing any gate = **0 points & disqualification from Phase 2** | C17 stack exists; needs cold-I/O elimination, conformance & `p1score` validation |
| **A** | **Conformance (S1–S10)** | **10** | 14.3% | 1 point per SHOULD check in [conformance.py](../kit/conformance.py#L499-L508) | Deterministic **10/10** target |
| **B1** | **Throughput** (1, 2, 4 cores avg) | **18** | 25.7% | 45% of 40. **Machine-normalized**: `(yours / nginx)` ÷ best team's ratio | Bottlenecked by synchronous `pread()` in [store.c](../src/store.c#L340) & QUIC core skew |
| **B2** | **Capacity** (1, 2, 4 cores avg) | **10** | 14.3% | 25% of 40. **Raw linear**: `yours / best` (50–150 ms think time; p99 ≤ 100/75/50 ms) | Governed by per-connection RAM, timer scaling, & TLS handshake speed |
| **B3** | **p99 Latency** (1, 2, 4 cores avg) | **8** | 11.4% | 20% of 40. **Raw inverse**: `best / yours` | Destroyed by cold store reads, page-cache reclaim, & VM/NAT jitter |
| **B4** | **p50 Latency** (1, 2, 4 cores avg) | **4** | 5.7% | 10% of 40. **Raw inverse**: `best / yours` | Dominated by QUIC AEAD, syscalls, & 64 KiB body buffering |
| **C** | **AI & Tool Usage** | **20** | 28.6% | Discrete cliff: **20 / 12 / 4** (traceable commits + unedited transcripts + measure-then-optimize) | **8-point cliff** if any commits lack matching transcripts or measurements |

### 1.2 Phase 2 Matrix — 100 Points + 9 Hard Gates ([phase-2-inference-engine.md](../phase-2-inference-engine.md#L368-L394))

| Part | Sub-Component | Max Pts | % Share | Exact Scoring Formula / Rubric | Target Physics (`c7i.metal-24xl`, 48C/96T, 4 GiB) |
|---|---|---:|---:|---|---|
| **A** | **Conformance (SHOULD)** | **5** | 5.0% | Shared HTTP/3 SHOULD suite + model accuracy (`≤0.1%` error rate gate) | Deterministic **5/5** |
| **B1** | **Throughput** | **36** | 36.0% | 60% of 60. Linear `yours / best` (20-min window, 256 closed-loop conns) | **256 conns ÷ 48 cores = 5.3 conns/core!** Latency directly caps throughput |
| **B2** | **p99 Latency** | **15** | 15.0% | 25% of 60. Inverse `best / yours` | Dominated by multi-thousand-tree tail models & sandbox/NUMA jitter |
| **B3** | **p50 Latency** | **9** | 9.0% | 15% of 60. Inverse `best / yours` | Dominated by Batch=1 GBDT evaluation, JSON parse/format, & QUIC AEAD |
| **C** | **Design Note (`DESIGN.md`)** | **15** | 15.0% | Max 2 pages: architecture, tradeoffs, measured deltas, limitations | Quantitative before/after ablations win full marks |
| **D** | **Dev Process & `RESULTS.md`** | **10** | 10.0% | Measure-then-optimize git history + reproducible raw `results/` outputs | Every perf commit linked to raw harness JSON |
| **E** | **Code Quality & Repro** | **5** | 5.0% | Clean hot path, pinned vendoring, first-try offline `Dockerfile.build` | Enforced via CI + `rulecheck` + modular C17 |
| **F** | **AI Usage Disclosure** | **5** | 5.0% | Complete & traceable `AI_USAGE.md` + `transcripts/` (regardless of AI volume) | Automated via [sync_ai_usage.py](../tests/sync_ai_usage.py) + trailers |

*(Plus carry-over: Phase 1 Component B's 40-point performance score is the **#1 tie-breaker** on the Phase 2 leaderboard.)*

---

### 1.3 Four Hidden Structural Asymmetries in the Scoring Math

1. **Phase 1 Raw vs. Machine-Normalized Split (22 Raw Points + Phase 2 Tie-Breaker):**
   Read [phase-1-http-server.md §8.4](../phase-1-http-server.md#L454) carefully: **only B1 (Throughput, 18 pts)** is divided by nginx on your machine. **B2 (Capacity, 10 pts), B3 (p99, 8 pts), and B4 (p50, 4 pts)** are scored on **raw measured numbers** (`yours / best` and `best / yours`). Running `p1score official` inside Windows Docker Desktop (WSL2 VM) adds Hyper-V/virtio-net + VHDX overhead (~200–800 µs/req) to every raw latency measurement. Running the official session on **native bare-metal Linux** (explicitly allowed in [§8.2](../phase-1-http-server.md#L369)) eliminates VM/NAT tax on 22 raw points.

2. **Closed-Loop Coupling (`Throughput = 256 / Mean Latency`):**
   In [loadgen/src/main.rs](../kit/loadgen/src/main.rs#L529-L561), all 256 closed-loop connections send one request at a time and wait for the response before sending the next. By Little's Law, cutting tail stalls and mean latency simultaneously drives **B1, B2, B3, and B4** up together.

3. **40%–43% Non-Benchmark Deterministic Floor:**
   Non-performance components represent **30/70 (42.9%) in Phase 1** (A + C) and **40/100 (40.0%) in Phase 2** (A + C + D + E + F). Treating transcripts, git trailers, conformance, and ablation tables as first-class engineering locks in ~40% of total points before performance comparisons begin.

4. **Phase 2 `host_requests` Manifest ([phase-2-inference-engine.md §8.2](../phase-2-inference-engine.md#L259-L267)):**
   EvalAI explicitly exposes a `host_requests` JSON field for requesting safe host OS/kernel settings (*"The organisers do not advise on what to request... A request that is refused does not fail your submission"*). Requesting safe, isolation-preserving sysctls, THP `madvise`, NIC offloads, and `performance` CPU governor is pure zero-downside upside.

---

## 2. Critical Audit: 7 Traps & Flaws Caught in Initial Plan

Auditing the first-pass strategy against the actual starter kit code and 2025–2026 platform realities uncovered **7 high-severity traps** that would silently cap scores or fail gates if left unaddressed:

> [!WARNING]
> **Trap #1 — `SO_REUSEPORT` Alone Leaves 67%–83% of Phase 2 Bare Metal IDLE (`loadgen` Discovery):**
> In [kit/loadgen/src/main.rs#L880-L881](../kit/loadgen/src/main.rs#L880-L881), `loadgen` opens `let n_endpoints = (cfg.connections / 16).max(1);` — meaning **only 16 UDP client sockets** carry all 256 connections! Because Linux `SO_REUSEPORT` hashes the UDP 4-tuple, **at most 16 of 48 physical cores (96 vCPUs)** on `c7i.metal-24xl` can ever receive packets under naive `SO_REUSEPORT`, leaving 67%–83% of the machine idle. Even on 4 cores in Phase 1, 16 flows cause 2×–4× load skew across cores.

| # | Trap / Flaw Identified | Evidence / Source | Required Fix |
|---|---|---|---|
| **2** | **`O_DIRECT` fails (`EINVAL`) on virtualized mounts + 1-core contention + `alloc.c` 512 MiB cap** | `overlay2`, `tmpfs`, and macOS `virtiofs` / WSL2 mounts reject `O_DIRECT` (`EINVAL`); [alloc.c#L10-L59](../src/alloc.c#L10-L59) uses `calloc(1, 512 MiB)` which pre-faults 512 MiB and caps RAM below 4 GiB | Probe `O_DIRECT`; on `EINVAL`, fall back to `O_RDONLY` + `posix_fadvise(POSIX_FADV_DONTNEED)` per 4 MiB chunk. Switch `alloc_init` to lazy `mmap(MAP_ANONYMOUS)` sized from `/sys/fs/cgroup/memory.max`. Drive background reduction inside Worker 0's loop so 1-core runs don't contend |
| **3** | **Hard-wiring `io_uring` or JIT `PROT_EXEC` fails if Phase 2 uses gVisor** | [phase-2-inference-engine.md §8.2](../phase-2-inference-engine.md#L252) specifies *"Kata/Firecracker or gVisor"*. 2025–2026 gVisor restricts raw `io_uring` and W^X `PROT_EXEC` under Systrap. Also, Linux 6.x `IORING_SETUP_DEFER_TASKRUN` requires `IORING_SETUP_SINGLE_ISSUER` or returns `-EINVAL` | Probe `io_uring` (`SINGLE_ISSUER \| COOP_TASKRUN \| DEFER_TASKRUN`), `UDP_SEGMENT`, and `mprotect(PROT_EXEC)` at startup with automatic fallbacks (`epoll` + `recvmmsg`/`sendmmsg`, data-driven AVX-512 Forest Packing) |
| **4** | **Static `-mavx2` / `-mavx512f` flags `SIGILL`-crash on Rosetta 2 / older laptops** | Phase 1 runs on x86-64 Docker & Apple Silicon Rosetta 2 ([§8.2](../phase-1-http-server.md#L384)); Rosetta 2 lacks AVX2/AVX-512. Conversely, [Dockerfile.build#L25](../Dockerfile.build#L25) currently compiles only SSE2 and omits `--enable-intelasm` in `wolfSSL` | Use runtime CPUID dispatch (`__attribute__((target_clones(...)))` / startup function pointers) across SSE2 → AVX2 → AVX-512 |
| **5** | **Two gate-failing bugs in naive streaming JSON parsing** | [kit/reference.py#L126-L156](../kit/reference.py#L126-L156) checks `400 malformed JSON` & `400 invalid feature value` (`NaN`/`Inf`/bool/array/obj) **before** `404 model/entity not found`. [reference.py#L207-L217](../kit/reference.py#L207-L217) uses last-key-wins on duplicate keys and writes sinks in **manifest rule order `0..R-1`** | Even after detecting `404` on Packet 1, finish full syntax/type validation across remaining `DATA` frames. Record `matched_val[rule_idx]` on duplicate keys and emit sink lines in rule order `0..R-1` at `}` |
| **6** | **2025 pruning / quantization papers violate Phase 2 §7.4** | Papers like *InTreeger* (2025 integer quantization) and AAAI 2025 *Free Lunch in the Forest* (pruning) are **explicitly banned** by [§7.4](../phase-2-inference-engine.md#L228) | Restrict transformations strictly to **lossless** equivalences (exact IEEE-754 float-to-sortable-int32 bijection, layout packing, algebraic bitmasks) |
| **7** | **Strict `rulecheck` C17 compiler constraints** | [tools/rulecheck/README.md#L81](../tools/rulecheck/README.md#L81) enforces `-std=c17 -Wpedantic -Werror -Wcast-align=strict -Wdouble-promotion -Wstack-usage=262144` | Avoid unaligned pointer casts (`memcpy` instead), avoid `void*`-to-fn-ptr casts, avoid implicit `float`→`double` promotions, and keep stack frames well under 256 KiB |

---

## 3. Part-by-Part Maximization Playbook

### 3.1 Phase 1 — Conformance A (10 pts) & AI/Process C (20 pts)
- **Component A (10/10):** Gate every commit in CI/dev with [conformance.py](../kit/conformance.py#L499-L508) covering S1 (1,024 idle conns), S2 (40-frame split body), S3 (1 MB clean reject + reusable conn), S4 (404/4xx reusable), S5 (`text/plain` → 400), S6 (`content-length` + `content-type`), S7 (number edge cases: `-0`, `1E+2`, `>2^31`, `0.000001`), S8 (UTF-8 byte length + byte-identical escaped `request_id`), S9 (Version Negotiation listing `0x00000001`), and S10 (GREASE frames ignored).
- **Component C (20/20):** Every commit must trace directly to an unedited native transcript in `transcripts/` (with `AI-Assisted:` and `AI-Session:` git trailers) or small manual commits. Run [sync_ai_usage.py](../tests/sync_ai_usage.py) after every sprint, keep all subagent `transcript_full.jsonl` logs reconciled, and store raw before/after harness JSON under `results/` for every optimization so [REPORT.md](../REPORT.md) (<1,000 words, 1 page) proves every delta empirically.

### 3.2 Phase 1 — Performance B1/B3/B4: Throughput (18), p99 (8), p50 (4)
- **Networking (`io_uring` 6.10+ & Offloads):**
  - Probe and enable `IORING_SETUP_SINGLE_ISSUER | IORING_SETUP_COOP_TASKRUN | IORING_SETUP_DEFER_TASKRUN` + `IORING_OP_RECVMSG_MULTISHOT` (`IOSQE_BUFFER_SELECT`) + `IORING_REGISTER_NAPI` (user-space NAPI busy-poll) + `IORING_RECVSEND_BUNDLE`, plus **UDP GSO (`UDP_SEGMENT`)** and **UDP GRO (`UDP_GRO`)** (5×–8× syscall reduction). Automatic fallback to `epoll` + `recvmmsg`/`sendmmsg` when sandboxed.
- **QUIC & TLS 1.3 Crypto Tuning:**
  - Set `initial_max_stream_data_bidi_remote ≥ 262144` and `initial_max_data ≥ 4194304` so 64 KiB payloads never block on `MAX_STREAM_DATA`. Set `max_ack_delay = 0–1 ms`, disable QPACK dynamic table (`max_dtable_capacity = 0`) to save RAM and encoder frames, and avoid artificial pacing stalls on single-packet responses.
  - **Crypto Library Upgrade:** Replace generic `wolfSSL` with **`AWS-LC`** (`dependencies/aws-lc` + `ngtcp2 --with-boringssl`) or enable `--enable-intelasm --enable-avx2 --enable-sp-asm` if retaining `wolfSSL`. 2024–2026 benchmarks show `AWS-LC` leads on TLS 1.3 ECDSA P-256 handshakes and Sapphire Rapids **512-bit VAES + VPCLMULQDQ** `TLS_AES_128_GCM_SHA256` (`<0.5–1.0` cycles/byte) with automatic runtime CPUID dispatch.
- **Parsing & Float Serialization:**
  - **Parsing:** Runtime-dispatched AVX2/AVX-512 structural JSON tokenizer + **Eisel-Lemire (`fast_float`)** number parser (`>1 GB/s`, 4×–10× faster than `strtod`).
  - **Formatting (`double` → JSON):** Replace `snprintf` (~150–300 ns/float) with a clean C17 port of **Victor Zverovich's `Żmij` (Dec 2025)** (68% faster than Dragonbox, ~12–20 ns/double) or `yyjson`'s single-multiply `yy_double`.

### 3.3 Phase 1 — Capacity B2 (10 pts) & S1 (1,024+ Idle Connections)
- **Embedded $O(1)$ Hashed Timing Wheel:** Place `prev`/`next` wheel pointers directly inside `tr_conn_slot_t` (0 allocations, $O(1)$ idle-timer resets, zero heap churn across 10k–32k connections).
- **Lean Per-Connection Footprint:** Because 99% of capacity users are sleeping during their 50–150 ms think time, allocate request state only for *active* streams (shrinking idle QUIC/HTTP3 connection state to ~4–8 KB = ~128–256 MB for 32,768 users).
- **Fast Handshake Scaling:** ECDSA P-256 assembly signing (`AWS-LC` / `wolfSSL --enable-sp-asm`) keeps capacity doubling (`10 → 20 → ... → 16,384`) under the 100/75/50 ms p99 SLO.

### 3.4 Phase 2 — GBDT Inference B1/B2/B3 (60 pts) & Non-Benchmark C–F (35 pts)
- **Why Hummingbird & Naive Traversal Fail at Batch=1:** Pointer-chasing tree walks suffer 10–20 cycle branch mispredictions; Microsoft Hummingbird (GEMM) loses at Batch=1 on CPU due to low arithmetic intensity.
- **Winning Evaluators on `c7i.metal-24xl` (Sapphire Rapids):**
  - **QuickScorer / RapidScorer:** Converts branchy traversal into branchless bit-vector intersection (`AND` + `tzcnt`), achieving **2×–40×** speedups on shallow/medium ensembles.
  - **Inter-Tree Forest Packing (BLOCKSET/PACSET) + TreeBeard Prefetching:** Vectorize **16 independent trees simultaneously** per 512-bit AVX-512 ZMM register using `k0–k7` mask registers (branchless index updates) + `prefetcht0` two levels ahead.
  - **Component C (`DESIGN.md`, 15 pts):** 2-page quantitative story with an ablation table showing exact latency/throughput deltas per optimization, memory budget math inside 4 GiB, and limitations.
  - **Components D/E/F (20 pts):** Strict measure → change → measure git cadence (`RESULTS.md` + `results/`), clean `-Werror` C17 + offline `Dockerfile.build`, and complete `AI_USAGE.md` + `transcripts/`.

---

## 4. Nine Asymmetric Breakthroughs to Smash the Points Structure

```mermaid
flowchart LR
    RX["UDP Socket (SO_REUSEPORT + GRO/io_uring)"] --> VN{"Version != v1?"}
    VN -->|Yes| S9["32B Version Negotiation (S9, <100ns)"]
    VN -->|No| DCID["Steer by DCID Byte 0 (Lock-Free SPSC Ring)"]
    DCID --> W["Pinned Worker Core (1..N)"]
    W --> P1["Packet 1: Route + Entity Hash + Prefetch"]
    W --> P2["Packets 2..K: Fused SIMD JSON + QuickScorer Bitmasks"]
    P1 --> ENT["80MB RAM Table (O_DIRECT/fadvise Background Scan)"]
    P2 --> SINK["io_uring Linked-SQE Sink Write -> UDP Send"]
    ENT --> FMT["Zmij / yy_double Serializer -> HTTP/3 TX"]
    SINK --> FMT
```

1. **User-Space DCID Worker Router (Fixes `loadgen` 16-Socket Bottleneck):**
   Encode `worker_id = next_conn++ % num_workers` in byte 0 of server SCIDs. When packets land on the ≤16 active `SO_REUSEPORT` sockets, steer them via a cache-line-aligned lock-free SPSC ring to the owning worker core and reply from that core's `:8443` socket. Unlocks **all 48 physical / 96 logical cores** in Phase 2 and eliminates 4-core skew in Phase 1.

2. **Adaptive Zero-Page-Cache Background Pre-Reduction (`8 GiB → 80 MB`, Phase 1):**
   The only runtime query on `entities.store` is a record's 8-byte `double` sum. At startup (<50 ms), load the index (with `O_DIRECT` → fallback `POSIX_FADV_DONTNEED`) and report `/healthz` ready. Then run a paced, double-buffered sequential scan inside Worker 0 (AVX2/AVX-512 `f32[n] → double`), overwriting `record_offset` in-place with `double score` (**80 MB total for 5M entities**). By the time the 15 s warm-up finishes, **100% of lookups hit RAM in ~50 ns with zero disk I/O and zero page-cache thrashing** (any cold miss during early warm-up issues a non-blocking async read).

3. **Fused Streaming QUIC-`DATA`-Frame JSON Parser (Zero 64 KiB Body Buffer):**
   Run a ~192-byte streaming SIMD JSON state machine directly inside `nghttp3`'s `recv_data` callback while each 1.2 KB QUIC packet is hot in L1D. Packet 1 extracts routing keys and prefetches the entity; Packets 2–50 stream numbers via Eisel-Lemire, count UTF-8 byte lengths branchlessly, and filter sink rules via a 64-bit Bloom filter. Eliminates per-stream 64 KiB buffers (massive win for Capacity B2 and 64 slow clients C12).

4. **`io_uring` Linked-SQE Event-Loop Sink Group Commit (Phase 1 C17/C18):**
   Accumulate sink lines across all requests completed in one RX burst into `sink_buf[0..3]`, then chain `IORING_OP_WRITE(sink_fd)` → `IORING_OP_SENDMSG(udp_fd)` via `IOSQE_IO_LINK` (or `sync write()` before `sendmmsg` fallback). Guarantees **C17/C18 `SIGKILL` durability** with zero extra syscalls per request and zero batch-timer latency.

5. **Fused Streaming-JSON → QuickScorer Bitmask Intersection (Phase 2):**
   For ensembles with ≤64 leaves/tree, keep `uint64_t leaf_masks[num_trees]` (~8 KB for 1,000 trees) resident in L1D. As each `"feature": value` streams off a `DATA` frame, look up its MPH slot (ignoring unused features in ~1 cycle) and **`vpandq` (8 trees/instruction)** directly into `leaf_masks[]`. **90%+ of GBDT inference finishes before the final QUIC packet lands**, with zero intermediate `features[2000]` array.

6. **Opportunistic Zero-Wait Intra-Core Micro-Batching (`B = 2..8`, Phase 2):**
   Never add a batching timer—but whenever one RX burst completes 2–8 requests for the **same hot model** on the same worker, evaluate them in a single *TreeBeard*-style SIMD batch pass, amortizing tree node L2/L3 fetches across $K$ requests with zero queueing delay.

7. **Active-Feature Compaction + 2-Level Prefetch + Tree-Shard Fan-Out (Phase 2 p99):**
   While Sapphire Rapids (`GDS_NO`) has no Downfall mitigation penalty and minimal AVX-512 downclocking, `vgatherdps` still incurs 10–20+ cycle latency. Compacting each model's active features into an L1D buffer (~320 B), flattening the top 3 tree levels, issuing `prefetcht0` two levels ahead, and fanning heavy (>512-tree) tail requests across 4–8 sibling cores on the same L3/NUMA socket slashes p99 latency.

8. **NUMA-Replicated Read-Only Models + `MADV_HUGEPAGE` + Surgical `host_requests` (Phase 2):**
   Place one read-only copy of compiled models per NUMA socket on dual-socket `c7i.metal-24xl` (backed by `MADV_HUGEPAGE`), and submit an explicit `host_requests` list (`net.core.rmem_max`/`wmem_max=67108864`, `netdev_max_backlog=250000`, `busy_poll=50`, `busy_read=50`, `transparent_hugepage=madvise`, `performance` CPU governor, `intel_idle.max_cstate=1`, NIC GSO/GRO + core-aligned RSS).

9. **Pre-`ngtcp2` S9 Fast Path + Offline `-flto=auto` & Multi-Stage PGO in `Dockerfile.build`:**
   Intercept non-v1 QUIC Long Headers before `ngtcp2`/TLS (<100 ns S9 response), and run a brief offline synthetic workload inside [Dockerfile.build](../Dockerfile.build) under `-fprofile-generate` → `-fprofile-use -flto=auto` for an automatic 12%–25% cross-module speedup (`ngtcp2` ↔ `nghttp3` ↔ `src/*.c`).

---

## 5. Deep Online & Empirical Research Backlog

Before implementing the upgraded engines, fetch and verify these **6 specific upstream items**:

| # | Research Item | Why Exact Verification Matters | Exact Target to Fetch / Verify |
|---|---|---|---|
| **1** | **XGBoost 2.1–3.x & LightGBM 4.5+ Exact Split/Margin Math** | `<` vs `<=`, `f32` vs `f64` thresholds, vector `base_score` (`"[5E-1]"`), and LightGBM `missing_type` (`Zero` vs `NaN`) cause >0.1% gate failures if slightly wrong | `dmlc/xgboost` (`categorical.h`, `gbtree_model.cc`) & `microsoft/LightGBM` (`tree.cpp`) exact bit/predicate semantics |
| **2** | **`AWS-LC` Offline Build Inside `gcc:14.2.0`** | `AWS-LC` uses CMake + Perl/ASM; [Dockerfile.build](../Dockerfile.build#L5) currently uses `gcc:14.2.0` (`--network=none`) | Verify `AWS-LC` vs `quictls` vs `wolfSSL --enable-intelasm` build dependencies and exact `ngtcp2` flags |
| **3** | **2025–2026 gVisor (`runsc`) Systrap & Netstack Matrix** | Phase 2 may run on gVisor rather than Kata/Firecracker | Exact gVisor support for `recvmmsg`/`sendmmsg`, `UDP_SEGMENT`, `sched_getaffinity`, `MADV_HUGEPAGE`, and `PROT_EXEC` |
| **4** | **`vitaut/zmij` (Dec 2025) vs. `yyjson` Float Printer Internals** | `Żmij` is C++20; our code must compile cleanly under `-std=c17 -Wpedantic -Werror` | Exact `vitaut/zmij` / `ibireme/yyjson` table sizes and C17-portable implementation |
| **5** | **`c7i.metal-24xl` (`Xeon 8488C`) Cache & SNC Topology** | Needed to align L1D/L2 tiles (48 KB L1D, 2 MiB private L2) and NUMA socket masks | Exact `8488C` core-to-NUMA numbering, SNC mode, and AVX-512 turbo ratios |
| **6** | **`p1score` Excess-Margin Weighting Curve** | [phase-1-http-server.md §8.4](../phase-1-http-server.md#L454) scores margin *"above the 20% qualification bar"* | Confirm `p1score` docs/schema for exact curve scaling between `1.20×` and `best_team` |

> [!TIP]
> **Execution Priority Order:**
> 1. **Research Backlog Items #2 & #4** (`AWS-LC` vs `wolfSSL --enable-intelasm` + `Żmij`/`yy_double` C17 port) + **DCID Worker Router + Lazy `alloc.c` `mmap`**.
> 2. **Adaptive `O_DIRECT` / `POSIX_FADV_DONTNEED` Background Store Pre-Reduction (`8 GiB → 80 MB`)** + **Linked-SQE Sink Group Commit** (Phase 1 B1/B3/B4 leap).
> 3. **Fused Streaming SIMD JSON Parser + `O(1)` Timing Wheel + Lean Connection Slabs** (Phase 1 B2 Capacity + S1–S10 10/10).
> 4. **Native Bare-Metal Linux `p1score` Official Run** + **Research Backlog #1, #3, #5** before Phase 2 tree-engine implementation.
