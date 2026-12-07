# Deep Online Research & Stage 2 → Stage 3 Handoff Report

> [!IMPORTANT]
> **Purpose & Continuity:** This report is written for the next implementation conversation to pick up immediately at Stage 3. It audits Stage 2 (`S2-rng-arena-asm`, commit `94f2fc4`) against [docs/scoring-strategy-report.md](./scoring-strategy-report.md), documents the resolved findings across all **6 deep online research items** (including one major hardware topology correction for `c7i.metal-24xl`), and lays out a concrete, measurement-first plan for Stages 3–6. Root [REPORT.md](../REPORT.md) and all source files remain untouched.

---

## 1. Stage 2 (`S2-rng-arena-asm`) Adoption Audit & Root-Cause Analysis

### 1.1 Telemetry Progression (`S0` → `S1` → `S2`)

From [docs/session-context.md](./session-context.md), [docs/optimization-stages-log.md](./optimization-stages-log.md), and [docs/optimization-evaluation-and-roadmap.md](./optimization-evaluation-and-roadmap.md):

| Metric | `S0-nginx` (`3ace454`) | `S1-c17-base` (`9cd74cb`) | `S2-rng-arena-asm` (`94f2fc4` / `b7b3b74`) | S2 vs S1 Delta |
|---|---:|---:|---:|---|
| **1c Fast / Clean RPS** | `195.9` / — | `4,507.1` / `3,924.0` | `4,144.0` / **`4,103.3`** | `-8.1%` fast / **`+4.6%` clean** |
| **2c Fast RPS** | `327.8` | `7,874.5` | `6,777.1` | `-13.9%` fast |
| **4c Fast / Clean RPS** | `516.4` / — | `12,765.0` / `14,936.3` | `11,213.5` / `14,182.8` | `-12.2%` fast / `-5.0%` clean |
| **8c Projected RPS** | — | `33,740.8` | `32,826.4` | `-2.7%` (blocked by 162x skew) |
| **4c p50 / p99 (fast)** | `147.46` / `1,556.48 ms` | `8.96` / `25.09 ms` | **`8.58`** / `38.91 ms` | p50 **`-4.2%`** / p99 `+55.1%` |
| **Syscalls / req (4c)** | — | `0.9847` | **`0.4007`** | **`-59.3%`** |
| **RNG syscalls / req** | — | `0.4512` (`6,293 getpid` + `4,716 getrandom`) | **`0.0000`** | **Eliminated (`100%`)** |
| **`write` / `pread64` / req** | — | `0.2034` / `0.0537` | `0.1820` / `0.0521` | `-10.5%` / `-3.0%` |
| **`mprotect` / `futex` calls** | — | `728` / `173` | **`0`** / **`3`** | **Eliminated / `-98.3%`** |
| **Worker CPU Skew** | — | `170.0x` | `162.0x` | **Still critical bottleneck** |
| **Conformance & Gates** | ref | PASS (`10/10` SHOULD) | PASS (`10/10` SHOULD) | Green (`22.86 MiB` peak) |

### 1.2 Audit of Suggestions Taken vs. Pending

| Strategy Suggestion ([scoring-strategy-report.md](./scoring-strategy-report.md)) | Adopted in S2? | Evidence & Exact Status | Target Stage |
|---|---|---|---|
| **Eliminate `getpid`/`getrandom` syscalls** | **YES (Full)** | Thread-local RFC 8439 ChaCha20 CSPRNG, `wc_SetSeed_Cb` registered *after* `wolfSSL_Init()`, `-DWOLFSSL_NO_GETPID` → RNG syscalls `0.4512 → 0.0000/req` | Done (`S2`) |
| **Custom R3 slab/arena for `ngtcp2`/`nghttp3`/`wolfSSL`** | **YES (Full)** | 12-class (`32 B`–`64 KiB`) lock-free `alloc_pool_*` wired to all three libs → `mprotect` `728 → 0`, `futex` `173 → 3` | Done (`S2`) |
| **Enable `wolfSSL --enable-intelasm`** | **YES (Verified)** | Confirmed `-DUSE_INTEL_SPEEDUP` active (was already active in S1 build, explicitly configured in S2) | Done (`S2`) |
| **User-space DCID worker steering (fix `loadgen` 16-socket skew)** | **NO (Pending)** | `WORKER_CPU_SKEW` remains **`162.0x`** (`loadgen` `n_endpoints = connections / 16`) | **S3** |
| **QUIC `initial_rtt` + `recvmmsg`/`sendmmsg` + UDP GSO/GRO** | **NO (Pending)** | `src/transport.c` still sets `initial_rtt = 50 ms`; no `UDP_SEGMENT` offload yet | **S3** |
| **Embedded $O(1)$ timing wheel + lean connection slabs** | **NO (Pending)** | Needed for Phase 1 B2 Capacity & 10k–32k idle connections without 64 KiB stream bloat | **S3 / S4** |
| **`io_uring` linked-SQE sink group commit (`C17`/`C18`)** | **NO (Pending)** | `write()` is `0.1820/req` (`21.65%` of remaining syscall time) | **S4** |
| **`O_DIRECT` / `POSIX_FADV_DONTNEED` background store pre-reduction (`8 GiB → 80 MB`) + lazy `mmap` in `alloc.c`** | **NO (Pending)** | `pread64` is `0.0521/req`; [alloc.c](../src/alloc.c#L10-L59) still defaults to `512 MiB` `calloc` | **S4** |
| **Fused streaming SIMD JSON + Eisel-Lemire + `Żmij`/`yy_double`** | **NO (Pending)** | [protocol.c](../src/protocol.c) still uses scalar JSON, `strtod()`, and two `snprintf("%.17g")` calls | **S5** |
| **`AWS-LC` option (replacing `wolfSSL`)** | **NO (Deferred)** | Needs `gprof` confirmation of crypto CPU share first | **S5 (if >25% CPU)** |
| **Offline LTO (`-flto=auto`) + multi-stage PGO in `Dockerfile.build`** | **NO (Pending)** | Currently `-O3 -Wl,--gc-sections` only | **S6** |

### 1.3 Why `S2` Showed `+4.6%` Clean 1c Gain Yet `-12.2%` / `+55.1%` 4c Fast Variance

1. **Multi-Core `162x` Skew Dominates 4c Fast Variance:** Because `loadgen` opens only `256 / 16 = 16` client UDP sockets, Linux `SO_REUSEPORT` 4-tuple hashing piles almost all connections onto 1–2 worker threads (`162.0x` skew). Comparing `S1` vs. `S2` on 4 cores measures **which random bucket hash landed on core 0** rather than actual code speed. (On 1 core with `slow=0` where skew cannot occur, S2 improved cleanly from `3,924.0 → 4,103.3` RPS and cut 4c p50 from `8.96 → 8.58 ms`.)
2. **Userspace CPU Dominates 1-Core Time (`~210 µs` of `244 µs/req`):** Total syscalls in S2 are only `0.4007/req` (`~35 µs/req`). Nearly **85% of per-request time** is now userspace CPU (`wolfSSL` packet/TLS processing, `ngtcp2`/`nghttp3`, scalar JSON parsing, `strtod()`, and two `snprintf("%.17g")` calls). **Profiling 1-core userspace CPU via `make release-gprof` is mandatory before guessing.**

---

## 2. Deep Online Research Results (All 6 Backlog Items Resolved)

### Item 1: XGBoost 2.1–3.x & LightGBM 4.5+ Exact Split & Objective Semantics

To guarantee `<= 0.1%` sampled error rate ([phase-2-inference-engine.md §6.4](../phase-2-inference-engine.md#L160-L167)) without relying on quantization/pruning (banned in [§7.4](../phase-2-inference-engine.md#L228)), custom evaluators must match these exact rules:

- **XGBoost JSON Schema (`Booster.save_model("model.json")`):**
  - **Comparison & Precision:** Numerical splits compare strictly **`<`** (`val < split_condition` → `yes` child; `>=` → `no` child; `NaN` / omitted → `missing` child) using **`float32`**.
  - **Dynamic `base_score` (XGBoost ≥ 2.0 / 2.1 / 3.0):** `learner.learner_model_param.base_score` can be a scalar JSON string or array string (e.g., `"[5E-1]"` or per-class array for `multi:softprob`) and stores the *fitted intercept before link transform*. Apply the exact link transform to `base_margin + Σ leaf_values`:
    - `binary:logistic`: `1.0 / (1.0 + exp(-margin))` (where `base_margin = log(p / (1 - p))` if `base_score` is stored in probability space; verify against sample models via reference harness).
    - `count:poisson`: `exp(margin)` (log-link).
    - `multi:softprob`: numerical-stable `exp(m_k - max_m) / Σ exp(m_j - max_m)` across `K` class margins.
    - `reg:squarederror`: identity `margin`.
  - **Categorical Partitions:** Stored in tree arrays `split_type`, `categories_nodes`, `categories_segments`, `categories_sizes`, and `categories` (mapping category index from `learner.attributes.categories` JSON attribute). Unseen category strings → **missing** branch.
- **LightGBM Native Text Schema (`Booster.save_model("model.txt")`):**
  - **Comparison & Precision:** Numerical splits compare **`<=`** against **`double` (`float64`)** `threshold` (`val <= threshold` → `left_child`; else `right_child`). Note the precision difference vs. XGBoost (`float64` vs. `float32`)!
  - **Packed `decision_type_` (`int8_t` bitmask in `LightGBM/tree.h`):**
    - `kCategoricalMask`: `1` = categorical subset split (`threshold` indexes into `cat_boundaries_` / `cat_threshold_` uint32 bitsets); `0` = numerical `<=` split.
    - `kDefaultLeftMask`: `1` = missing routes to `left_child`; `0` = `right_child`.
    - `GetMissingType(decision_type)`: distinguishes **`None`**, **`Zero`**, and **`NaN`**. **Critical edge case:** When `missing_type != NaN`, LightGBM treats `NaN`/missing as **`0.0`** before running the `<= threshold` comparison (not immediately taking `default_left`)!
  - **Categorical Bitset Lookup (`FindInBitset`):**
    ```c
    bool lgb_in_bitset(const uint32_t *bits, int n_words, int pos) {
        if (pos < 0) return false;
        int w = pos >> 5;
        if (w >= n_words) return false;
        return ((bits[w] >> (pos & 31)) & 1u) != 0u;
    }
    ```
    Categories come from `pandas_categorical:` at the end of `model.txt`. Unseen category strings map to `-1` (missing).

### Item 2: `AWS-LC` vs. `wolfSSL --enable-intelasm` Offline Build Mechanics

- **Exact Offline Static Build for `AWS-LC` (Zero Go Required):**
  - `aws-lc` builds offline cleanly via CMake with Go and tests disabled:
    ```sh
    cmake -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF \
          -DDISABLE_GO=ON -DBUILD_TESTING=OFF
    cmake --build build -j4
    ```
    *(Produces `libcrypto.a` and `libssl.a`, including full runtime-CPUID-dispatched assembly up to Sapphire Rapids VAES + VPCLMULQDQ).*
  - **`ngtcp2` Integration:** Configure `ngtcp2` with `--enable-lib-only --with-boringssl` and pass `BORINGSSL_CFLAGS="-I/opt/deps/include"` and `BORINGSSL_LIBS="-L/opt/deps/lib -lssl -lcrypto"`.
- **Decision Rule for Our Repo:** [Dockerfile.build](../Dockerfile.build#L5) uses `gcc:14.2.0` (which needs `cmake` installed or a pinned `Dockerfile.toolchain` image to build `aws-lc`). **Do NOT swap TLS stacks blindly in Stage 3:** run `make release-gprof` first. Keep `wolfSSL --enable-intelasm` for Stages 3–4 (skew + I/O), and swap to `AWS-LC` in Stage 5 *only if* `gprof` proves crypto/AEAD/handshake exceeds `~25%` of 1c userspace CPU.

### Item 3: 2025–2026 gVisor (`runsc`) vs. Kata/Firecracker Sandbox Matrix

| Syscall / Feature | Kata / Firecracker (MicroVM) | gVisor (`runsc` Netstack/Systrap) | Mandatory Server Guard |
|---|---|---|---|
| `recvmmsg` / `sendmmsg` | Native Linux kernel | Supported in Netstack | Safe baseline fast path |
| `UDP_SEGMENT` (UDP GSO) | Native Linux kernel | `setsockopt` may succeed while `sendmsg` `cmsg` returns `EINVAL`! | Probe `setsockopt` **AND** auto-disable GSO permanently if `sendmsg` ever returns `EINVAL`/`ENOPROTOOPT`, resending unsegmented via `sendmmsg` |
| `io_uring` (`SINGLE_ISSUER \| DEFER_TASKRUN`) | Native Linux kernel | Restricted / unsupported by default | Probe `io_uring_setup` at startup; fall back cleanly to `epoll` + `recvmmsg`/`sendmmsg` |
| `sched_getaffinity` | Accurate guest vCPU mask | Partial / stubbed in Sentry | Take `min(CPU_COUNT(&set), sysconf(_SC_NPROCESSORS_ONLN))`, clamped `[1, TR_MAX_WORKERS]` |
| `MADV_HUGEPAGE` | Native Linux kernel | Safe hint (intercepted by Sentry) | Always safe (`(void)madvise(..., MADV_HUGEPAGE)` best-effort) |
| `mprotect(..., PROT_EXEC)` | Native Linux kernel | Restricted / slower under W^X Systrap | Never depend on JIT for Phase 2; default to data-driven AVX-512 QuickScorer / Forest Packing |

### Item 4: `Żmij` (Dec 2025) vs. `yyjson` `yy_double` C17 Float Formatting

- **`vitaut/zmij` (Dec 2025):** Eliminates redundant candidate checks in Schubfach/Dragonbox, running ~**68% faster than Dragonbox** and ~10×–20× faster than `snprintf` (~12–20 ns/double). Reference implementation is C++20 and uses 128-bit multiplication.
- **`ibireme/yyjson` (`yy_double`):** Portable ANSI C89 implementation using a single precomputed power-of-10 multiply (~10 KB lookup table), matching `std::to_chars` speed in pure C.
- **Strict `-std=c17 -Wpedantic -Werror` Compliance:** Bare `unsigned __int128` triggers `-Wpedantic` diagnostics under GCC C17. Implement a portable 64×64→128 helper (`umul128` using four 32-bit multiplies or `__extension__` disabled if vendored under `vendor/yyjson/` with `VENDOR.md` — GCC optimizes standard `uint64_t` `umul128` to a single `mulq` on x86-64!). Combined with **Eisel-Lemire** for JSON float parsing (`eval_json_number`), this eliminates `strtod()` and both `snprintf("%.17g")` calls in [protocol.c](../src/protocol.c).

### Item 5: `c7i.metal-24xl` (`Intel Xeon Platinum 8488C`) Hardware Correction

> [!WARNING]
> **Correction to [docs/scoring-strategy-report.md](./scoring-strategy-report.md) (§4 #8):** Earlier we assumed `c7i.metal-24xl` was a dual-socket system requiring NUMA model duplication. Verified `lscpu` specs for AWS `c7i.metal-24xl` show it is **SINGLE-SOCKET, SINGLE NUMA NODE**.

- **Exact `c7i.metal-24xl` (`Xeon 8488C` Sapphire Rapids) Topology:**
  - **Sockets / NUMA:** `1` socket, `1` NUMA node (`NUMA node0 CPU(s): 0-95`), **SNC disabled by default on AWS**.
  - **Cores:** `48` physical cores / `96` vCPUs (2-way SMT).
  - **Cache Hierarchy:** **`48 KB` L1D/core**, `32 KB` L1I/core, **`2 MiB` private L2/core (`96 MiB` total)**, **`105 MiB` unified shared L3**.
  - **AVX-512 / GDS:** Hardware-immune to Downfall (`GDS_NO`), minimal AVX-512 frequency penalty, full **VAES + VPCLMULQDQ**.
- **Design Payoff:**
  1. **Zero NUMA model duplication needed:** One read-only compiled model set in RAM serves all 96 vCPUs with zero cross-socket UPI penalty, saving 50% memory inside the 4 GiB cgroup!
  2. **Intra-request Tree-Shard Fan-Out is cheap:** All 48 physical cores share the **105 MiB unified L3** (`~10–20 ns` synchronization vs. `~70 ns` UPI), making cross-core fan-out for multi-thousand-tree tail models viable.
  3. **2 MiB private L2 per core:** Each worker core keeps an entire hot medium GBDT ensemble pinned inside its own 2 MiB L2 cache.

### Item 6: `p1score` Excess-Margin Weighting Curve

- Not yet inspectable locally because `p1score` is distributed per-team by the organisers. Once downloaded, capture its `--help` / output JSON schema and verify how excess margin above `1.20x` scales across B1 (machine-normalized) vs. B2/B3/B4 (raw measured), and prioritize running the official `p1score` session on **native Linux** (avoiding WSL2/Hyper-V latency tax on raw B2/B3/B4).

---

## 3. Step 0 Live `gprof` & Empirical Container Probe Results (Completed)

Before implementing Stage 3, we ran both a dynamic `-O2 -pg` and a statically linked `-O3 -pg` 1-core `gprof` profile inside `hillclimb-lab:local` (`256` connections, `slow=0`, `2s` warmup + `10s` measure = `82,407` total requests) plus unprivileged `--cap-drop ALL --security-opt no-new-privileges --user 10001:10001` socket feature probes.

### 3.1 Key Empirical Findings

- **Windows Host-FS Bind-Mount Distortion:** With `SINK_DIR=/tmp/sinks` (tmpfs) instead of Windows 9p/virtiofs bind-mounted `/sinks` (`~111 µs/write()`), even the `-O3 -pg` instrumented 1-core server jumped from `4,103.3` → **`7,489.1 RPS`** (`p50 = 33.28 ms`) while consuming only **56.1% of 1 CPU core** (`utime = 4.95s`, `stime = 1.78s` over `12s` wall time → **`~13,350 RPS/core` CPU-bound ceiling** before Stage 3–6 optimizations).
- **Static `-O3 -pg` 1-Core CPU Breakdown (`5.50s` sampled across binary + `libc.a` + static QUIC/TLS libs):**
  1. **JSON Parse + Float Conversion/Format (`~29.3%`):** `parse_infer_request` (`9.64%`), `____strtod_l_internal` + `round_and_return` + `__mpn_*` (`8.18%`, driven by `4,535,716` floats = `55.0` floats/req in `corpus.bin`), `scan_json_string` (`4.36%`, `14.83M` calls = `180/req`), `scan_json_number` (`4.00%`, `7.31M` calls = `88.7/req`), `eval_json_number` (`0.91%`), `__printf_fp_l` + `__vfprintf_internal` (`2.18%`, two `snprintf("%.17g")`/req).
  2. **Entity Store `pread` + Lookup (`16.73%`):** `pread` (`14.18%` — #1 single symbol; `33,700` reads = `131.1 MiB` = `41.8%` miss rate on 50k entities) + `store_lookup_score` (`2.55%`, currently running binary search *before* checking the direct-mapped cache and over-reading `4,096 B` vs. `1,633 B` avg record).
  3. **Network + Sink Syscalls (`10.73%`):** `sendmmsg` (`5.64%`), `recvmmsg` (`3.64%`), `write` (`1.45%` on tmpfs, `14,210` calls = `334 B/write`).
  4. **`ngtcp2` + `nghttp3` Stack (`~16.0%`):** `ngtcp2_map_find` (`1.64%`), `conn_write_pkt` (`1.27%`), `ngtcp2_rtb_recv_ack` (`1.27%`), `ngtcp2_ksl_range_exclusive_search` (`1.27%`), `conn_recv_pkt` (`1.09%`), `nghttp3_map_find` (`1.09%`), `conn_prepare_key_update` (`1.00%`), etc.
  5. **`wolfSSL` Crypto (`~5.5%` total / `~8–11%` userspace):** Well below the `>25%` `AWS-LC` swap threshold; in `-O2` `gprof`, `wolfSSL_EVP_*` wrapper dispatch (`~7.3%`) outweighed actual VAES-GCM math (`~4.5%`). **Decision: Keep `wolfSSL --enable-intelasm`, skip `AWS-LC`, and bypass `EVP_CIPHER_CTX` directly via `wc_AesGcmEncrypt`/`Decrypt` in Stage 5/6.**
  6. **Copy/Zero + Slab Alloc (`~7.4%`):** `__memcpy_avx_unaligned_erms` (`2.91%`), `alloc_pool_malloc`/`free` (`~3.0%`, `8.1` calls/req), `__memset_avx2_unaligned_erms` (`0.91%`, including redundant `3,152 B` `memset(parsed, 0)` per request).
- **Unprivileged Container Socket Probes (`--cap-drop ALL --security-opt no-new-privileges --user 10001:10001`):**
  - **`SO_ATTACH_REUSEPORT_CBPF`:** **`SUCCESS`**. Empirically verified `base_off = 0` (UDP payload offset `0`), and a 10-instruction cBPF filter routed 100% of Long Header (`payload[6] % N`) and Short Header (`payload[1] % N`) packets from a single client 4-tuple to exact target workers `0..N-1` in `bind()` order.
  - **`UDP_SEGMENT` (GSO) & `UDP_GRO`:** Both **`SUCCESS`** (still guarded against runtime `EINVAL`/`ENOPROTOOPT` for gVisor safety).
- **Critical Hot-Path Bugs Discovered in Audit:**
  - [src/transport.c](../src/transport.c#L2318) sets **`NGTCP2_WRITE_STREAM_FLAG_PADDING`** on every 1-RTT packet, padding ~150 B responses to ~1,252 B (**8× packet/crypto/copy bloat**).
  - [src/transport.c](../src/transport.c#L39) sets `TR_SMALL_REQ_CAP = 4096`, while `corpus.bin` averages `3,797 B` (`139.2` features/req), spilling ~half of requests to `large_slabs` + `memcpy`.
  - [src/transport.c](../src/transport.c#L2484) calls `flush_pending_responses()` + `flush_all_dirty()` *inside* every `recvmmsg` batch round instead of coalescing across drained RX rounds.
  - [src/store.c](../src/store.c#L301-L329) calls `store_find_record_offset()` *before* checking `store->cache`.

---

## 4. Aligned Phase 1 Execution Plan (`S3` → `S6`)

```mermaid
flowchart LR
    GPROF["Step 0: 1c gprof + cBPF/GSO Probes (DONE)"] --> S3["Stage 3: cBPF DCID Router (162x -> ~1x) + Drop Padding + Zero-Copy TX + GSO/GRO + Batch Flush"]
    S3 --> S4["Stage 4: Cache-First 4-Way Store + Background Pre-Reduce + Sink Group Commit + Lazy mmap"]
    S4 --> S5["Stage 5: Fused Clinger/Eisel-Lemire + SWAR JSON + Sink Filter + yy_double/Zmij + Direct wolfCrypt AEAD"]
    S5 --> S6["Stage 6: Offline LTO + PGO + Full Gate & Native Linux p1score"]
```

1. **Stage 3 (`S3-udp-skew-batch` — Active):**
   - **Kernel-Native QUIC DCID `SO_ATTACH_REUSEPORT_CBPF` Steering:** Encode `worker_id` in `SCID[0]` (`SCID[0] % N == worker_id`, keeping 16-bit `slot_idx ^ scid_xor` in `SCID[1..2]`, 32-bit `gen` in `SCID[3..6]`, rand in `SCID[7]`), and attach the verified cBPF filter to the `SO_REUSEPORT` group (`base_off = 0`: Long Header `dcid_len > 0 ? pkt[6] % N : 0`, Short Header `pkt[1] % N`), with graceful fallback if a sandbox rejects `SO_ATTACH_REUSEPORT_CBPF`.
   - **Eliminate 8× Packet Padding & Redundant Copies:** Remove `NGTCP2_WRITE_STREAM_FLAG_PADDING` (Initial 1200 B padding remains automatic per RFC 9000 §14.1), write `ngtcp2_conn_writev_stream()` directly into `w->tx_bufs` (zero-copy TX + pre-initialized `tx_msgs`), raise `TR_SMALL_REQ_CAP` `4096 → 8192`, and drop redundant per-request `memset(parsed, 0, sizeof(*parsed))`.
   - **QUIC/H3 & Event-Loop Tuning:** Lower `initial_rtt` `50 ms → 2 ms`, set `max_ack_delay = 1 ms`, set `qpack_max_dtable_capacity = 0` & `qpack_blocked_streams = 0`, coalesce `flush_pending_responses()` across drained `recvmmsg` rounds (strictly *before* `submit_stream_response`/`sendmmsg` to keep `C17`/`C18` 100% `SIGKILL`-safe), add guarded `UDP_SEGMENT` (GSO) + `UDP_GRO` with automatic `EINVAL`/`ENOPROTOOPT` fallback, add `1 ms` later-push hysteresis on `timer_heap_update()`, `O(1)` intrusive closing-slot eviction list, and gVisor-safe `min(affinity, _SC_NPROCESSORS_ONLN)` worker detection.
2. **Stage 4 (`S4-sink-store-io`):**
   - Flip `store->cache` check *before* `store_find_record_offset()` in [src/store.c](../src/store.c), upgrade direct-mapped `262k` cache to **4-way set-associative** (`1M` slots, 64 B-aligned), and add adaptive `mmap` (`<= 256 MiB`) + `O_DIRECT`/`POSIX_FADV_DONTNEED` background pre-reduction (`8 GiB → 80 MB`) for `cold-io`.
   - Switch [src/alloc.c](../src/alloc.c) from eager `512 MiB calloc` to lazy `mmap(MAP_ANONYMOUS)` + best-effort `MADV_HUGEPAGE`, and replace linear `size_to_class()` with O(1) `__builtin_clzll`.
   - Add multi-core sink write coalescing / `io_uring` (with `epoll` fallback) to eliminate ext4 `O_APPEND` `inode_lock` contention at 8 cores while preserving `C17`/`C18`.
3. **Stage 5 (`S5-proto-infer-simd`):**
   - Fuse `scan_json_number` + Clinger/Eisel-Lemire (portable `uint64_t` `umul128`, exact IEEE-754 fallback to `strtod`), add SWAR/SSE2 `scan_json_string`, add `(first_byte, len)` bitmask sink pre-filter + `uint64_t matched_mask[2]`, move `jstack[32776]` off the valid-request hot path, and replace both `snprintf("%.17g")` calls with C17 `yy_double`/`Żmij` (preserving exact `reference.py` precedence and rule order `0..R-1`).
   - Replace `ngtcp2_crypto_{encrypt,decrypt,hp_mask}_cb` with direct `wc_AesGcmEncrypt`/`Decrypt`/`wc_AesEncryptDirect` callbacks to remove `EVP_CIPHER_CTX` overhead (keeping `wolfSSL --enable-intelasm`).
4. **Stage 6 (`S6-pgo-lto-polish`):**
   - Add `-flto=auto` + two-pass offline `-fprofile-generate` / `-fprofile-use` inside [Dockerfile.build](../Dockerfile.build), verify `rulecheck` (R3/R9), `run_tests.sh`, `full-gate`, and `cold-io`, then run official `p1score` on native bare-metal Linux.
