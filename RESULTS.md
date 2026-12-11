# Results

## Machine
- **Local development & profiling host:** Windows 11 + Docker Desktop (WSL 2 Linux kernel, x86-64, AVX2/BMI2/FMA, 4 GiB server cgroup, pinned server cores `0`/`0-1`/`0-3`, isolated loadgen cores).
- **Bare-metal practice host (`c7i.metal-24xl`):** *(To be pasted from Day P2-0 practice runs.)*

## Commands
```bash
# Phase 1 full qualification gate (conformance, slow clients C12, 60 KiB bodies, SIGKILL C18, 1/2/4c vs nginx)
wsl bash tests/hillclimb/run_hillclimb.sh full-gate

# Phase 1 scaled-physics cold entity-store I/O benchmark (1M entities ~1.63 GiB in 1 GiB cgroup)
wsl bash tests/hillclimb/run_hillclimb.sh cold-io

# Phase 2 static analysis, 12-suite exact parity tests (<1e-11), and GBDT + JSON microbenchmark
wsl bash -c "make analyze && \
  gcc -O3 -march=x86-64-v3 -DNDEBUG -std=c17 -Wall -Wextra -Werror -Iinclude \
      src/alloc.c src/protocol.c src/gbdt_eval.c src/gbdt_parse.c src/gbdt_json.c tests/test_gbdt.c -pthread -lm -o /tmp/test_gbdt && /tmp/test_gbdt && \
  gcc -O3 -march=x86-64-v3 -DNDEBUG -std=c17 -Wall -Wextra -Werror -Iinclude \
      src/alloc.c src/protocol.c src/gbdt_eval.c src/gbdt_parse.c src/gbdt_json.c tests/bench_gbdt.c -pthread -lm -o /tmp/bench_gbdt && /tmp/bench_gbdt"
```

## Runs — Phase 1 HTTP/3 Front-End (256 Closed-Loop Conns + 64 Slow + 20/s Legacy)

| Run | Commit | 1c / 2c / 4c Throughput (RPS) | 1c / 2c / 4c p50 (ms) | 1c / 2c / 4c p99 (ms) | Composite vs Nginx | Raw Output |
|---|---|---|---|---|---|---|
| Stock `nginx` baseline | `3ace454` | `164.9 / 288.0 / 435.6` | `294.9 / 421.9 / 290.8` | `3407.9 / 3801.1 / 3276.8` | `1.00×` | [20261209T083237Z-21111-full-gate](results/hillclimb/runs/20261209T083237Z-21111-full-gate/baseline-4c.json) |
| S1 Initial C17 H3 server | `9cd74cb` | `4,507 / 7,875 / 12,765` | `27.39 / 14.59 / 8.96` | `64.51 / 41.47 / 25.09` | `24.68` | [20261207T122913Z-212-fast](results/hillclimb/runs/20261207T122913Z-212-fast/report.json) |
| S9 MPSC flat-combining sinks | `4b45456` | `32,447 / 35,558 / 36,783` | `7.68 / 7.55 / 7.04` | `10.50 / 11.26 / 11.26` | `129.01` | [20261209T083237Z-21111-full-gate](results/hillclimb/runs/20261209T083237Z-21111-full-gate/report.json) |
| S11 `munmap` slab regression *(reverted)* | `d761672` | `18,657 / 20,057 / 17,528` | `13.06 / 11.52 / 13.31` | `30.21 / 33.79 / 35.33` | `57.61` (`-55.3%`) | [20261210T110850Z-635-full-gate](results/hillclimb/runs/20261210T110850Z-635-full-gate/report.json) |
| S12 Zero-syscall slabs + AVX2 cold-store (`full-gate`) | `5fa79f8` | **`35,706`** / `33,406` / `34,354` | **`6.98`** / `7.87` / `7.36` | `10.50` / `12.03` / `12.29` | `126.96` (`216.5×` 1c) | [20261211T064543Z-22794-full-gate](results/hillclimb/runs/20261211T064543Z-22794-full-gate/report.json) |
| S12 Hybrid local-FS + flat-combining (`cold-io`, 1M/1 GiB) | `5fa79f8` | **`7,901 / 13,303 / 11,541`** | **`14.72 / 8.83 / 10.62`** | **`32.77 / 22.53 / 19.20`** | **`41.47` (`+11.7%` best)** | [20261211T062907Z-791-cold-io](results/hillclimb/runs/20261211T062907Z-791-cold-io/report.json) |

## Runs — Phase 2 GBDT Engine & JSON Microbenchmarks (Exact `< 1e-11` Parity)

| Workload | Baseline | Iter 2 (8B XGB + Hoist) | **Iter 4 (Sprint 3: All-Backend Sharding + BFS Cat + JSON)** | Total Speedup | Raw Output |
|---|---:|---:|---:|---:|---|
| `xgb-small-100t-d5` (binary, 1c) | `2.66 µs` (`376k`/c) | `2.61 µs` | **`1.76 µs` (`568.4k` RPS/c)** | **`1.51×`** | [gbdt_bench_before_after.txt](results/phase2/gbdt_bench_before_after.txt) |
| `xgb-med-500t-d6` (binary, 1c) | `27.21 µs` (`36.8k`/c) | `8.66 µs` | **`7.63 µs` (`131.1k` RPS/c)** | **`3.57×`** | [gbdt_bench_before_after.txt](results/phase2/gbdt_bench_before_after.txt) |
| `xgb-heavy-3000t-d6` (5-class, 1c / 4t) | `314.98 µs` (`3.2k`/c) | `97.80 µs` | **`99.20 µs` (1c) / `14.87 µs` (4t)** | **`3.18×` / `21.2×`** | [gbdt_bench_before_after.txt](results/phase2/gbdt_bench_before_after.txt) |
| `lgb-3000t-d5` (default 31–32L, 1c / 4t) | `175.41 µs` / `186.56 µs` | `186.56 µs` | **`95.76 µs` (1c) / `11.25 µs` (4t)** | **`1.83×` / `16.6×`** | [gbdt_bench_before_after.txt](results/phase2/gbdt_bench_before_after.txt) |
| `lgb-med-500t-d6` (binary, 1c) | `26.99 µs` (`37.1k`/c) | `7.39 µs` | **`7.07 µs` (`141.4k` RPS/c)** | **`3.82×`** | [gbdt_bench_before_after.txt](results/phase2/gbdt_bench_before_after.txt) |
| `lgb-heavy-3000t-d6` (5-class, 1c / 4t) | `299.93 µs` (`3.3k`/c) | `132.51 µs` | **`118.91 µs` (1c) / `16.75 µs` (4t)** | **`2.52×` / `17.9×`** | [gbdt_bench_before_after.txt](results/phase2/gbdt_bench_before_after.txt) |
| `lgb-cat-2000t-d6` (categorical, 1c / 4t) | `86.02 µs` / `82.53 µs` | `82.53 µs` | **`89.70 µs` (1c) / `13.17 µs` (4t)** | **`6.27×` (4t)** | [gbdt_bench_before_after.txt](results/phase2/gbdt_bench_before_after.txt) |
| `lgb-deep-500t-d8` (binary, 1c) | `32.64 µs` (`30.6k`/c) | `11.80 µs` | **`10.86 µs` (`92.1k` RPS/c)** | **`3.01×`** | [gbdt_bench_before_after.txt](results/phase2/gbdt_bench_before_after.txt) |
| `lgb-zero-500t-d6-sp25` (25% zeros, 1c) | `27.43 µs` (`36.5k`/c) | `7.73 µs` | **`7.59 µs` (`131.8k` RPS/c)** | **`3.61×`** | [gbdt_bench_before_after.txt](results/phase2/gbdt_bench_before_after.txt) |
| `json-2000f-90pct-unused` (50.5 KB) | `60.54 µs` (Iter 2) | `60.54 µs` | **`37.22 µs` (`1.36 GB/s`), `fmt32c 1.39 µs`** | **`1.63×`** | [gbdt_bench_before_after.txt](results/phase2/gbdt_bench_before_after.txt) |

## Practice Runs on the Benchmark Host
*(To be populated from Day P2-0 `benchmark` issue results on `c7i.metal-24xl`.)*

## What Moved the Numbers
- **Transport & Crypto (S1–S8):** cBPF DCID steering eliminated `170×` worker skew (`→ 1.11×`); thread-local ChaCha20 RNG eliminated `45.8%` `getrandom` syscalls; direct wolfCrypt AEAD + AVX2/SWAR JSON lifted 2-core clean tmpfs throughput to `111.7k RPS` (`p99 = 4.35 ms`).
- **Allocator & Cold Store (S11 → S12):** Reverting hot-path `mmap`/`munmap` reclamation eliminated TLB shootdown IPIs (`+2×` recovery from `57.61 → 126.96`); adaptive-shift prefix index + 2 MiB AVX2 pre-reducer cut `cold-io` `pread64` syscalls by `6.2×` (`+11.7%` new best).
- **Phase 2 Tree Evaluator:** Measuring QuickScorer on depth-6 3,000-tree ensembles revealed L2/L3 bandwidth saturation (`4.55 MiB` of 24 B entries). Switching `> 32`-leaf numeric trees to **16-byte BFS 8-way interleaved branchless `cmov` traversal** cut memory traffic by `~8×`, yielding **1.8×–2.54×** inference speedups and **9.4×** faster model compilation with `< 1e-11` exact parity.
