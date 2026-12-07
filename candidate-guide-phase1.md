# Candidate Guide: Phase 1

**Audience:** Phase 1 teams.
**Goal:** Build and submit a static HTTP/3 inference front end that beats the
nginx baseline on the organisers' benchmark.

The authoritative specification is `phase-1-http-server.md`. This guide is the
practical checklist. If this guide and the specification disagree, the
specification wins.

---

## 1. What you build

One static `linux/amd64` binary:

- HTTP/3 over QUIC v1, TLS 1.3 only, ALPN `h3`;
- `POST /v1/infer` and `GET /healthz`;
- JSON validation, model routing, entity-store lookup and sink-file writes;
- one binary that runs correctly at **1, 2 and 4 cores**;
- at most **64 MiB**, no shared libraries, no shell in the runtime image;
- at most **4 GiB** of memory in total.

You do **not** build the real ML model in Phase 1. `output` is the stub value
defined in `phase-1-http-server.md` §4.4. Phase 2 replaces the stub with real
tree inference.

---

## 2. Repository setup

1. Fork the starter repository as a **private** repository.
2. Give the organiser reviewer account Read access within 24 hours of your first
   commit. Do not remove it after the deadline.
3. Set your language and source directories in `hackathon.toml`.
4. Keep the repository at or below **1 GiB**. Git LFS is not allowed.
5. Do not rewrite history after access is granted. Commit history is part of the
   submission.

Read these files first:

| File | Why |
|---|---|
| `phase-1-http-server.md` | The full specification, gates and scoring. |
| `RULES.md` | R3, R9 and R10. |
| `submission-and-ai-policy.md` | Repository, submission, AI disclosure and integrity. |
| `hints/phase-1-hints.md` | Optional performance hints; not binding. |

---

## 3. Development rules

The rule set is **R3, R9 and R10**. R1, R2 and R4–R8 are withdrawn.

| Rule | What it means |
|---|---|
| **R3** | All allocation and free code is in one allowed file. That file defines `alloc_init`, and `main` calls it before serving. No other file allocates or frees. The server uses at most 4 GiB. |
| **R9** | Static binary, vendored dependencies or git submodules, every compiler warning is an error from the first commit. |
| **R10** | You understand every line you submit. Phase 2 has a code walkthrough. |

Allowed allocation files:

| Language | File |
|---|---|
| C | `alloc.c` / `alloc.h` |
| C++ | `alloc.cpp` / `alloc.hpp` |
| Rust | `alloc.rs` |
| Zig | `alloc.zig` |
| Go | `alloc.go` |
| Java | `Alloc.java` |
| C# | `Alloc.cs` |
| Kotlin | `Alloc.kt` |
| Haskell | `Alloc.hs` |
| Cython | `alloc.pyx` / `alloc.pxd` |

R3 applies to every language. There are no exemptions for garbage-collected
languages or Rust. Runtime-internal allocation is outside the source rule, but it
still counts against the 4 GiB limit.

Check your code:

```sh
docker build -t rulecheck tools/rulecheck
docker run --rm -v "$PWD:/work:ro" rulecheck . --binary build/server
```

---

## 4. Build and run locally

```sh
docker build --network=none -f Dockerfile.build \
  --output type=local,dest=build .

kit/make_certs.sh /tmp/certs
python3 kit/make_store.py /tmp/data --entities 200000

PORT=8443 \
MODELS_DIR="$PWD/kit/sample/models" \
DATA_DIR=/tmp/data \
SINK_DIR=/tmp/sinks \
TLS_CERT_FILE=/tmp/certs/server.crt \
TLS_KEY_FILE=/tmp/certs/server.key \
./build/server
```

The server must print nothing that contains secrets. Standard output and error
are captured and truncated at 10 MiB.

---

## 5. Correctness checks

```sh
python3 kit/conformance.py --port 8443 --ca /tmp/certs/ca.pem \
  --manifest kit/sample/models/manifest.json \
  --corpus kit/sample/corpus.jsonl \
  --store /tmp/data/entities.store --sinks /tmp/sinks \
  --json /tmp/conformance.json
```

The MUST checks in `phase-1-http-server.md` §8.1 are gates. The SHOULD checks
earn up to 10 points. Common exact strings:

| Status | Error |
|---|---|
| 400 | `malformed JSON body` |
| 400 | `invalid routing fields` |
| 400 | `features must be an object` |
| 400 | `invalid feature value` |
| 400 | `unsupported content type` |
| 404 | `model not found` |
| 404 | `entity not found` |
| 413 | `payload too large` |

`kit/reference.py` is the executable definition. When two errors apply, use the
order in the specification.

---

## 6. Benchmark and qualification

### 6.1 Local benchmark

```sh
kit/run_local_benchmark.sh 0-3 4-7
```

This runs conformance, a closed-loop load, a capacity sweep and a large-body
memory-pressure phase. Raw output goes under `results/`.

### 6.2 Local qualification check

```sh
python3 -m venv .venv
.venv/bin/pip install -r kit/requirements.txt
kit/qualify.py --binary build/server --python .venv/bin/python
```

`kit/qualify.py`:

- builds the same nginx baseline image as the organisers;
- runs nginx and your binary under the same 4 GiB sandbox at 1, 2 and 4 cores;
- compares throughput, p50 and p99;
- runs the conformance suite and the slow-client check;
- checks error rate and legacy-protocol refusal.

It writes `results/qualify-<timestamp>/qualification.json`.

Use `--entities 4000000` for a check closer to the official store size. The
default is a small development store.

### 6.3 The qualification rule

You qualify only if, at **each** of 1, 2 and 4 cores:

| Metric | Requirement |
|---|---|
| Throughput | yours ≥ 1.20 × nginx |
| p50 | yours ≤ nginx ÷ 1.20 |
| p99 | yours ≤ nginx ÷ 1.20 |

All three metrics must pass at all three core counts. Capacity is measured and
scored, but it is **not** part of the 20% gate.

There is no published baseline number. The baseline is measured on your own
machine in your own session. Do not compare your absolute numbers with another
team's.

### 6.4 Official session

```sh
p1score check
p1score practice --binary build/server
p1score official
```

- `practice` runs one round and does not count.
- `official` runs ten rounds at 1, 2 and 4 cores and writes
  `p1score-result.json`.
- Upload `p1score-result.json` to the Phase 1 challenge on EvalAI.
- You may run several official sessions; the last upload before the deadline
  counts.

The official session uses a fresh hidden corpus, the pinned nginx baseline, your
release binary and the same 4 GiB limit.

---

## 7. Performance checklist

- [ ] One worker per available core, each with its own `SO_REUSEPORT` socket and
      connection table.
- [ ] Read CPU affinity at startup; do not assume 4 cores.
- [ ] Fixed, reused request buffers. Do not allocate or copy a 64 KiB body per
      request.
- [ ] Batch UDP I/O with `recvmmsg`/`sendmmsg` and GSO/GRO where supported.
- [ ] Keep the entity-store index in memory if it fits; stream the records.
- [ ] In-flight reads instead of blocking a worker on every store read.
- [ ] Batch sink writes where possible, but respond only after the lines for
      that request are durable enough for the run.
- [ ] No crashes, no resets, clean `SIGTERM` within 10 seconds.
- [ ] Error rate at most 0.1%.
- [ ] Legacy HTTP/1.1, TLS 1.0–1.2, TLS 1.3 with `h2`/`http/1.1`, `h3-29` and
      draft QUIC are refused.

---

## 8. Submit

1. Push the tag `phase1-submission` on the commit you want scored.
2. Wait for the release workflow to publish `server-linux-amd64` and its
   checksum.
3. Run an official `p1score` session against that release.
4. Upload `p1score-result.json` to EvalAI.
5. Make sure `REPORT.md`, `AI_USAGE.md`, `transcripts/`, `results/` and your
   tests are committed at the tag.
6. Keep the repository available to the organisers until the results are
   published.

`REPORT.md` is at most one page and fewer than 1,000 words. Every number must
come from a raw output committed under `results/`.

---

## 9. Common mistakes

| Mistake | Result |
|---|---|
| Allocation outside the allowed file | R3 gate failure. |
| Dynamic linking or a missing `Dockerfile.build` | R9 gate failure. |
| Repository over 1 GiB | CI, monitor and fetch fail. |
| TCP listener or old TLS version accepted | Legacy gate failure. |
| Sink line written after the response | C17 failure. |
| Sink files lost on `SIGKILL` | C18 failure. |
| No baseline check at 4 cores | A throughput win can hide a p99 loss; the all-three gate fails. |
| Reporting a baseline from another machine | The result is not comparable and is rejected. |
| Missing AI disclosure or transcripts | Gate failure. |
