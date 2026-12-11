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
  1. **Backend A — BlockWise QuickScorer (`<= 32` leaves, numeric, no `Zero`-missing):** Groups 64 trees/block into L1/L2-resident sorted per-feature threshold slices + precomputed missing masks (`__builtin_ctzll` leaf resolution). Excels on shallow ensembles (`2.41 µs` for 100 trees, depth 5 = `414k RPS/core`).
  2. **Backend B1 — 8-Byte XGBoost BFS Self-Looping Trees (`> 32` leaves, `<= 16,383` features):** Exploits BFS guarantee `right_child == left_child + 1` to drop `right_child` completely (8 nodes per 64-byte cache line; depths 0–2 fit in 1 cache line). Self-looping leaves + pre-converted `f32[]` + flat depth-sorted loop execute 8 trees in parallel with **zero branches and zero `cmov`**, cutting 3,000-tree depth-6 latency to **`97.8 µs` (`3.22×` faster)**.
  3. **Backend B2 — 16-Byte LightGBM BFS Self-Looping Trees + Hoisted `missing_type`:** Pre-cleans `NaN → 0.0` (`NONE`) or `0.0 → NaN` (`ZERO`) once per request, cutting 500-tree LightGBM latency to **`7.14–7.39 µs` (`3.65×–3.84×` faster)**.
  4. **Backend C — 32-Byte Categorical / Deep Fallback Trees:** Handles arbitrary categorical `uint32_t` bitsets (XGBoost `default_left` vs LightGBM always-right on `-1`/`NaN`) losslessly.

## 3. Routing & Selective JSON Processing
- **Routing:** `manifest.json` `(model_family, model_version)` pairs are indexed in a 256-bucket FNV-1a open-addressed table returning dense `model_index`.
- **Selective Extraction (`src/gbdt_json.c`):** Rather than parsing all 20–2,000 features into a DOM, `gbdt_extract_json_features()` scans `{...}` in a single SSE2 pass, looks up each key in the target model's open-addressed `feat_ht`, and **skips unused numeric/string features in O(1) without calling `strtod`**. Used features enforce §6.3 type rules (`invalid feature value` on wrong type/bool/array/object), map categorical labels to integer codes (OOV/`null`/omitted → `NAN`), and echo `request_id`/`model_family`/`model_version` byte-for-byte.

## 4. HTTP/3, QUIC, Threading & R3 Memory Model
- **HTTP/3 & QUIC (`src/transport.c`):** 1 pinned worker per `sched_getaffinity` CPU, `SO_REUSEPORT` with kernel cBPF QUIC DCID steering (`SCID[0] % N`, solving `loadgen`'s 16-socket skew from `170× → 1.11×`), `recvmmsg`/`sendmmsg` (batch 128), `UDP_SEGMENT` GSO, `QPACK dtable=0`, direct `wc_AesGcmEncrypt`/`Decrypt` & `wc_AesEncryptDirect`, and thread-local ChaCha20 CSPRNG (0 `getrandom` syscalls/req).
- **R3 Memory Model (`src/alloc.c`):** Single lazy `MAP_PRIVATE | MAP_ANONYMOUS` arena (`MADV_HUGEPAGE`, capped to half cgroup limit ≤ 2 GiB) serving both startup model structures (`alloc_aligned`, shared read-only across all 48 cores on single-NUMA `c7i.metal-24xl` to maximize 105 MiB L3 residency) and per-thread zero-syscall 36-class quarter-step LIFO slabs (`32 B–64 KiB`, `≤ 12.5%` waste). Zero `malloc`/`free`/`mmap`/`munmap` on the hot path.

## 5. Key Optimisations & Measured Effects

| Optimisation | Layer | Before | After | Raw Output |
|---|---|---|---|---|
| cBPF DCID steering + zero-syscall RNG + GSO + direct wolfCrypt AEAD | Transport / Crypto | 1c `4.5k` / 2c `7.9k` RPS; skew `170×` | Clean tmpfs 1c `53.3k` / 2c `111.7k` RPS (`p99 4.35 ms`); skew `1.11×` | [stage_metrics.csv](results/stages/stage_metrics.csv) |
| Zero-syscall 36-class arena slabs + `MADV_HUGEPAGE` (reverted S11 `munmap`) | Allocator / Kernel | `57.61` composite (491 `mmap` / 210 `munmap`) | `126.96` composite (0 `mmap`/`munmap`, 1c `35.7k` = `216.5×` nginx) | [20261211T064543Z-22794-full-gate](results/hillclimb/runs/20261211T064543Z-22794-full-gate/report.json) |
| Quad-backend GBDT: QS `<= 32L` + 8B XGB / 16B LGB self-looping BFS + hoisted `missing_type` + `feat_bloom` + Grisu2 | Inference / JSON | 500t d6: `27.2 µs`; 3000t d6: `315.0 µs`; LGB-zero: `27.4 µs`; compile `54.6 ms` | 500t d6: **`7.39–8.66 µs` (3.1×–3.7×)**; 3000t d6: **`97.8 µs` (3.22×)**; LGB-zero: **`7.14 µs` (3.84×)**; compile **`4.8 ms` (11.4×)** | [gbdt_bench_before_after.txt](results/phase2/gbdt_bench_before_after.txt) |

## 6. Known Limitations & Bare-Metal Roadmap
- **gVisor cBPF fallback:** If a gVisor sandbox rejects `SO_ATTACH_REUSEPORT_CBPF`, packet steering falls back to kernel 4-tuple hashing; adding a userspace SPSC dispatch ring removes that risk on 48 cores.
- **Heavy tail-model sharding:** Very large models (`> 3,000` trees) currently execute on a single worker thread (`~141 µs`); intra-request tree sharding across idle sibling cores + `io_uring`/`UDP_GRO` + `AWS-LC` (512-bit VAES) are the planned bare-metal upgrades once P2-0 practice runs begin.
