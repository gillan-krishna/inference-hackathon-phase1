# Design Note — Phase 2 High-Throughput, Low-Latency HTTP/3 GBDT Inference Engine

## 1. Architecture
The engine is a single static C17 ELF64 executable (`server-linux-amd64`, `FROM scratch`, offline build, `-Werror -fanalyzer` clean) built on vendored `ngtcp2` (QUIC v1), `nghttp3` (HTTP/3), and `wolfSSL` (TLS 1.3 + AES-NI/intelasm), with zero TCP listener so all legacy TCP/HTTP/1.1/h2/TLS 1.0–1.2 attempts are refused by construction.

```
UDP :8443 ─▶ SO_REUSEPORT + cBPF (SCID[0] % N) ─▶ Worker Thread [0..N-1] (1/CPU, pinned)
   ├─ recvmmsg(128) ─▶ ngtcp2 (direct wc_AesGcm/Ecb) ─▶ nghttp3 (QPACK dtable=0)
   ├─ parse_infer_request_phase2 (compact 4-key fast path + O(1) manifest route hash)
   ├─ gbdt_extract_json_features (SSE2 selective scan: skips unused features, O(1) cat map)
   ├─ gbdt_predict (Tri-Backend lossless evaluator: QS <=32L | 16B BFS 8-way cmov | 32B Cat)
   └─ gbdt_format_response_json (scalar / K-class array) ─▶ sendmmsg(128) + UDP_SEGMENT GSO
```

## 2. Model Loading & Lossless Tri-Backend Tree Evaluation
At startup (`src/main.c`), `gbdt_model_set_load()` spawns up to `min(worker_count, model_count, 64)` threads with atomic dynamic work-stealing (`__atomic_fetch_add`) to parse and compile every XGBoost ≥ 2.0 JSON (`model.json`) and LightGBM native text (`model.txt`) artifact in parallel, finishing well inside the 120 s `/healthz` budget (~6 ms per 3,000-tree model). All transformations are **100% lossless** (no quantization, pruning, or distillation):

- **Exact Library Parity:** XGBoost uses `float32` strict `<`, `base_score` inverse-link (`logit` for `binary:logistic`, `log` for `count:poisson`), and `categories` match→right bitsets (`learner.attributes.categories`). LightGBM uses exact `float64` `<=`, full `decision_type` bitmask (`kCategoricalMask`, `kDefaultLeftMask`, `missing_type` ∈ `{None, Zero, NaN}`), `average_output`, and `pandas_categorical`. All 4 objectives (`regression`, `binary`, `multiclass` numerically stable softmax, `poisson`) are verified to `< 1e-11` against reference traversal (`tests/test_gbdt.c`).
- **Tri-Backend Compilation (`src/gbdt_parse.c`, `src/gbdt_eval.c`):**
  1. **Backend A — 9 B / 13 B SoA AVX2 BlockWise QuickScorer (`<= 32` leaves, numeric, no `Zero`-missing):** Groups 64 trees/block into SoA `float`/`double` threshold arrays (padded with `+INFINITY` sentinels for safe AVX2 8-wide `f32` / 4-wide `f64` prefix scans), `uint32_t` leaf bitvectors, and `uint8_t` local tree IDs (`1.86 µs` for 100 trees, depth 5 = **`536.6k RPS/core`**).
  2. **Backend B1 — 8-Byte XGBoost BFS Self-Looping Trees (`> 32` leaves, `<= 16,383` features):** Exploits BFS guarantee `right_child == left_child + 1` to drop `right_child` completely (8 nodes per 64-byte cache line; depths 0–2 fit in 1 cache line). Self-looping leaves + pre-converted `f32[]` + flat depth-sorted loop execute 8 trees in parallel with **zero branches and zero `cmov`** (`7.64 µs` for 500t d6; `93.44 µs` 1c / **`14.92 µs` 4-thread sharded** for 3,000t d6).
  3. **Backend B2 — 16-Byte LightGBM BFS Self-Looping Trees + Hoisted `missing_type`:** Pre-cleans `NaN → 0.0` (`NONE`) or `0.0 → NaN` (`ZERO`) once per request (`6.80–8.26 µs` for 500t d6; `117.76 µs` 1c / **`12.62 µs` 4-thread sharded** for 3,000t d6).
  4. **Backend C — 32-Byte Categorical / Deep Fallback Trees:** Handles arbitrary categorical `uint32_t` bitsets (XGBoost `default_left` vs LightGBM always-right on `-1`/`NaN`) losslessly.
- **Adaptive Lock-Free Intra-Request Tree Sharding (`gbdt_shard_pool_t`):** For heavy models (`>= 1,024` trees), a shared R3-compliant 3-helper pool shards `xgb_trees`/`num_trees` into 4 8-aligned chunks with deterministic chunk-order reduction (`< 1e-12` parity). Under high concurrency (`busy == 1`) or small/medium models (`< 1,024` trees), callers bypass sharding in 1 atomic op with zero synchronization overhead.

## 3. Routing & Selective JSON Processing
- **Routing:** `manifest.json` `(model_family, model_version)` pairs are indexed in a 256-bucket open-addressed table returning dense `model_index`.
- **Selective Extraction (`src/gbdt_json.c`):** Rather than parsing all 20–2,000 features into a DOM, `gbdt_extract_json_features()` scans `{...}` in a single 32-byte AVX2 pass with a 4096-bit 3-bit blocked L1-hot `feat_bloom[64]` and hardware CRC32 (`_mm_crc32_u64`) hash table, **skipping unused features without float math** and parsing used numbers via 8-digit/4-digit SWAR + Clinger exact IEEE-754 exponent fast paths (**`38.27 µs` / `1.32 GB/s`** on 2,000-feature 50.6 KB payloads). Enforces §6.3 type rules + strict iterative RFC 8259 nested-JSON validation, maps categorical labels to integer codes (OOV/`null`/omitted → `NAN`), and formats responses via Grisu2 (`1.39 µs` for 32-class softmax).

## 4. HTTP/3, QUIC, Threading & R3 Memory Model
- **HTTP/3 & QUIC (`src/transport.c`):** 1 pinned worker per `sched_getaffinity` CPU, `SO_REUSEPORT` with kernel cBPF QUIC DCID steering (`SCID[0] % N`, solving `loadgen`'s 16-socket skew from `170× → 1.11×`), `recvmmsg`/`sendmmsg` (batch 128), `UDP_SEGMENT` GSO, `QPACK dtable=0`, direct `wc_AesGcmEncrypt`/`Decrypt` & `wc_AesEncryptDirect`, and thread-local ChaCha20 CSPRNG (0 `getrandom` syscalls/req).
- **R3 Memory Model (`src/alloc.c`):** Single lazy `MAP_PRIVATE | MAP_ANONYMOUS` arena (`MADV_HUGEPAGE`, capped to half cgroup limit ≤ 2 GiB) serving both startup model structures (`alloc_aligned`, shared read-only across all 48 cores on single-NUMA `c7i.metal-24xl` to maximize 105 MiB L3 residency) and per-thread zero-syscall 36-class quarter-step LIFO slabs (`32 B–64 KiB`, `≤ 12.5%` waste). Zero `malloc`/`free`/`mmap`/`munmap` on the hot path.

## 5. Key Optimisations & Measured Effects

| Optimisation | Layer | Before | After | Raw Output |
|---|---|---|---|---|
| cBPF DCID steering + zero-syscall RNG + GSO + direct wolfCrypt AEAD | Transport / Crypto | 1c `4.5k` / 2c `7.9k` RPS; skew `170×` | Clean tmpfs 1c `53.3k` / 2c `111.7k` RPS (`p99 4.35 ms`); skew `1.11×` | [stage_metrics.csv](results/stages/stage_metrics.csv) |
| Zero-syscall 36-class arena slabs + `MADV_HUGEPAGE` (reverted S11 `munmap`) | Allocator / Kernel | `57.61` composite (491 `mmap` / 210 `munmap`) | `126.96` composite (0 `mmap`/`munmap`, 1c `35.7k` = `216.5×` nginx) | [20261211T064543Z-22794-full-gate](results/hillclimb/runs/20261211T064543Z-22794-full-gate/report.json) |
| Quad-backend GBDT + SoA AVX2 QS + 4-thread sharding + AVX2/CRC32 JSON + Grisu2 | Inference / JSON | 100t d5: `2.66 µs`; 3000t d6: `315.0 µs`; 2000f JSON: `60.5 µs` | 100t d5: **`1.86 µs` (`536.6k`/c)**; 3000t d6: **`14.9 µs` XGB / `12.6 µs` LGB (4t, 21×–24×)**; 2000f JSON: **`38.3 µs` (`1.32 GB/s`)** | [gbdt_bench_before_after.txt](results/phase2/gbdt_bench_before_after.txt) |

## 6. What We Took vs What We Wrote
- **Vendored libraries:** `ngtcp2` (QUIC v1 transport), `nghttp3` (HTTP/3 framing/QPACK), and `wolfSSL` (TLS 1.3 + AES-NI/intelasm primitives), all statically linked from offline vendor sources.
- **Written from scratch (`src/*.c`, `include/*.h`):** The entire R3 single-file arena + 36-class LIFO slab allocator (`src/alloc.c`), UDP/epoll/cBPF/GSO HTTP/3 server (`src/transport.c`), adaptive-shift cold entity store (`src/store.c`), hybrid flat-combining sink writer (`src/sink.c`), XGBoost JSON + LightGBM native text parsers and parallel loader (`src/gbdt_parse.c`), quad-backend SoA AVX2 QuickScorer / 8 B & 16 B BFS / adaptive sharded evaluator (`src/gbdt_eval.c`), and selective AVX2/SWAR/Grisu2 JSON engine (`src/gbdt_json.c`).

## 7. Known Limitations & Bare-Metal Roadmap
- **gVisor cBPF fallback:** If a sandbox rejects `SO_ATTACH_REUSEPORT_CBPF`, packet steering falls back to kernel 4-tuple hashing; a userspace SPSC dispatch ring removes that risk on 48 cores.
- **Bare-metal tuning (`c7i.metal-24xl`):** Once P2-0 practice runs begin, we will profile `io_uring` UDP RX/TX, `UDP_GRO`, `SO_BUSY_POLL` tuning, and `AWS-LC` (512-bit VAES) against the live `c7i.metal-24xl` harness.
