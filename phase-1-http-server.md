# Phase 1: High-Throughput HTTP Inference Front-End

**Status:** Current v1.0
**Track:** Internal Hackathon, qualifying round
**Build window:** 7 days
**Team size:** 1 to 3 people (the same team continues into Phase 2)
**Read with:** `RULES.md`, `submission-and-ai-policy.md`, `hackathon-overview.md`; optional non-binding hints in `hints/phase-1-hints.md`

---

## 1. Objective

Build the **HTTP layer** of an ML inference router. It is a server that:
- accepts the inference request format over **HTTP/3**, the current HTTP standard, running on QUIC v1 with **TLS 1.3 only**;
- validates and routes each request against a manifest;
- looks up the request's entity in a large **entity store on disk** (§4.8);
- appends selected feature values to **four sink files** on disk, following rules in the manifest (§4.9);
- returns a well-formed response at the highest sustainable request rate and lowest latency you can achieve.

The entity store is much larger than the memory your server is given, so storage I/O is part of the problem: how you read the store, what you keep in memory, and how you write the sink files all show up in your numbers.

Older HTTP, TLS and QUIC versions must be refused (§4.7).

There is **no model inference in Phase 1**. Every routed request computes a fixed, deterministic **stub output** (§4.4) from the parsed features. The stub makes correctness mechanically checkable and makes it impossible to score without parsing the whole payload.

You submit one **compiled binary** per team. That same binary is benchmarked by the organisers' signed scorer on a team member's own machine (§8.2), against a load you do not see in advance: a corpus, manifest and model mix generated fresh for every session from a seed issued by the organisers. Build a server that is fast in general, and that uses whatever cores it is given. A server tuned to one particular load, or hardwired to a particular core count, will not help you: the one binary you submit is scored on **1, 2 and 4 cores** (§8.2).

Everything you build here is reusable in Phase 2, where the stub is replaced by real tree evaluation.

## 2. Allowed languages

Only these **ten compiled languages** are allowed. Submissions in any other language are not accepted.

| # | Language | Notes |
|---|---|---|
| 1 | C | |
| 2 | C++ | |
| 3 | Zig | |
| 4 | Rust | |
| 5 | Haskell | garbage-collected (see §3) |
| 6 | Cython | compiled with `--embed`, statically linked against libpython; garbage-collected (see §3) |
| 7 | Go | garbage-collected (see §3) |
| 8 | Java | compiled ahead of time to a native static executable (GraalVM `native-image`); garbage-collected |
| 9 | C# | compiled ahead of time with .NET NativeAOT; garbage-collected |
| 10 | Kotlin | compiled with Kotlin/Native; garbage-collected |

Your whole server is written in one of these languages. Vendored open-source libraries in other languages are allowed only if they are compiled into your static binary (for example a C library linked from Rust).

## 3. Development rules

All code you write must follow the three rules in `RULES.md`:

| Rule | Summary |
|---|---|
| R3 | All memory allocation in one file; at most 4 GiB |
| R9 | Static binary, vendored dependencies, all warnings as errors from day one |
| R10 | You understand every line you submit |

- **R3 and R9** are checked by **`rulecheck`**, provided in `tools/rulecheck/`. It runs in your CI on every push. The organisers run the canonical image on your tagged commit, and that result is final.
- R10 is checked in the Phase 2 code walkthrough. Phase 1 has no walkthrough.
- **R3** means every allocation and free is in the allowed allocation file (`alloc.c`, `alloc.cpp`, `alloc.rs`, `alloc.zig`, `alloc.go`, `Alloc.java`, `Alloc.cs`, `Alloc.kt`, `Alloc.hs` or `alloc.pyx`), which defines `alloc_init` and is called from `main` at startup. No other file allocates. The server may use at most **4 GiB** of memory.
- **R9** means the binary is static, every dependency is vendored or a submodule, and every compiler warning is an error from the first commit.
- **Building on existing projects** is allowed. Put each one in `dependencies/<name>/` as a git submodule. `rulecheck` skips `dependencies/`, including any patches you make there, and checks only the code your team writes on top. Say in your technical report (`REPORT.md`, §9) what you took and what you wrote.
- There are **no rule exemptions**. R3 applies to every language, including the garbage-collected languages and Rust.
- A failed rule at the submission tag is a **gate failure**: no score and no qualification.

## 4. Functional requirements

### 4.1 Endpoint

| Item | Requirement |
|---|---|
| Protocol | **HTTP/3** (RFC 9114) over **QUIC version 1** (RFC 9000), with **TLS 1.3** (RFC 8446, RFC 9001) and ALPN `h3`. Nothing else is served (§4.7). |
| Transport | UDP on port `$PORT` (always `8443` when scored). The server must allow at least 100 concurrent bidirectional streams per connection and an idle timeout of at least 30 s. |
| Certificate | PEM certificate chain in the file named by `TLS_CERT_FILE` and PEM private key (ECDSA P-256) in `TLS_KEY_FILE`. A fresh pair, issued for `bench.local`, is provided for every run. |
| Method / path | `POST /v1/infer` with `:scheme https` |
| Request body | `content-type: application/json` and `content-length`. The body may arrive in any number of DATA frames. |
| Response | `content-type: application/json` and `content-length`. |
| Health | `GET /healthz` returns `200` with body `{"status":"ok"}` once the manifest is loaded and the server accepts inference traffic. |
| Unknown path | `404` with body `{"error":"not found"}`. Other methods on known paths: any 4xx. The connection stays usable. |
| Body size | Bodies up to **64 KiB** must be accepted. Larger bodies are rejected with `413` or `400`, or the stream is reset with `H3_REQUEST_REJECTED`. The connection stays usable. |
| Model directory | The value of `MODELS_DIR` (always `/models` when scored). Only `manifest.json` is read. |
| Data directory | The value of `DATA_DIR` (always `/data` when scored), read-only. It contains the entity store `entities.store` (§4.8). |
| Sink directory | The value of `SINK_DIR` (always `/sinks` when scored), writable and empty at start. Your server writes `sink-0.log` to `sink-3.log` here (§4.9). |

### 4.2 Request schema

The load generator always sends a compact JSON object with exactly five keys in this order, no whitespace before `request_id`, and `features` last:

```json
{"request_id":"7f3c...","model_family":"fraud","model_version":"v3","entity_id":"0001a2b3c4d5e6f7","features":{"amount":1250.5,"merchant_cat":"grocery","age_days":null}}
```

- `entity_id` is exactly 16 lowercase hexadecimal digits: a 64-bit key, most significant digit first. It names an entity in the store (§4.8), or a key that is not there.

- Feature values are JSON numbers, JSON strings, or `null`. Feature names are arbitrary strings.
- Feature count ranges from about 20 to 2 000, and payload size from about 1 KB to the 64 KiB body limit. The corpus deliberately includes large bodies near that limit.
- You may rely on the key-order guarantee for a fast path. You must still return the correct error for bodies that violate it.

### 4.3 Response schema and exact error strings

**Success (200):**

```json
{"request_id":"7f3c...","model_family":"fraud","model_version":"v3","output":1257.5,"entity_score":-4211.0390625}
```

`request_id`, `model_family` and `model_version` are echoed **byte for byte** as they appeared in the request, including any escape sequences. `output` is the stub output (§4.4) and `entity_score` the entity's score (§4.8), both JSON numbers. A 200 response is sent only after the request's sink lines are written (§4.9).

**Errors.** The body is `{"request_id":<string or null>,"error":"<exact string>"}`. The `error` value must be exactly one of these:

| Status | `error` | When |
|---|---|---|
| 400 | `malformed JSON body` | Not valid JSON, or valid JSON that is not an object |
| 400 | `invalid routing fields` | `request_id`, `model_family`, `model_version` or `entity_id` missing or not a string, or `entity_id` not exactly 16 lowercase hexadecimal digits |
| 400 | `features must be an object` | `features` missing or not an object |
| 400 | `invalid feature value` | A feature value that is a boolean, array or object |
| 400 | `unsupported content type` | `Content-Type` present and not `application/json` (parameters such as `; charset=utf-8` are allowed) |
| 404 | `model not found` | Valid request, but `(model_family, model_version)` is not in the manifest |
| 404 | `entity not found` | Valid request for a known model, but `entity_id` is not in the store |
| 413 | `payload too large` | Body over 64 KiB (400 with `malformed JSON body` is also accepted) |

When several apply, use the first in this order. `request_id` is included whenever it was parsed as a string, otherwise `null`. Any 5xx counts as a failed request. Error responses write no sink lines. `kit/reference.py` is the executable definition of this section, of §4.8 and of §4.9.

### 4.4 Stub output

For a successfully routed request, iterate over every key/value pair in `features` and compute:

```
output = Σ value                          over features whose value is a JSON number
       + Σ utf8_byte_length(value)        over features whose value is a JSON string
```

- `null` contributes 0. Every feature in the payload counts, including ones no model would use.
- String length is the UTF-8 byte length of the **decoded** string, after resolving escapes such as `é`.
- The sum is computed in IEEE-754 double precision. Summation order is unspecified and the tolerance absorbs it.
- Numbers may appear in any valid JSON form: `-0`, `1e3`, `2.5E-2`, `1E+2`, and integers without a fraction.

Example: `{"amount":1250.5,"merchant_cat":"grocery","age_days":null}` gives `1250.5 + 7 + 0 = 1257.5`.

### 4.5 Correctness

- `output` and `entity_score` must each match the reference within **absolute tolerance 1e-4** or **relative tolerance 1e-3**, whichever is looser.
- Sink files must contain exactly the lines of §4.9, in the right files.
- Status codes and error strings must match the reference exactly.
- Echoed fields must be byte-identical.
- Every response in the benchmark is verified, and the sink files are checked after every run. A response that fails any of these checks, and every missing, extra or misplaced sink line, counts as a failed request.

### 4.6 Manifest

`manifest.json` has the Phase 2 shape plus a `sinks` list (§4.9). Only `model_family` and `model_version` are used for routing. `library` and `path` must be ignored. The benchmark uses between 5 and 50 models and between 4 and 32 sink rules, different on every run. Do not hardcode families, versions, feature names or rules.

```json
{"models": [{"model_family": "fraud", "model_version": "v3", "library": "xgboost", "path": "fraud-v3/model.json"}],
 "sinks":  [{"feature": "amount_txn_12", "min": 1000.5, "max": 5000.25, "sink": 2}]}
```

### 4.7 Protocol versions

Only the current versions are allowed: HTTP/3 over QUIC version 1 with TLS 1.3. The benchmark load mixes in connection attempts that use older versions. Each of them must be refused, and any attempt the server accepts counts as a failed request.

| Attempt | What counts as refused |
|---|---|
| HTTP/1.1 in clear text over TCP to the service port | Connection refused, reset or closed, or any non-2xx response |
| TLS 1.0, 1.1 or 1.2 over TCP | The TLS handshake does not complete |
| TLS 1.3 over TCP with ALPN `h2` or `http/1.1` | The TLS handshake does not complete |
| QUIC v1 with ALPN `h3-29` (draft HTTP/3) | The QUIC handshake fails (`no_application_protocol`) |
| QUIC Initial with version `0xff00001d` (draft 29) or another unknown version | A Version Negotiation packet listing `0x00000001`, or no reply. Sending Version Negotiation is checked as S9. |

The simplest compliant design has no TCP listener at all.

### 4.8 Entity store

`DATA_DIR/entities.store` is a read-only binary file of **6 to 8 GiB**, generated fresh for every benchmark session. Its size and contents are not known in advance. All integers are little-endian.

| Region | Offset | Layout |
|---|---|---|
| Header | 0 | 4 096 bytes: the magic `P1STORE1` (8 bytes), then `u64 count`, `u64 index_offset`, `u64 records_offset`, `u64 file_size`, then zeros |
| Index | `index_offset` | `count` entries of 16 bytes, `u64 key` then `u64 record_offset` (absolute), **sorted by key**, keys unique |
| Records | `records_offset` | One per entity, at its `record_offset`, 8-byte aligned: `u64 key`, `u32 n` (1 to 4 096), `u32 0`, then `n` IEEE-754 `f32` values |

For a request whose `entity_id` parses to key *k*:

```
entity_score = Σ values of the record whose key is k      (in double precision; order unspecified)
```

If no record has key *k*, the answer is `404 entity not found`.

- The store is larger than the 4 GiB limit, and the page cache your server causes counts towards that limit (§5.2). Which entities are requested, and how often, is part of the load and is not disclosed.
- Reading the store any way you like is allowed: `pread`, `mmap`, `O_DIRECT`, `io_uring`, readahead hints, and caching index or record data in memory within your limit. Caching **responses** is still prohibited (§5.4).
- The store's pages are dropped from the page cache before every scored run, for your binary and for the baseline alike.

### 4.9 Sink files

For every request answered with **200**, take the manifest's `sinks` rules in order (the first is rule 0). A rule **matches** when the request's `features` contain the rule's `feature` with a JSON **number** value *v* and `min ≤ v < max` (compared in double precision). For every matching rule, append one line to `SINK_DIR/sink-<sink>.log`, where `sink` is 0 to 3:

```
<request_id>\t<rule index>\t<value>\n
```

- `<request_id>` is the request's `request_id` exactly as it appears between its quotes in the request body, and `<value>` is the feature's number exactly as written in the body (`1E+2` stays `1E+2`).
- A request can write several lines, to several files. Requests that match no rule, and error responses, write nothing.
- **A request's lines must be written to its sink files before its response is sent**: the `write` (or equivalent) that contains them has completed, so a reader of the file sees them. They need not be flushed to the device (`fsync` is not required). Lines of many requests may be written together.
- Lines of different requests may appear in any order, but a line must never be split or interleaved with another. Create the files at start-up or on first use; a missing file reads as empty.
- After every run, each file is checked against the requests that were answered: every correctly answered request's lines must be present, in the right file. Your server is also killed with `SIGKILL` under load once per session, and the same check is made on what it left behind (C18).

Example: with rule 0 `{"feature":"amount","min":1000,"max":2000,"sink":1}`, the request in §4.2 appends `7f3c...\t0\t1250.5\n` to `sink-1.log`.

## 5. Binary contract

### 5.1 What you submit

- One file, **`server-linux-amd64`**: a statically linked ELF64 x86-64 executable of at most **64 MiB**, with no `PT_INTERP` and no shared-library dependencies.
- It is published as a GitHub release asset by the provided release workflow, from a tag on your repository, together with `server-linux-amd64.sha256`.
- It must be reproducible from the tagged commit with:

  ```
  docker build --network=none -f Dockerfile.build --output type=local,dest=build .
  ```

  The final stage of `Dockerfile.build` contains only `/server`. All base images are pinned by digest.

### 5.2 How it is run

| Item | Setting |
|---|---|
| Image | `FROM scratch` containing only your binary at `/server`. There is no shell and nothing else to execute. |
| Command | `/server` with no arguments. Configuration comes only from the environment. |
| Environment | `PORT=8443`, `MODELS_DIR=/models`, `DATA_DIR=/data`, `SINK_DIR=/sinks`, `TLS_CERT_FILE=/certs/server.crt`, `TLS_KEY_FILE=/certs/server.key`. Nothing else is guaranteed. |
| User | Unprivileged uid 10001, no capabilities, `no-new-privileges`. |
| Filesystem | Root filesystem read-only. `/models`, `/certs` and `/data` read-only. `/sinks` is writable, on the same disk as `/data`, and empty when the server starts. `/tmp` is a private 256 MiB tmpfs. |
| CPU and memory | A pinned set of **1, 2 or 4 cores** (one scoring run each, §8.2) and a memory limit of **4 GiB**, capped at half the machine's memory if that is smaller. The limit includes the page cache of files your server reads and writes; the kernel evicts cache rather than killing the server when it is reached. Read your CPU set with `sched_getaffinity` or your runtime's equivalent, and size your threads and buffers to it at startup. Do not assume a fixed core count. |
| Limits | 4 096 processes and threads in total; 1 048 576 open files. |
| Network | Serve HTTP/3 on UDP `0.0.0.0:$PORT`. There is no route to anything outside the benchmark network. |
| System calls | Normal networking (including `sendmmsg`/`recvmmsg` and UDP GSO/GRO socket options), file I/O (including `O_DIRECT`, `mmap`, `madvise`, `fadvise` and `readahead`), threading, `epoll` and `io_uring` are allowed. Kernel administration, tracing, `bpf`, mounting and namespace calls are blocked. |

### 5.3 Lifecycle

1. `GET /healthz` must return 200 within **30 seconds** of the process starting.
2. On `SIGTERM` the server exits within 10 seconds.
3. The server must not crash, restart itself, or exit before `SIGTERM`.
4. Standard output and error are captured, truncated at 10 MiB, and seen only by the organisers.

### 5.4 Prohibited behaviour

These lead to disqualification:

- Detecting or adapting to the benchmark itself, for example by request IDs, timing, source address or corpus fingerprints.
- Caching responses or results keyed on request content. (Caching store data, such as the index or records, is allowed.)
- Writing anywhere other than `SINK_DIR` and `/tmp`, or writing anything to the sink files other than the lines of §4.9.
- Hardcoding anything about the sample manifest, corpus or feature names.
- Executing other programs.
- Trying to reach the network.
- Persisting data between runs.
- Trying to escape or probe the sandbox.
- Shipping a binary that is not built from the tagged commit.

## 6. Non-functional requirements

| Item | Requirement |
|---|---|
| Concurrency | 256 concurrent QUIC connections without closing or resetting any, plus 64 slow clients held open throughout. |
| Idle connections | At least 1 024 idle QUIC connections accepted without refusing new ones (S1). |
| Slow clients | Slow clients open a request stream, announce a 4 KiB body and trickle it one byte at a time. Throughput with them attached must be at least 90% of throughput without them. |
| Legacy attempts | Older-protocol attempts (§4.7) arrive throughout the run, about 20 per second. All are refused, and they do not disturb the main load. |
| Statelessness | No request may depend on a prior request. |
| Determinism | Same body, same response (modulo float formatting within tolerance). |
| Stability | No crash, no reset, and a clean exit on SIGTERM. The container is capped at 4 GiB; RSS is reported for diagnostics, but there is no separate RSS growth gate. |
| Storage | The store is read cold at the start of every run. Sink lines are on disk (written, not necessarily flushed) before each response, and survive the server being killed. |
| Core scaling | The server is run on 1, 2 and 4 cores in three separate scoring runs, and must come up and serve correctly on each. Size your worker threads, sockets and buffers to the CPU set at startup; do not hardcode a core count. Throughput is expected to rise with cores; the baseline (§8.3) roughly doubles from 1 to 2 to 4. |

## 7. Testing your server

### 7.1 Locally

The kit in the starter repository gives you the same tools the organisers use, against public sample data:

| Component | Purpose |
|---|---|
| `kit/sample/` | A public 8-entry manifest with sink rules, a 1 000-request corpus and its `sinks.expect`. The benchmark corpus is generated differently and is never published. |
| `kit/make_store.py` | Writes a small entity store and its key file for local testing, in the benchmark's layout (§4.8) |
| `kit/reference.py` | Executable definition of §4.3, §4.4, §4.8 and §4.9 |
| `kit/sinkcheck.py` | Checks your sink files after a load run, as the scorer does |
| `kit/conformance.py` | The conformance suite (§8.1), run against a live server; needs `pip install -r kit/requirements.txt` (aioquic) |
| `kit/make_certs.sh` | Creates a CA and a `bench.local` server certificate, as the scorer does for every run |
| `kit/loadgen/` | The HTTP/3 load generator: closed-loop and think-time modes, slow clients, legacy-protocol attempts, entity keys drawn from a key file, every response verified, and the per-request counts `kit/sinkcheck.py` needs |
| `kit/baseline-nginx/` | The pinned nginx baseline image source. Do not edit it. |
| `kit/qualify.py` | Runs the nginx baseline and your server at 1, 2 and 4 cores on this machine under the same 4 GiB sandbox, then applies the 20% qualification rule to throughput, p50 and p99 |
| `kit/run_local_benchmark.sh` | Conformance, a 5-minute closed-loop run with slow clients, a capacity sweep, and a large-body memory-pressure phase, with raw outputs saved under `results/` |
| `tools/rulecheck/` | The rule checker (§3) |

Commit your raw outputs as you go, under `results/`. They are scored (§8.4 D).

### 7.2 Practice runs with the scorer

The official scorer, `p1score` (§8.2), also has a **practice mode**. Run it as often as you like, on any machine that meets §8.2, against any local build of your server. Each practice session gets a fresh corpus from the scoring service. Practice results do not count, but they use the same load shape, the same nginx baseline and the same metrics as the official session (one round instead of ten), so they tell you where you stand.

```
p1score check                              # machine and Docker readiness
p1score practice --binary build/server     # one round at 1, 2 and 4 cores
p1score official                           # the official session for your release
```

On Windows the program is `p1score.exe`. Each team receives its own builds of `p1score` for Windows, macOS and Linux from the organisers.

You may also upload a practice result to the public practice leaderboard on EvalAI to compare with other teams. Practice uploads are labelled with the hardware they ran on.

### 7.3 Free environments for practice

Official numbers only come from an official `p1score` session on a team member's own machine (§8.2). For development and relative comparisons between your own builds, these free options also work:

- **GitHub Actions on your private repo.** UDP over loopback works on hosted runners.
  - Standard Linux runners have 2 vCPUs and 8 GB on private repositories.
  - About 2 000 free minutes a month on the Free plan.
  - Pin the server to one CPU and the load generator to the other.
- **GitHub Codespaces.** 120 core-hours a month on the Free plan.
- **Cloud free tiers and trial credits.** For example AWS credits for new accounts on `c7i-flex.large`, or Google Cloud trial credit. Avoid burstable instances such as `e2-micro`, `t3`, or Azure B-series for sustained load: they throttle and mislead.
- **Not useful:** Cloudflare Workers cannot run a native binary, accept TCP connections, or generate meaningful load on the free plan.

Load only your own instance, preferably over loopback. Run at least five repetitions and report the median.

## 8. Evaluation

### 8.1 Conformance

MUST checks are gates. SHOULD checks earn points.

| # | Check | Level | Where |
|---|---|---|---|
| C1 | `/healthz` returns 200 `{"status":"ok"}` within 30 s of launch | MUST | p1score + suite |
| C2 | Valid requests return 200, exact echo fields, output within tolerance | MUST | suite |
| C3 | Unknown model returns 404 `model not found` | MUST | suite |
| C4 | Malformed JSON returns 400 `malformed JSON body` | MUST | suite |
| C5 | Bad routing fields or non-object `features` return the exact 400 errors | MUST | suite |
| C6 | Boolean, array or object feature values return 400 `invalid feature value` | MUST | suite |
| C7 | 10 000 sequential requests on one QUIC connection | MUST | suite |
| C8 | 256 concurrent QUIC connections, zero connection errors | MUST | suite + p1score |
| C9 | Error rate at most 0.1% over every scored run, counting every failed check | MUST | p1score |
| C10 | 32 KB and 64 KB payloads accepted and correct | MUST | suite |
| C11 | 100 concurrent request streams on one connection, all answered correctly | MUST | suite |
| C12 | 64 slow clients reduce throughput by at most 10% | MUST | p1score |
| C13 | No crash, no reset, clean exit on SIGTERM; total memory is capped at 4 GiB by the container | MUST | p1score |
| C14 | Binary contract (§5): static ELF, at most 64 MiB, starts in the sandbox, offline rebuild from the tagged commit succeeds | MUST | p1score + organisers |
| C15 | Older versions refused (§4.7): HTTP/1.1 clear text, TLS 1.0 to 1.2, TLS 1.3 with `h2` or `http/1.1` over TCP, ALPN `h3-29`, draft QUIC versions. Checked by the suite and continuously during every load run. | MUST | suite + p1score |
| C16 | Entity lookups (§4.8): correct `entity_score`, `404 entity not found` for absent keys, `400 invalid routing fields` for a malformed `entity_id`, `model not found` before `entity not found` | MUST | suite |
| C17 | Sink lines (§4.9) are in the right file, exactly once, by the time each response arrives, sequentially and with 100 concurrent streams | MUST | suite |
| C18 | Sink files after every scored run match the answered requests, and nothing a correctly answered request wrote is lost when the server is killed with `SIGKILL` under load | MUST | p1score |
| S1 | 1 024 idle QUIC connections accepted | SHOULD | suite |
| S2 | Request body split across 40 DATA frames | SHOULD | suite |
| S3 | 1 MB body rejected cleanly; connection reusable | SHOULD | suite |
| S4 | Unknown path 404 `not found`, bad method 4xx, connection reusable | SHOULD | suite |
| S5 | `content-type: text/plain` returns 400 `unsupported content type` | SHOULD | suite |
| S6 | Responses carry `content-length` and `content-type: application/json` | SHOULD | suite |
| S7 | Number edge cases: `-0`, exponents, `1E+2`, integers beyond 2^31, `0.000001` | SHOULD | suite |
| S8 | Non-ASCII strings counted by byte length; escaped `request_id` echoed byte for byte | SHOULD | suite |
| S9 | Unknown QUIC versions answered with Version Negotiation listing v1 | SHOULD | suite |
| S10 | Reserved (grease) frame types on a request stream are ignored | SHOULD | suite |

### 8.2 Official benchmark: scored on your own machine

Phase 1 is a qualifying round, so the official benchmark runs on **a laptop or desktop belonging to a team member**, using the organisers' signed scoring binary **`p1score`**. Your binary is always compared with the stock nginx baseline (§8.3) **on the same machine, in the same session**, which is what makes results from different machines comparable.

**Machine requirements.**

| Item | Requirement |
|---|---|
| Machine | One physical laptop or desktop owned by a team member, used for the whole official session. Not a cloud instance, a remote server or a virtual machine you set up yourself. |
| Operating system | **Windows 10 or 11, macOS 13 or newer, or Linux**, on x86-64 or ARM64 (including Apple silicon). `p1score` has a build for each. |
| Cores | At least **2 physical cores**. On machines with fewer than 5 CPUs available to Docker, the larger core counts share CPUs with the load generator; this is recorded, and the baseline runs under exactly the same conditions. |
| Memory | At least **4 GB**; **8 GB recommended** for the full 4 GiB limit. The limit is capped at half the machine's memory. |
| Disk | At least **10 GB free** for Docker (in Docker Desktop's disk image on Windows and macOS). An SSD is strongly recommended; the store is regenerated for every session and removed afterwards. |
| Software | Docker (below) and a network connection to the organisers' scoring service for the whole session. |

**Installing Docker.** The server, the nginx baseline and the load generator all run as Linux containers, so every operating system needs a Docker engine:

- **Windows 10 or 11 (64-bit).**
  1. In an administrator PowerShell, run `wsl --install` and restart.
  2. Install Docker Desktop for Windows from <https://docs.docker.com/desktop/setup/install/windows-install/> and keep the default **WSL 2 backend**.
  3. Let WSL 2 use every CPU: create `%UserProfile%\.wslconfig` with `[wsl2]`, `processors=<number of logical CPUs>` and `memory=<at least 3GB>`, then run `wsl --shutdown` and restart Docker Desktop.
- **macOS (Apple silicon or Intel).**
  1. Install Docker Desktop for Mac from <https://docs.docker.com/desktop/setup/install/mac-install/>.
  2. In **Settings → Resources**, set CPUs to the maximum and memory to at least 3 GB.
  3. On Apple silicon, turn on **Settings → General → Use Rosetta for x86_64/amd64 emulation on Apple Silicon**.
- **Linux.**
  1. Install Docker Engine for your distribution from <https://docs.docker.com/engine/install/>.
  2. Let your user run Docker without `sudo`: `sudo usermod -aG docker $USER`, then log out and back in.

Check the installation with `docker run --rm hello-world`, then run `p1score check`, which prints the machine profile and whether it meets the requirements.

**ARM machines.** Your submission is always the `linux/amd64` binary. On an ARM machine (Apple silicon, Windows on ARM), Docker runs it under x86-64 emulation, and `p1score` runs the nginx baseline as `linux/amd64` under the same emulation, so the comparison stays fair. Emulated numbers are lower in absolute terms; only the comparison with the baseline decides qualification.

**Preparing the machine.** Variance between rounds is your problem: high spread is flagged and may require a re-run. Before an official session:

- **Laptops:**
  - Connect the **power cable** and keep it connected for the whole session. Runs on battery are detected and rejected.
  - **Raise the laptop a little** (a stand, or a book under the rear edge) on a hard, flat surface so the intake vents are clear. Do not run it on a bed, sofa or lap.
- **Desktops:** make sure the fans and vents are not blocked, and do not run the session while the machine is doing anything else.
- **Every machine:**
  - Select the highest-performance power profile in your OS, and disable sleep, screen lock and automatic updates.
  - **Close every other application and background program**: browsers, chat and video-call apps, music players, cloud sync (OneDrive, Dropbox, iCloud, Google Drive), game launchers, IDEs and other containers. Pause antivirus scans and backups.
  - Keep the room temperature stable and keep the machine out of direct sunlight.
  - Do not use the machine while the session runs.
  - Run once in practice mode first, to confirm the machine completes a full round.

**What `p1score` does.**

1. Starts an online session with the organisers' scoring service. The service checks the scorer build and issues the session parameters, including a fresh corpus seed. You cannot choose or see the seed in advance.
2. Downloads your **`phase1-submission` release binary** from your repository and checks its SHA-256 against the release. A local build cannot be scored.
3. Records the machine profile: vendor and model, operating system, CPU model, physical and logical cores, memory size and speed, a measured memory bandwidth, the Docker engine's CPUs and memory, the power source throughout the session, and, where the operating system reports them, CPU frequency and temperature. On Linux, reading memory speed needs one `sudo` prompt; if you decline it (or pass `--no-sudo`), the value is recorded as unknown.
4. Generates the session's entity store (§4.8) into a Docker volume, from a key issued by the service. This takes from a few seconds to a few minutes, depending on your disk.
5. Runs the conformance suite (§8.1), a slow-client comparison and the crash check (C18) against your binary once, then runs **10 rounds**. In each round, your binary and the nginx baseline are each run at **1, 2 and 4 cores**, on the same pinned cores, with their order alternated between rounds. The **same binary** is used at every core count. Each run consists of:

   | Step | Setting |
   |---|---|
   | Warm-up | 15 s, not scored |
   | Closed loop | 256 QUIC connections plus 64 slow clients, 45 s |
   | Capacity | Simulated users with 50 to 150 ms think time, doubling from 10 until the SLO fails, then bisected in 12 s steps and confirmed with a 20 s hold. The p99 SLO is **100 ms at 1 core, 75 ms at 2 cores, 50 ms at 4 cores**; error rate ≤ 0.1% |
   | Legacy attempts | About 20 older-protocol attempts per second (§4.7) throughout; one accepted attempt fails the run |
   | Storage | Before each run the sink directory is emptied and the store is dropped from the page cache; after each run the sink files are checked (C18) |

   A full session takes about **3 to 4 hours**, with a short cool-down between rounds.
6. Signs the results and uploads them to the scoring service as the session runs. At the end it writes `p1score-result.json`, which you upload to EvalAI (§9).

Exact parameters may vary within these ranges between sessions and are not disclosed in advance. If a session is interrupted, start a new one; partial sessions are not scored. You may run as many official sessions as you like before the deadline and submit the one you choose.

**Results.** For each core count and each metric, the result is the **median of the 10 rounds**, for your binary and for the baseline. The spread across rounds is reported too; a session whose throughput varies by more than 15% (interquartile range over median) at any core count is flagged and may need to be re-run.

**Integrity.** The scorer and its results are signed, and the scoring service verifies them, together with the session it recorded and the consistency of the uploaded data. Modifying the scorer, its inputs or its results, or misrepresenting the machine, is an integrity violation (`submission-and-ai-policy.md` §5). The organisers may re-run any team's release binary on their own hardware to confirm a result.

### 8.3 Baseline gate

The **minimum bar** is the nginx baseline. It is stock nginx 1.27 serving HTTP/3 only, with TLS 1.3 only and no TCP listener, and the official njs module implementing this specification. It is tuned as a competent operator would tune it, and it passes every MUST and SHOULD check. For each request it searches the store's index with positional reads through the page cache, reads the record, and appends the request's sink lines with one write per file before responding. `p1score` runs the exact pinned baseline image, on the same machine, cores and load as your binary, in every round.

**There is no published baseline number.** The same nginx binary gives different absolute numbers on different CPUs, memory, disks and Docker settings, so a fixed table would be meaningless. The only baseline that counts is the one measured on your machine, in your session. The session record includes both your numbers and the baseline's numbers, so the comparison can always be checked.

**To qualify, your binary must beat the baseline by at least 20% on all three metrics, at each of the three core counts**, using the 10-round medians from your official session:

| Metric | Beats the baseline by 20% when |
|---|---|
| Throughput | yours ≥ 1.20 × baseline |
| p50 latency | yours ≤ baseline ÷ 1.20 |
| p99 latency | yours ≤ baseline ÷ 1.20 |

Capacity is still measured, reported and scored (§8.4), but it is **not** part of the 20% qualification gate. The three metrics must all clear the bar at 1, 2 and 4 cores; a large win on one metric does not compensate for a loss on another.

`kit/qualify.py` in the starter kit performs the same comparison locally: it builds the pinned baseline image, runs it and your binary under the same 4 GiB sandbox at 1, 2 and 4 cores, prints the three ratios, and runs the conformance suite and slow-client check. Use it before an official session. It uses one round and the public sample corpus, so treat it as a check, not as the official result.

### 8.4 Scoring (70 points)

| | Component | Points | How it is assessed |
|---|---|---|---|
| A | Conformance | 10 | SHOULD checks S1 to S10, 1 point each. MUST checks are gates. |
| B | Performance | 40 | Measured at 1, 2 and 4 cores and averaged with equal weight, from the 10-round medians. **Throughput** (45%) is normalised for the machine: your throughput divided by the baseline's on the same machine, scored relative to the best team's ratio. **Capacity** (25%), **p99** (20%) and **p50** (10%) are submitted as measured, yours and the baseline's side by side, and scored relative to the best team: capacity linear (yours / best), latencies inverse (best / yours). Performance points reward the margin **above the 20% qualification bar**; the further above the bar, the more of the 40 points you keep, and the best team sets the scale. The leaderboard shows every team's raw numbers and machine profile. |
| C | AI and tool usage | 20 | Whether and how you used AI tools and other development tools, assessed from `AI_USAGE.md`, `transcripts/` and the git history (`submission-and-ai-policy.md` §3). A team that declares no AI use is assessed from its git history. Missing or incomplete disclosure is a gate failure, not a deduction. |

**AI and tool usage rubric (C):**

| Score | What the organisers see |
|---|---|
| 20 | The disclosure is complete and every commit can be traced to a disclosed session or to visible manual work. The transcripts and history show that the team directed its tools, reviewed what they produced and measured each change. For a team that declares no AI use: a steady, incremental history that matches the declaration. |
| 12 | The disclosure is complete, but some commits cannot be traced to a session or to visible work, or tool output was accepted without review or measurement. |
| 4 | The disclosure is complete but hard to follow: large code drops with little visible review, or a no-AI declaration backed by only a few large commits. |

**Gates.** All are applied before scoring. Failing any gate means no score:

1. `rulecheck` passes, with the canonical image, on the tagged commit and binary.
2. All MUST conformance checks pass (§8.1).
3. A complete official `p1score` session (10 rounds, all three core counts) with a valid signed result, in which the release binary beats the nginx baseline by at least 20% on **throughput, p50 and p99** at each core count (§8.3).
4. Repository access was granted on time, history is intact, and the `phase1-submission` tag and release exist by the deadline.
5. `AI_USAGE.md` and transcripts are present and complete, or an explicit declaration of no AI use is given.
6. The submission passes the integrity review (`submission-and-ai-policy.md` §5), including verification of the signed session and an offline rebuild of the binary from the tagged commit.

### 8.5 Qualification for Phase 2

- **Every team that passes all the gates qualifies for Phase 2**, including the 20% baseline gate on throughput, p50 and p99 (§8.3).
- The total score is published on the Phase 1 leaderboard. The performance component (B) measures how far each team is **above** the 20% bar, so extra performance is worth extra points. That score is carried into Phase 2: it is the first tie-breaker for Phase 2 ranking and is published with the Phase 2 cohort.
- The total score is used to choose between qualifying teams only if more teams qualify than Phase 2 can host; any such cap is announced at kick-off.
- Ties are broken by performance (B), then by AI and tool usage (C).

## 9. Deliverables

Three things are handed in, all by the deadline:

1. **Your repository, shared with the organisers.** Grant **Read** access to the organisers' GitHub account `<org-reviewers>` (`submission-and-ai-policy.md` §1) and submit the repository URL on the submission form. The repository must contain the `phase1-submission` tag and its release (below). Do not remove the access or rewrite history after the deadline.
2. **Your results, through `p1score`.** Run an official session (§8.2). `p1score official` sends the results to the organisers' scoring service as it runs, and at the end writes `p1score-result.json`. Upload that file to the Phase 1 challenge on **EvalAI**; it is checked against the service's record of the session and posted to the **public leaderboard**, together with your machine profile. You may upload several sessions; the last one uploaded before the deadline counts. Commit the file afterwards under `results/official/` (it is not part of the tagged commit, because it scores the release at the tag).
3. **A technical report, `REPORT.md`**, in the repository at the tag: **at most one page and fewer than 1 000 words**. It says which optimisations you applied and what each one changed, with the measured numbers (before and after, linked to raw outputs under `results/`). Cover at least the request path, entity-store reads, sink writes and core scaling, the machine you measured on, what did not work, and what changes for Phase 2.

The tagged commit must also contain:

- source code, `hackathon.toml` and `Dockerfile.build`, with CI green;
- the release with `server-linux-amd64` and its checksum, published by the release workflow;
- `AI_USAGE.md` and `transcripts/`, per `submission-and-ai-policy.md`;
- tests, runnable with `./run_tests.sh`;
- raw outputs under `results/`: conformance, local runs and practice sessions.
