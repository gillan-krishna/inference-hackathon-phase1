# Technical Report — Phase 1 HTTP/3 Inference Front-End

## Machine
- **Local development host:** Windows 11 + Docker Desktop (WSL 2 Linux kernel, x86-64, 4 GiB server cgroup, pinned server cores `0`/`0-1`/`0-3`, isolated loadgen cores).
- **Official `p1score check` profile:** *(Paste exact `p1score check` output here before tagging `phase1-submission`.)*

## Architecture
The server is a single static C17 ELF64 binary (`server-linux-amd64`, ~5.4 MiB) built offline (`FROM scratch`) with zero warnings (`-Werror`) and strict R3/R9 compliance (`rulecheck` PASS).
- **Vendored dependencies (`dependencies/`):** `ngtcp2` (QUIC v1), `nghttp3` (HTTP/3), and `wolfSSL` (TLS 1.3 + AES-NI/intelasm crypto), statically linked with cross-library LTO (`-flto=auto`) and `--gc-sections`.
- **Our code (`src/`, `include/`):**
  - `src/alloc.c` (R3 single allocation file): single lazy `MAP_PRIVATE | MAP_ANONYMOUS` arena with `MADV_HUGEPAGE` and per-thread lock-free 36-class quarter-step LIFO slab pools (`32 B–64 KiB`, `≤ 12.5%` waste), wired to `wolfSSL`, `ngtcp2`, and `nghttp3`.
  - `src/transport.c`: one worker thread pinned per affinity CPU (`sched_getaffinity`), `SO_REUSEPORT` with kernel cBPF QUIC DCID steering (`SCID[0] % N`), `epoll` + `recvmmsg`/`sendmmsg` (batch 128) + `UDP_SEGMENT` GSO, direct `wc_AesGcmEncrypt`/`Decrypt` & `wc_AesEncryptDirect` callbacks, zero-syscall thread-local ChaCha20 CSPRNG, and no TCP listener (legacy TCP/TLS/HTTP/1.1/h2/h3-29/draft-QUIC all refused).
  - `src/protocol.c`: compact key-order fast path, runtime-dispatched AVX2 fused key+string scanner, SWAR/Clinger numeric parser, 4096-bit blocked L1 Bloom filter for sink rules, and Grisu2 float formatter.
  - `src/store.c`: adaptive-shift prefix index + 64 B 3-way set-associative lock-free score cache + background 2 MiB sequential AVX2 pre-reducer with `POSIX_FADV_SEQUENTIAL` and sliding `POSIX_FADV_DONTNEED`.
  - `src/sink.c`: per-worker batched sink buffers flushed before response submission (C18 `SIGKILL`-safe), using lock-free atomic `O_APPEND` on local Linux filesystems (`ext4`/`tmpfs`/`xfs`/`btrfs`/`overlayfs`) and lock-free MPSC leader-handoff flat-combining group commit on non-local mounts (9p/virtiofs/FUSE).

## Optimisations Applied

| Optimisation | Why | Before (1c / 2c / 4c RPS; p99) | After (1c / 2c / 4c RPS; p99) | Raw Output |
|---|---|---|---|---|
| **S0 → S1:** Static C17 `ngtcp2`+`nghttp3`+`wolfSSL` baseline vs stock `nginx` | Replace `njs`/nginx overhead with compiled zero-copy C17 | `196 / 328 / 516` (`1556 ms`) | `4,507 / 7,875 / 12,765` (`25.1 ms`) | [20261207T122913Z-212-fast](results/hillclimb/runs/20261207T122913Z-212-fast/report.json) |
| **S2–S3:** Zero-syscall ChaCha20 RNG, R3 slab arena, cBPF DCID steering, drop 1-RTT padding, GSO | `getrandom` was 45.8% of syscalls; `SO_REUSEPORT` skew was 170× | Skew `170×`; `0.985` sys/req; `4.5k / 7.9k / 12.8k` | Skew `1.11×`; `0.327` sys/req; `7,593 / 12,024 / 13,759` (`15.4 ms`) | [20261207T173751Z-273-fast](results/hillclimb/runs/20261207T173751Z-273-fast/report.json) |
| **S4:** Cache-first entity store + sliding-window pre-reducer + `MADV_HUGEPAGE` + sink `dirty_mask` | Eliminate per-request `pread64` and page-cache thrashing | `pread64 = 0.054/req`; `7.6k / 12.0k / 13.8k` | `pread64 = 0.0/req`; `14,409 / 19,016 / 20,117` (`9.1 ms`) | [20261207T180558Z-873-fast](results/hillclimb/runs/20261207T180558Z-873-fast/report.json) |
| **S5–S8:** AVX2 fused JSON scan, SWAR numbers, 4096-bit sink Bloom, Grisu2, direct wolfCrypt AEAD, LTO | JSON parsing & EVP wrapper dominated CPU | `14.4k / 19.0k / 20.1k`; tmpfs `57.6k` (2c) | `19,834 / 23,290 / 18,957`; tmpfs `109.8k` (2c, `4.35 ms`) | [20261208T041838Z-1001-fast](results/hillclimb/runs/20261208T041838Z-1001-fast/report.json) |
| **S9:** Lock-free MPSC flat-combining sink group commit (full-gate, 200k entities, C12+C18) | Reduce per-sink `write`/`futex` contention on 2c/4c | `101.66` composite (`0.122` write/req) | `129.01` composite (`32.4k / 35.6k / 36.8k`, `11.3 ms`, C18 `0/105,615` err) | [20261209T083237Z-21111-full-gate](results/hillclimb/runs/20261209T083237Z-21111-full-gate/report.json) |
| **S12 (Cold-I/O & 1c polish):** Adaptive prefix index, 2 MiB AVX2 pre-reducer, 36-class arena slabs, hybrid local-FS + flat-combining sinks | Scale to 6–8 GiB cold stores and cut RSS | Cold-io `6.6k / 9.6k / 11.1k` (`0.031` pread/req); 1c full-gate `32.4k`, RSS `132.6 MiB` | Cold-io `7.9k / 13.3k / 11.5k` (`0.0076` pread/req, `+11.7%`); 1c full-gate `35.7k` (`216.5×` nginx, `6.98 ms` p50), RSS `85.9 MiB` | [20261211T062907Z-791-cold-io](results/hillclimb/runs/20261211T062907Z-791-cold-io/report.json), [20261211T064543Z-22794-full-gate](results/hillclimb/runs/20261211T064543Z-22794-full-gate/report.json) |

All stage-by-stage measurements are logged in [stage_metrics.csv](results/stages/stage_metrics.csv).

## What Did Not Work
- **Hot-path `mmap`/`munmap` slab reclamation (S11):** Reclaiming `>= 1280 B` spans via `munmap` triggered 491 `mmap` + 210 `munmap` syscalls and cross-core TLB shootdown IPIs, cutting full-gate composite by **-55.3%** (`129.01` → `57.61`) and clean-tmpfs 2c RPS by **-54.7%** ([20261210T110850Z-635-full-gate](results/hillclimb/runs/20261210T110850Z-635-full-gate/report.json)). Reverted to pure arena-backed 36-class LIFO slabs with `MADV_HUGEPAGE`.
- **Aggressive 1c flush threshold (`64`) & `2 ms` `initial_rtt`:** Quadrupled sink `write()` frequency on 1 core and caused spurious PTOs, dropping 1c RPS from `35.7k` → `25.1k` ([20261211T063526Z-1946-full-gate](results/hillclimb/runs/20261211T063526Z-1946-full-gate/report.json)). Restoring `256` batch threshold and `15 ms`/`5 ms` RTT/ACK delay recovered 1c to `35.7k RPS`.
- **Per-sink `pthread_mutex_t` on 9p/virtiofs (S10):** Replacing flat combining raised `futex` from `0.039` → `0.064`/req on 2c/4c; restored flat combining as the non-local-FS path while keeping local Linux FS lock-free.

## Known Limitations & What Changes for Phase 2
- **Limitations:** On a cold 8 GiB store on a slow disk, lookups arriving before background pre-reduction completes still perform synchronous `pread64` on the worker thread; local 4-core WSL scaling is bounded by loadgen CPU sharing and 9p sink latency rather than server CPU (clean tmpfs reaches `111.7k RPS` on 2 cores).
- **Phase 2 (`c7i.metal-24xl`, 48c/96t):** Keep the static HTTP/3/QUIC/R3 foundation; drop entity-store/sink paths; add `io_uring` + `UDP_GRO` + SPSC fallback ring (for gVisor where cBPF may be unavailable); replace the stub sum with selective per-model MPH JSON extraction and a lossless dual-backend GBDT compiler (AVX-512 BlockWise QuickScorer for ≤64-leaf trees + cache-line-aligned Eytzinger `BLOCKSET` with intra-request tree sharding for heavy tail models).
