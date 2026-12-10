# Phase 2 Scoring Matrix, Online SOTA Playbook & Frontier Breakthroughs

> [!IMPORTANT]
> **Scope & Repository Hygiene:** This playbook captures the complete Phase 2 (100-point) scoring decomposition from [phase-2-inference-engine.md](../phase-2-inference-engine.md), online systems and ML-compiler research (2024–2026), 8 asymmetric breakthroughs tailored to `c7i.metal-24xl` (Sapphire Rapids), and a 14-day execution roadmap. It lives under `docs/` so root competition deliverables ([DESIGN.md](../DESIGN.md), [RESULTS.md](../RESULTS.md), [AI_USAGE.md](../AI_USAGE.md)) stay clean and strictly benchmark-backed.

> [!WARNING]
> **Important Spec Discrepancy to Verify on Day P2-0:** [candidate-guide-phase2.md](../candidate-guide-phase2.md#L40-L97) still mentions the Phase 1 entity store (`entity_score`) and sink files, whereas [phase-2-inference-engine.md](../phase-2-inference-engine.md#L15-L143) specifies a pure ML inference request/response schema with no entity store or sinks (and `candidate-guide-phase2.md` explicitly states the specification wins on conflict). Confirm immediately against the P2-0 reference harness when released.

---

## 1. Split Phase 2 Scoring Matrix (100 Points + 9 Hard Gates)

### 1.1 The 9 Hard Gates (Pass/Fail — Any Failure = 0 Points)

| Gate | Requirement ([phase-2-inference-engine.md §11.4](../phase-2-inference-engine.md#L346-L360)) | Primary Risk & Defense |
|---|---|---|
| **G1** | `rulecheck` passes on `phase2-submission` tag & binary (R3 single `alloc.c`, ≤4 GiB; R9 static ELF ≤256 MiB, vendored deps, `-Werror`) | Keep `mmap`/arena/pool strictly in [src/alloc.c](../src/alloc.c); vendor C libs in `dependencies/` or `vendor/` with `VENDOR.md`. |
| **G2** | All **MUST** conformance checks pass (§12.1) | Gate every PR with [kit/conformance.py](../kit/conformance.py) (HTTP/3 RFC 9114, QUIC v1, TLS 1.3 ALPN `h3`, ≥100 streams/conn, ≥30s idle). |
| **G3** | Error rate **≤ 0.1%** over the 20-minute scored window | Zero 5xx, zero OOMs under 4 GiB cgroup, zero timeouts under 64 slow clients. |
| **G4** | Sampled correctness matches `xgboost` / `lightgbm` `predict()` within `max(1e-4 abs, 1e-3 rel)` | Validate all 4 objectives, categorical bitsets, `missing_type` (`None`/`Zero`/`NaN`), and `base_score` link transforms against reference harness. |
| **G5** | `GET /healthz` returns `200 {"status":"ok"}` within **120 s** with all models loaded | Parallelize model parsing + compilation across all 48 cores at startup. |
| **G6** | **Zero** accepted legacy-protocol attempts (~20/sec) | No TCP listener at all; strict QUIC v1 + ALPN `h3` check; fast-path Version Negotiation. |
| **G7** | Repo access, unrewritten history, `phase2-submission` tag, CI release (`server-linux-amd64` + `.sha256`), EvalAI JSON (`host_requests`), repo ≤1 GiB | Never force-push; keep raw datasets out of git. |
| **G8** | Complete AI disclosure (`AI_USAGE.md` per member + team total, unedited `transcripts/`) | Automate via [tests/sync_ai_usage.py](../tests/sync_ai_usage.py) after every session. |
| **G9** | Integrity review: offline `docker build --network=none` rebuild (within 10% throughput) + **R10 code walkthrough** | Every team member must be able to explain every core module from scratch. |

### 1.2 The 100-Point Matrix Split into 8 Scorable Sub-Parts

| Part | Component | Pts | Share | Scoring Formula / Rubric | Strategic Role |
|---|---|---:|---:|---|---|
| **A** | **Conformance (SHOULD)** | **5** | 5% | SHOULD checks in shared HTTP/3 suite (S1–S10) + reference parity | **Deterministic 5/5** |
| **B1** | **Benchmark: Throughput** | **36** | 36% | `36 × (yours / best)` — total successful requests in 20 min (256 closed-loop conns) | **#1 Performance Lever** |
| **B2** | **Benchmark: p99 Latency** | **15** | 15% | `15 × (best / yours)` — client-side 99th percentile latency | **Hyperbolic Gap Creator** |
| **B3** | **Benchmark: p50 Latency** | **9** | 9% | `9 × (best / yours)` — client-side median latency | **Hyperbolic Gap Creator** |
| **C** | **Design Note (`DESIGN.md`)** | **15** | 15% | Max 2 pages: architecture, model loading/compilation, routing, H3/QUIC, threading/memory, measured deltas, limitations | **High-ROI Rubric Win** |
| **D** | **Dev Process & `RESULTS.md`** | **10** | 10% | Measure→optimize git history + reproducible `RESULTS.md` + committed raw `results/` + practice runs | **Deterministic 10/10** |
| **E** | **Code Quality & Repro** | **5** | 5% | Clean structure, obvious hot path, first-try offline `Dockerfile.build`, pinned vendoring | **Deterministic 5/5** |
| **F** | **AI Usage Disclosure** | **5** | 5% | Complete, reconciled `AI_USAGE.md` + unedited `transcripts/` (full marks regardless of AI volume) | **Deterministic 5/5** |
| **TB1** | *Phase 1 Performance (B)* | *Tie-break* | — | Phase 1 B (40 pts) is Tie-Breaker #1; Phase 2 B (60 pts) is Tie-Breaker #2 | Carry-over advantage |

### 1.3 Three Mathematical Realities of This Scoring Structure

1. **40% Deterministic Floor (A + C + D + E + F = 40 pts):** Locking in **39–40/40** forces a rival scoring 30/40 to beat you by ~20% across *all three* benchmark metrics just to break even.
2. **Closed-Loop Pile-Up + Little's Law (`Throughput = 256 / E[Latency]`):** On `c7i.metal-24xl` (single-socket, single-NUMA Xeon Platinum 8488C, **48 physical cores / 96 vCPUs**, 48 KB L1D, 2 MiB private L2/core, **105 MiB shared L3**), 256 closed-loop connections is only **5.33 connections per physical core (2.67 per vCPU)**. If even 5% of requests hit a heavy multi-thousand-tree model that is 20× slower than average, **~51% of all 256 in-flight connections are stuck on that one model at any moment**. Cutting tail-model latency doesn't just win **B2 (15 pts)** — it breaks closed-loop pile-up and multiplies **B1 (36 pts)**.
3. **Inverse-Linear Asymmetry (24 pts on Latency):** Cutting p99 by 2× gives you 15/15 while pushing a runner-up down to 7.5/15 — an immediate +7.5-point moat.

---

## 2. Part-by-Part Maximization Playbook (Backed by Online Research)

### Part A — Conformance SHOULD (5 pts) + Correctness Gates (G2/G3/G4/G6)

- **HTTP/3 Edge Cases (S1–S10):** Keep all 10 SHOULD checks continuously gated in CI (1,024 idle conns, 40-frame split body, 1 MiB reject with reusable conn, 404/4xx reuse, `text/plain` → 400, `content-length` + `content-type`, number edge cases `-0`/`1E+2`/`>2^31`, UTF-8 & escaped `request_id`, Version Negotiation listing `0x00000001`, GREASE frame ignore).
- **Exact XGBoost (≥2.0/3.x) & LightGBM (4.5+) Parity Traps (Online Verified):**
  - **Comparison operator & precision:** XGBoost uses **strict `<` in `float32`**; LightGBM uses **`<=` in `float64` (`double`)**. Using `float32` for LightGBM thresholds causes >0.1% gate failures on tight splits.
  - **XGBoost `base_score` (≥2.0):** Serialized under `learner.learner_model_param.base_score` as either a scalar string or a JSON array string (e.g., `"[5E-1]"` or K-class vector). Apply the exact inverse link (`logit(p)` for `binary:logistic`, `log(r)` for `count:poisson`) if stored in response space — verify directly against the P2-0 reference harness on day 1.
  - **LightGBM `decision_type` bitmask (`tree.h`):** Bit `kCategoricalMask` (categorical bitset via `cat_boundaries_`/`cat_threshold_` uint32 words), bit `kDefaultLeftMask`, and **`missing_type` (`None` / `Zero` / `NaN`)**. Critical bug magnet: when `missing_type == Zero` (or `None`), LightGBM treats `NaN`/missing as **`0.0` before `<= threshold`** rather than blindly taking `default_left`.
  - **Error Precedence (§6.3):** Validate in exact order: `413` (>64 KiB) → `400 unsupported content type` → `400 malformed JSON` → `400 invalid routing fields` → `400 features must be an object` → `400 invalid feature value` (including rejecting `NaN`/`Inf`/booleans/arrays/objects and wrong type for declared numeric vs categorical features) → `404 model not found`. Always finish syntax/type validation across all `DATA` frames even if `model not found` is detected on Packet 1.

---

### Part B1 / B2 / B3 — Benchmark Composite (60 pts: 36 Tput + 15 p99 + 9 p50)

Online 2024–2026 CPU GBDT & HTTP/3 research highlights four distinct performance layers to maximize:

#### Layer 1: GBDT Inference Engine (Biggest Compute & Memory Lever)
- **Hardware Reality on `c7i.metal-24xl`:** **Intel AMX does NOT accelerate GBDT** (AMX accelerates dense BF16/INT8 GEMMs; GBDT at Batch=1 is memory- and branch-bound). **AVX-512** is the winning Sapphire Rapids engine.
- **QuickScorer / V-QuickScorer / BlockWise-QS (BWQS) / RapidScorer:** Converts pointer-chasing trees into branchless bit-vector intersections (`vpandq` + `tzcnt`), yielding **2.6×–42.5× speedups** over native XGBoost. Classic QuickScorer hits a wall above 64 leaves/tree; **RapidScorer's *epitome* encoding** and **BWQS cache-blocking** solve >64-leaf and 20k-tree L3 thrashing.
- **TreeBeard (MICRO) / Forest Packing / PACSET & BLOCKSET / Intel oneDAL:** Packing 8–16 independent trees across a 512-bit AVX-512 vector, aligning nodes to 64-byte cache lines (`BLOCKSET`), ordering popular paths contiguously (`PACSET`), and using Eytzinger (BFS) layout with software prefetching (`prefetcht0` 2 levels ahead) delivers **2.6×–14× speedups** over XGBoost/Treelite/Hummingbird without quantization.
- **In-Process JIT (`SLJIT` / `MIR`):** `SLJIT` emits raw x86-64 in microseconds; `MIR` compiles C/IR ~100× faster than GCC (`~200 µs/fn` at ~70% of GCC `-O2`), eliminating interpreter dispatch entirely without spawning external compilers (which §8.4 forbids).
- **Strictly avoid banned techniques:** 2025 pruning/quantization papers (*InTreeger*, *Free Lunch in the Forest*, `fp16` threshold quantization) violate [phase-2-inference-engine.md §7.4](../phase-2-inference-engine.md#L228) (*"Retraining, pruning, quantising or distilling to a different model is prohibited"*). Keep every transform **100% lossless**.

#### Layer 2: JSON Feature Parsing & Response Serialization (1–32 KB, 20–2,000 Features)
- **Selective / On-Demand Extraction (`simdjson` / `yyjson` research):** Full DOM construction wastes cycles on 2,000-feature payloads. Use a **streaming SIMD structural scanner** paired with **Eisel-Lemire (`fast_float`)** for used numeric features (`>1 GB/s`, 4×–10× faster than `strtod`), and **C17 `yyjson` (`yy_double`) or `Żmij` (Dec 2025)** for response float formatting (~12–20 ns vs ~200 ns for `snprintf`).
- **Key Lookup (`PtrHash` 2025 / `PTHash`):** Modern MPHFs achieve **8–12 ns/key** using fixed 8-bit pilots and prefetching; for each model's known small key set (≤2,000 feature names + category labels), a startup-compiled MPH eliminates hash-chain chasing completely.

#### Layer 3: HTTP/3 + QUIC + TLS 1.3 Transport on Bare Metal
- **Fix the `loadgen` 16-Socket Bottleneck (Critical):** In [kit/loadgen/src/main.rs](../kit/loadgen/src/main.rs#L880-L881), `n_endpoints = (cfg.connections / 16).max(1)` opens only **16 client UDP sockets** for 256 connections. Naive `SO_REUSEPORT` hashes by 4-tuple and leaves **67%–83% of `c7i.metal-24xl`'s 48 cores idle** (observed as `162x–170x` worker skew in Phase 1). Fix via **Server DCID byte-0 worker steering** over lock-free SPSC rings.
- **Kernel & QUIC Offloads (Cloudflare / `ngtcp2` 2024–2026 best practices):**
  - Probe `io_uring` (`IORING_SETUP_SINGLE_ISSUER | COOP_TASKRUN | DEFER_TASKRUN` + multishot `recvmsg` + `IORING_REGISTER_NAPI`) and **UDP GSO (`UDP_SEGMENT`) / UDP GRO (`UDP_GRO`)** with automatic runtime fallback to `epoll` + `recvmmsg`/`sendmmsg` if gVisor returns `EINVAL`/`ENOSYS`.
  - Tune `ngtcp2`: `initial_rtt = 1 ms`, `max_ack_delay = 0`, `initial_max_stream_data_bidi_remote ≥ 262144`, `QPACK max_dtable_capacity = 0`, BBRv2/tuned IW, and **zero-syscall thread-local ChaCha20 RNG**.
  - **Crypto (`AWS-LC` vs `wolfSSL`):** Profile with `gprof`/hardware counters first; if AEAD/TLS exceeds ~20% CPU, swap to `AWS-LC` (`ngtcp2 --with-boringssl`) to unlock Sapphire Rapids **512-bit VAES + VPCLMULQDQ** (`<1 cycle/byte`).

#### Layer 4: Sandbox & Bare-Metal `host_requests` (§8.2)
- Runtime may be **Kata/Firecracker** (microVM, full Linux kernel) or **gVisor** (restricted `io_uring`, `PROT_EXEC`, and `UDP_SEGMENT` `sendmsg` quirks). Probe every advanced syscall at startup.
- AWS `c7i.metal-24xl` is **single-socket, single-NUMA** (`105 MiB` shared L3; see [deep-research-and-s3-handoff.md](./deep-research-and-s3-handoff.md)) — do **not** waste 4 GiB cgroup RAM duplicating models across NUMA nodes; instead back read-only compiled model tables with **`madvise(..., MADV_HUGEPAGE)`** to eliminate dTLB misses.

---

### Part C — Design Note (`DESIGN.md`, 15 pts — Max 2 Pages)

15 points equals the entire p99 Latency benchmark (15 pts). Treat these 2 pages with OSDI/SOSP density:
1. **Strict 2-page budget (~900–1,200 words + 1 tight architecture diagram + 2 data tables):** Cover all 7 required headings from [phase-2-inference-engine.md §14](../phase-2-inference-engine.md#L401): architecture, model loading & compilation strategy, routing, HTTP/3 & QUIC handling, threading/connection/memory model, key optimizations with **exact measured deltas**, and honest known limitations.
2. **Prove Every Claim with Numbers:** Include an **Ablation Table** (`Baseline → +DCID Steering → +Streaming JSON/MPH → +Adaptive GBDT Backend → +SRPT/Tree-Sharding → +PGO/LTO`) citing exact committed raw files in `results/`.
3. **Explicit 4 GiB Memory Budget & 120 s Startup Budget Math:** Show exact bytes/node, per-connection slab size (covering 256 active + 64 slow + 1,024 idle conns), and startup wall-clock breakdown on 48 cores.
4. **Engineering Maturity Signals:** Explicitly document the Kata vs. gVisor runtime fallback matrix, why lossless algebra was chosen over banned quantization, and 2–3 candid limitations (e.g., SMT vs physical-core contention tradeoffs, >64-leaf fallback bounds).

---

### Part D — Development Process & `RESULTS.md` (10 pts)

- **Strict Measure → Change → Measure Git Cadence:** Every optimization commit must correspond to one isolated hypothesis, backed by before/after raw JSON in `results/` (using [tests/hillclimb/log_stage.py](../tests/hillclimb/log_stage.py)). Never squash or dump mega-commits.
- **Include Negative Experiments:** Documenting 1–2 ideas that *regressed* or didn't move the needle (and why you reverted them, backed by raw telemetry) is one of the strongest signals of genuine systems engineering in rubric grading.
- **Practice Runs on Organiser Bare Metal (§9):** Run multiple practice runs on the organiser `c7i.metal-24xl` harness during the 14-day build window, commit every raw output, and paste exact practice-run metrics + commands into [RESULTS.md](../RESULTS.md).

---

### Part E — Code Quality & Reproducibility (5 pts) + R10 Walkthrough Gate (G9)

- **Obvious Hot Path:** Separate cold startup code (`src/model_parse.c`, `src/tree_compile.c`) cleanly from the zero-allocation hot path (`src/transport.c`, `src/protocol.c`, `src/infer_*.c`), with every allocation funnelled through a tiny, auditable [src/alloc.c](../src/alloc.c).
- **First-Try Offline Reproducibility:** Test `docker build --network=none -f Dockerfile.build --output type=local,dest=build .` and `rulecheck` in CI on every commit; pin all base image digests and submodule SHAs.
- **R10 Walkthrough Readiness:** Hold a pre-submission internal walkthrough where every team member traces a packet from `recvmmsg` → DCID ring → `ngtcp2`/`nghttp3` → streaming JSON → GBDT evaluator → response TX without notes.

---

### Part F — AI Usage Disclosure (5 pts) + Gate (G8)

- **Guaranteed 5/5:** Disclosure is scored strictly on **completeness and traceability**, regardless of AI volume ([phase-2-inference-engine.md §13 F](../phase-2-inference-engine.md#L389)).
- **Checklist:**
  1. Per-member summary tables + team total in [AI_USAGE.md](../AI_USAGE.md) using exact model IDs (not marketing names), reconciled against raw exports in `transcripts/usage/`.
  2. Every contributing session (including exploratory/discarded chats and subagent logs) committed unedited in native JSONL/export format under `transcripts/`.
  3. `AI-Assisted:` and `AI-Session:` trailers on every AI-assisted commit.
  4. Half-page narrative including at least one concrete instance where AI generated buggy/slow code and how independent profiling/testing caught it.

---

## 3. Eight Unprecedented / Frontier Breakthroughs to Smash Phase 2

Every idea below is **100% compliant** with [§7.4](../phase-2-inference-engine.md#L228), [§8.4](../phase-2-inference-engine.md#L276), and `R3`/`R9`/`R10` — zero retraining, zero pruning, zero quantization, zero per-request caching, zero hardcoding, zero external processes.

```mermaid
flowchart LR
    RX["16 Active UDP Sockets (io_uring/GRO)"] --> VN{"QUIC v1?"}
    VN -->|No| S9["<100ns VN/Drop (G6/S9)"]
    VN -->|Yes| DCID["DCID Byte-0 Router (48 Cores, SPSC)"]
    DCID --> SRPT["SRPT Preemptive Queue (64-Tree Yield)"]
    SRPT --> P1["Pkt 1: Route -> Model Plan"]
    P1 --> P2["Pkts 2..K: Fused SIMD JSON + Distinguishing-Byte MPH"]
    P2 -->|Unused Feature| VAL["SIMD Grammar-Only Validate (Skip float parse)"]
    P2 -->|Used Feature| ENG["Auto-Tuned Per-Model Backend (Startup Benchmark)"]
    ENG --> B1["A: Fused QuickScorer AVX-512"]
    ENG --> B2["B: 3/4-Level vpermi2b Supernodes"]
    ENG --> B3["C: In-Process x86-64 Micro-JIT (if PROT_EXEC)"]
    ENG -->|Monster >512 Trees| SHARD["Shared-L3 Work-Stealing Tree Shards (4-8 Cores)"]
    B1 & B2 & B3 & SHARD --> TX["Fast exp/softmax + Zmij/yy_double -> UDP GSO TX"]
```

### 1. Startup Self-Benchmarking Multi-Backend Auto-Tuner (Exploiting the 120s × 48-Core Budget)
Almost every team commits to **one** fixed evaluator before benchmark day, even though the benchmark-day models are unseen and heterogeneous. Instead, use ~5–15 seconds of the **120-second startup budget across 48 cores** to compile each loaded model into up to **3 lossless candidate layouts** and **micro-benchmark them live on the actual `c7i.metal-24xl` CPU** (using synthetic inputs sampled strictly from each model's own split thresholds), automatically locking in the fastest backend **per model (and per tree-size tier within a model)**:
- **Backend A — Fused Streaming QuickScorer / RapidScorer-Epitome (AVX-512 `vpandq` + `tzcnt`)** for ensembles with ≤64 leaves (or epitome-compressed 65–256 leaves).
- **Backend B — 3-Level / 4-Level AVX-512 VBMI Supernodes** (see #2) for medium/deep trees and LightGBM `float64` models.
- **Backend C — Zero-Dependency In-Process x86-64/AVX-512 Micro-JIT** (see #3) when `mprotect(PROT_EXEC)` succeeds (Kata/Firecracker), falling back seamlessly to A/B if gVisor blocks `PROT_EXEC`.

### 2. Sapphire Rapids AVX-512 VBMI (`vpermi2b`) 3-Level & 4-Level Supernode Trees
Standard tree walks pay 1 dependent load + 1 branch/cmov **per tree level**. On Sapphire Rapids (`AVX-512F + BW + VL + VBMI`), collapse **3 levels (7 internal nodes → 8 children)** or **4 levels (15 internal nodes → 16 children)** into a single **branchless supernode**:
- **LightGBM (`float64`):** All **7 `double` thresholds** of a 3-level subtree fit inside **one single `__m512d` register**. One vector compare produces a 7-bit mask (`0..127`) → **one `vpermi2b` instruction** (`_mm512_permutex2var_epi8`, 3-cycle latency) looks up the exact child index (`0..7`) in a 128-byte register-resident LUT. A depth-6 tree finishes in **2 branchless steps** instead of 6 serial chases.
- **XGBoost (`float32`):** All **15 `float` thresholds** of a 4-level subtree fit inside **one single `__m512` register**. A depth-8 tree finishes in **2 supernode steps** (and can be evaluated 16 trees at a time across lanes).

### 3. Zero-Subprocess In-Process x86-64/AVX-512 Micro-JIT (In-Memory Treelite Without `gcc`)
`Treelite` cannot compile unseen benchmark models inside `FROM scratch` because there is no `gcc` and §8.4 forbids executing other programs. Yet **nothing forbids compiling models into native x86-64 machine code in-process** inside `alloc.c` (via a ~1,200-line custom C17 emitter or vendored `SLJIT`/`MIR` under `dependencies/`):
- Bakes split feature offsets, immediate float thresholds, and categorical bitsets directly into the instruction stream (`I-cache` + branchless `vucomiss`/`vcmpsd` + `cmov` / direct leaf jumps), eliminating **100% of node-struct loads and interpreter loops**.
- Startup probes `mmap(PROT_READ|PROT_WRITE)` + `mprotect(PROT_EXEC)` on a 1-page canary: enabled automatically on Kata/Firecracker, gracefully skipped on gVisor W^X.

### 4. Lossless Algebraic Tree Compaction + Zero-Branch `NaN` via AVX-512 Ordered/Unordered Predicates
100% mathematically bit-identical (0.0 error, completely legal under §7.4):
- **Single-Feature Stump/Chain Fusion:** Across a multi-thousand-tree ensemble, merge all trees (or top-level chains) that split solely on the same single feature $f$ into **one sorted piecewise-constant 1D lookup table per feature**. Hundreds of simple trees collapse into **one binary/SIMD lookup** with identical `fp64` sum.
- **Path-Redundant Predicate Elimination:** Collapse descendant splits already implied by an ancestor's range or categorical subset on the same feature.
- **Zero-Instruction `NaN` Handling via IEEE-754 AVX-512 Predicates:** Instead of running an `isnan(x)` check at every node, encode each node's `default_left` bit directly into the AVX-512 comparison predicate:
  - XGBoost (`<`): `default_right` uses `_CMP_LT_OQ` (`NaN → 0`); `default_left` uses `_CMP_NGE_UQ` (`!(x >= t)` → exact `<` for finite floats, `NaN → 1`).
  - LightGBM (`<=`): `default_right` uses `_CMP_LE_OQ` (`NaN → 0`); `default_left` uses `_CMP_NGT_UQ` (`!(x > t)` → exact `<=` for finite doubles, `NaN → 1`).
  - **Eliminates every `isnan()` branch/mask instruction across the entire forest.**

### 5. QUIC-Packet-Pipelined Streaming JSON → Distinguishing-Byte MPH → Grammar-Only Unused-Feature Skipping
Because a 16–32 KB request spans 13–27 QUIC UDP packets and [phase-2-inference-engine.md §6.1](../phase-2-inference-engine.md#L109) guarantees `model_family` and `model_version` appear **before** `features`:
1. **Startup-Synthesized Distinguishing-Byte MPH:** For each model's declared feature names (and each categorical feature's label strings), compute at startup the minimal `(len, 8-byte slice at optimal offset)` PtrHash-style perfect hash + single 64-byte AVX-512 `vpcmpeqb` confirmation.
2. **Grammar-Only Validation for Non-Split Features:** Any key in `features` not referenced by any split node in the routed model is validated with a **SIMD character-class grammar check** (satisfying §6.3's strict `400 invalid feature value` check) while **completely skipping ASCII→IEEE-754 float parsing**.
3. **Fused `DATA`-Frame QuickScorer Execution:** For QuickScorer models, intersect each active feature's bitmasks directly into L1D-resident `uint64_t leaf_masks[]` *as each 1.2 KB QUIC packet arrives* in `nghttp3`'s `recv_data` callback — **completing up to 90% of inference before the final QUIC packet hits the NIC**, with zero 64 KiB body buffer.

### 6. Preemptive SRPT + Shared-L3 Work-Stealing Tree-Shard Fan-Out (Smashes Both p99 AND Closed-Loop Throughput)
Exploiting `c7i.metal-24xl`'s **single-socket 105 MiB unified L3 cache** and **2.67 connections/vCPU** closed-loop physics:
- **Known-Cost Cooperative SRPT:** Since each model's static evaluation cost is known at startup, light requests always preempt heavy requests at **64-tree block boundaries (~2–5 µs)**. Eliminates Head-of-Line blocking for p50 (9 pts) and provably minimizes mean response time (maximizing closed-loop Throughput, 36 pts).
- **Opportunistic Intra-Request Tree Sharding:** When a heavy tail model (>512 trees) starts on core $i$, it writes its compacted active-feature vector (~400 B, instantly shared in the 105 MiB L3) and publishes an atomic `next_tree_block` descriptor to a local 4–8 core cluster. Any sibling core temporarily idle between closed-loop RTTs steals 128-tree chunks and sums into cache-line-padded `alignas(64) double partial[8]`. **Zero overhead when 100% saturated; 3×–6× lower p99 when siblings have micro-gaps**, while also breaking closed-loop pile-up.

### 7. Zero-Wait Opportunistic Same-Model Micro-Batching (`B = 2..8`)
Never add a batching timer (which hurts p50). Instead, whenever one `io_uring`/`recvmmsg` RX burst completes 2–8 requests targeting the **same hot model** on the same worker (likely because request share is non-uniform per §7.3), evaluate them in a single **V-QuickScorer / horizontal AVX-512 pass** — reading each tree node from L2/L3 **once** for all $B$ requests with **0 µs queueing wait**.

### 8. Asymmetric `host_requests` Manifest + Offline Multi-Stage PGO/LTO in `Dockerfile.build`
- **`host_requests` ([§8.2](../phase-2-inference-engine.md#L259-L267)):** Request safe, isolation-preserving bare-metal settings in your EvalAI JSON: `cpupower frequency-set -g performance`, `intel_idle.max_cstate=1`, `transparent_hugepage=madvise` (gives our `MADV_HUGEPAGE` model tables 2 MiB TLB pages), `net.core.rmem_max=134217728`, `net.core.wmem_max=134217728`, `net.core.netdev_max_backlog=250000`, `net.core.busy_poll=50`, `net.core.busy_read=50`, ENA `adaptive-rx off rx-usecs 0 tx-usecs 0`, `gro on`, `udp-segmentation-offload on`. Because refused items never fail submission — and granted ones disproportionately reward engines that actually use `MADV_HUGEPAGE`, `SO_BUSY_POLL`, `UDP_SEGMENT`, and 48-core DCID steering — this is pure zero-downside asymmetry.
- **Offline PGO + LTO + Runtime CPUID Multi-Versioning:** Inside [Dockerfile.build](../Dockerfile.build) (`--network=none`), run a 10-second Stage-1 `-fprofile-generate` synthetic benchmark covering JSON + all GBDT backends + QUIC, then rebuild Stage-2 with `-fprofile-use -flto=auto` and runtime CPUID dispatch (`SSE2 → AVX2 → AVX-512 VBMI/BITALG`) for an automatic **12%–25% cross-module win**.

---

## 4. Recommended 14-Day Phase 2 Execution Order (Maximize Points per Hour)

1. **Days P2-0 to P2-2 (Gates + Baseline Parity):** Inspect the real P2-0 sample models & reference harness; implement exact XGBoost JSON + LightGBM text parsers, all 4 objectives, categorical bitsets, `missing_type`, and flat-array evaluator; hit **0.00% error rate** and **5/5 SHOULD** conformance; lock in **DCID 48-core worker steering** from Phase 1 S3.
2. **Days P2-3 to P2-6 (Core Inference & Parsing Breakthroughs):** Build the **distinguishing-byte MPH + grammar-only unused-feature validator + fused streaming JSON**, **lossless algebraic compaction + zero-branch `NaN` AVX-512 predicates**, **3/4-level `vpermi2b` Supernodes**, and **Fused QuickScorer/RapidScorer**, wired into the **120s startup self-benchmarking auto-tuner**.
3. **Days P2-7 to P2-10 (Tail-Latency & Bare-Metal Dominance):** Add **SRPT preemption + shared-L3 work-stealing tree sharding**, **zero-wait micro-batching (`B = 2..8`)**, **in-process x86-64 micro-JIT (with `PROT_EXEC` probe)**, and test `48 physical` vs `96 SMT` workers + `host_requests` on the **organiser `c7i.metal-24xl` practice harness**; profile crypto to decide `wolfSSL` vs `AWS-LC`.
4. **Days P2-11 to P2-14 (PGO/LTO + Locking in the 40 Non-Benchmark Points):** Enable offline multi-stage PGO + LTO in [Dockerfile.build](../Dockerfile.build); commit final practice-run outputs into `results/`; write crisp, ablation-backed 2-page [DESIGN.md](../DESIGN.md) (15 pts) and [RESULTS.md](../RESULTS.md) (10 pts); reconcile [AI_USAGE.md](../AI_USAGE.md) + `transcripts/` (5 pts); run full `rulecheck` + offline rebuild + team R10 walkthrough before tagging `phase2-submission`.
