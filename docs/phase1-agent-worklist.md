# Phase 1 Agent Handoff & Prioritized Worklist

> **Scope:** Authoritative pickup checklist for the Phase 1 C17 HTTP/3 inference front-end in this repository. Keep all source, script, and doc files strictly LF (`\n`), obey **R3 / R9 / R10** (`RULES.md`), and measure every change before committing.

---

## 1. Current Repository Snapshot

- **Base Commit:** `4b45456` (`Stage 9 (S9-sink-flat-combiner)`), plus an uncommitted un-sloppification & competition-guideline cleanup across `include/{config,sink,store}.h` and `src/{main,alloc,sink,store,protocol,transport}.c` (`+360 / -874` LOC, net `-514` lines):
  - **Sink (`include/sink.h`, `src/sink.c`):** Replaced the 440-line MPSC flat combiner (`futex`, 1,025-slot BSS pool, `fstat`, oversized slow paths) with 64 B-aligned per-sink `pthread_mutex_t` locks, **lock-free writes when `worker_count == 1`**, `SINK_MIN_BATCH_CAP = 65536`, and worker-rotated `flush_start` order (`712 -> 217` lines).
  - **Transport (`src/transport.c`):** Removed `timerfd` syscalls (`compute_epoll_timeout_ms` drives `epoll_wait` directly); reset only dirtied `rx_msgs[0..nmsgs-1]` inline; fixed `handle_closing_rx` `close_pkt_len` doubling bug; fixed `flush_pending_responses` so `200 OK` is never sent if `sink_flush_all()` fails; raised `target_conns` to `8192` (1c) / `4096` (multi-core); tuned `initial_rtt = 2 ms`, `max_ack_delay = 1 ms`, `active_connection_id_limit = 2`, `grease_quic_bit = 0`; removed unused 0-RTT early-data setup; added `tx_has_gso_cand` GSO bypass; removed duplicate `collect_affinity_cpus` and `format_u16_dec`.
  - **Protocol (`src/protocol.c`):** Added Spec §4.2 compact key-order fast path (with clean fallback to generic parser on any deviation); deduplicated `scan_json_string` and `format_infer_ok_json`; removed cold 8-digit SWAR branches; replaced `libm` `ceil()` in `grisu_cached_pow` with integer arithmetic.
  - **Store (`include/store.h`, `src/store.c`):** Packed `store_cache_set_t` into a single 64 B cache line (`131072 x 3 = 393,216` slots, `+50%` capacity in 8 MiB); vectorized `sum_f32_le` with SSE2; skipped no-op little-endian index rewrite on LE hosts; lowered `store_bg_thread_main` to `nice(19)` with `1 MiB` yield chunks on 1 core.
  - **Alloc & Config (`src/alloc.c`, `include/config.h`, `src/main.c`):** Raised `ALLOC_DEFAULT_MEM_MB` to `1024u` (lazy `mmap`); 64 B-aligned `local_free` and `remote_free` separately inside `alloc_pool_t`; guarded `__atomic_exchange_n` with relaxed `NULL` check; shared `cpu_ids` / `cpu_count` from `main` to `transport_run`.
- **Already Verified on Current Working Tree:**
  - `./run_tests.sh`: **PASS** (`CRLF=False` on all `.c`/`.h` files, R3 pre-check clean).
  - `tests/hillclimb/run_hillclimb.sh sanitize`: **PASS** (run dir `results/hillclimb/runs/20261209T093509Z-1878-sanitize/`): offline static `Dockerfile.build` (`6.25 MB`), `rulecheck` R3+R9 (`files=13 functions=225`), `-fanalyzer`, ASan/UBSan, and `kit/conformance.py` (`MUST failures: none`, `SHOULD passed: 10 of 10`).
- **Not Yet Measured on Current Working Tree:** `fast`, `cold-io`, `full-gate`, and `capacity` runs against `S8`/`S9` (`results/stages/stage_metrics.csv`).

---

## 2. Hard Rules & Workstation Guardrails

1. **R3 / R9 / R10 (`RULES.md`):**
   - Zero `malloc`/`calloc`/`realloc`/`free` outside `src/alloc.c` and `include/alloc.h`; `<= 4 GiB` cgroup limit (including page cache).
   - Static `linux/amd64` ELF `<= 64 MiB`, offline build (`docker build --network=none -f Dockerfile.build --output type=local,dest=build .`), zero warnings under `-std=c17 -Wall -Wextra -Wpedantic -Werror ...`.
   - Keep code clean and explainable (R10 walkthrough in Phase 2).
2. **Forbidden / Do Not Break:**
   - Do **not** modify `kit/`, `dependencies/`, or root `REPORT.md` (until final submission writeup).
   - Do **not** rewrite git history or let `.git` grow past `1 GiB` (check `git count-objects -vH` before committing raw run outputs).
   - Do **not** cache responses keyed on request content, hardcode manifest/corpus values, or weaken `C15` legacy refusal / `C17`/`C18` sink durability.
3. **Windows / Docker / WSL2 Operational Notes:**
   - In Git Bash calling `docker run`, export `MSYS_NO_PATHCONV=1` and `MSYS2_ARG_CONV_EXCL="*"`.
   - Run only **one** heavy Docker build/benchmark at a time (`--cpu-quota=400000`).
   - `perf_event_open` is blocked in WSL2 (`perf_unavailable=1`); use `strace`, `/proc`, cgroup v2 stats, and `make release-gprof` inside `hillclimb-lab:local` for userspace CPU profiling.
   - Docker Desktop on Windows mounts `/sinks` over 9p/virtiofs (inflating `write()` latency to `~394 us/call`); compare both host `/sinks` and tmpfs `/sinks` (`tests/hillclimb/run_clean_sweep.sh`).

---

## 3. Prioritized Phase 1 Worklist

### P0 — Benchmark & Commit the Un-Sloppify Refactor (Immediate)
- [ ] Run `tests/hillclimb/run_hillclimb.sh fast`, `tests/hillclimb/run_hillclimb.sh cold-io`, and `tests/hillclimb/run_hillclimb.sh full-gate`.
- [ ] Compare `1c / 2c / 4c` RPS, `p50`, `p99`, `syscalls/req`, `write/req`, `futex/req`, `C12` slow-client ratio (`>= 0.90`), and `C18` `SIGKILL` sink check (`0` errors) against `S8` (`93fa89d`) and `S9` (`f32beb1`) in `results/stages/stage_metrics.csv`.
- [ ] If any sub-change regressed, isolate/revert only that sub-change; otherwise log with `tests/hillclimb/log_stage.py` as `S10` and commit cleanly with `AI-Assisted:` / `AI-Session:` trailers.

### P1 — Measure & Tune Capacity (`B2 = 10 pts`) and 6–8 GiB Store (`entities.store`)
- [ ] Run `loadgen --mode capacity` at 1, 2, and 4 cores (`50–150 ms` think time, `p99 <= 100/75/50 ms`, error rate `<= 0.1%`) to establish actual peak simulated users (currently untested in `fast` mode).
- [ ] Trim per-connection and per-stream memory if RAM caps capacity before CPU/handshake rate (e.g., evaluate moving `small_req_buf[8192]` / `small_resp_buf[1024]` out of idle/stream structs or pooling request buffers only across active RX streams).
- [ ] Run `kit/qualify.py --binary build/server --entities 4000000` (realistic ~6–8 GiB store) and verify cold-start latency, `pgmajfault_delta == 0`, and `>= 1.20x` nginx margins on throughput, p50, and p99 across 1, 2, and 4 cores.

### P2 — Attack Sink Write Syscall Overhead (`65.5%` of Syscall Time)
- [ ] Probe `io_uring` at startup (with automatic `epoll` fallback if `EINVAL`/`ENOSYS`) and evaluate `IOSQE_IO_LINK` chaining `IORING_OP_WRITE(sink_fd)` -> `IORING_OP_SENDMSG(udp_fd)` so durable sink writes and UDP responses complete in fewer syscalls while keeping `C17` and `C18` `SIGKILL` 100% green.
- [ ] On multi-core native Linux ext4/tmpfs, benchmark lock-free `O_APPEND` `write()` (for single-buffer writes `<= PIPE_BUF`/atomic append vs mutex) vs `g_sink_locks[]` to see whether `statfs` + lock-free multi-core append cuts `futex/req` further without risking torn writes on 9p/virtiofs.

### P3 — 6–8 GiB Cold Entity Store Hardening (`src/store.c`)
- [ ] Probe `O_DIRECT` (aligned `STORE_SCAN_BUF_BYTES` buffer, automatic fallback on `EINVAL` to `O_RDONLY` + `POSIX_FADV_DONTNEED`) for `store_pre_reduce_bytes()` so background pre-reduction causes **zero** kernel page-cache churn inside the 4 GiB cgroup.
- [ ] Verify worst-case cold-miss `pread()` behavior during the 15 s warm-up on slower SSDs and confirm background thread yielding keeps 1-core `p99` smooth.

### P4 — Userspace CPU Profiling, Offloads & Build Polish
- [ ] Run a 10-second 1-core `make release-gprof` profile inside `hillclimb-lab:local` to capture exact top userspace hotspots post-cleanup.
- [ ] Test offline 2-stage PGO (`-fprofile-generate` -> synthetic HTTP/3 workload -> `-fprofile-use -flto=auto`) inside `Dockerfile.build`.
- [ ] Probe `UDP_GRO` alongside existing `UDP_SEGMENT` GSO with runtime fallback.
- [ ] Check whether `wolfSSL` EVP/AES-GCM (`q_encrypt_cb`/`q_decrypt_cb`) vs `AWS-LC` or removing `-fPIC` on static `wolfSSL` (if ASM-clean) moves 1-core RPS.

### P5 — Official Scoring, Repo Hygiene & Submission Deliverables
- [ ] Check `.git` and working-tree size (`git count-objects -vH` — must stay `<= 1 GiB`; never commit huge temp binaries or raw `perf.data` blobs).
- [ ] Run `p1score check` and `p1score practice --binary build/server` (run on **native bare-metal Linux** if available, because `B2 Capacity = 10 pts`, `B3 p99 = 8 pts`, and `B4 p50 = 4 pts` are scored on **raw** numbers, not nginx-normalized!).
- [ ] Reconcile `AI_USAGE.md` and unedited `transcripts/` via `tests/sync_ai_usage.py` (worth **20/70 pts** with an 8-point cliff if commits lack traceable sessions).
- [ ] Write `REPORT.md` (`<= 1 page`, `< 1,000 words`, every metric linked to committed raw files under `results/`).
- [ ] Push tag `phase1-submission`, wait for release workflow (`server-linux-amd64` + `.sha256`), run `p1score official` (10 rounds), upload `p1score-result.json` to EvalAI, and commit under `results/official/`.
