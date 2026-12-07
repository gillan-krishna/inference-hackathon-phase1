# Candidate Guide: Phase 2

**Audience:** Teams that qualified in Phase 1.
**Goal:** Replace the Phase 1 stub output with real gradient-boosted tree
inference, behind the same HTTP/3 contract, and submit a static binary for the
final benchmark.

The authoritative specification is `phase-2-inference-engine.md`. This guide is
the practical checklist. If this guide and the specification disagree, the
specification wins.

---

## 1. Who takes part

- Only teams that passed all Phase 1 gates.
- The same team continues. You may drop a member, but you may not add or swap in
  someone who was not on the Phase 1 team.
- You may reuse your own Phase 1 code. You may not reuse another team's Phase 1
  code.
- You may continue one member's Phase 1 repository on a new branch with history
  preserved, or use the Phase 2 starter repository.

Commit history is part of the submission. No force-pushes or history rewriting
after organiser access is granted.

---

## 2. What changes from Phase 1

| Item | Phase 1 | Phase 2 |
|---|---|---|
| Output | Stub value from the specification | Real `predict()` from the model |
| Models | None | XGBoost JSON and LightGBM native text, mounted at `/models` |
| Startup | 30 seconds | **120 seconds**, with all models loaded |
| Benchmark | 10 rounds at 1, 2 and 4 cores, on your machine | One 20-minute run on organiser bare metal |
| Binary size | At most 64 MiB | At most 256 MiB |
| Scoring | 70 points, qualification | 100 points, final leaderboard |

The HTTP/3 contract, the entity store, the sink files, the 4 GiB limit and rules
R3/R9/R10 stay.

---

## 3. Rules

The rule set is **R3, R9 and R10**.

| Rule | What it means in Phase 2 |
|---|---|
| **R3** | Every allocation and free is in the allowed allocation file, which defines `alloc_init` and is called from `main`. Model loading, tree compilation, lookup tables and every buffer allocate through it. No other file allocates. The container is limited to 4 GiB. |
| **R9** | One static binary, all dependencies vendored or git submodules, every compiler warning is an error from the first commit. |
| **R10** | You understand every line you submit. Shortlisted teams do a code walkthrough. |

There are no exemptions. Do not retrain, prune, quantise or distill the models.
Do not hardcode model names, feature names or category labels. Do not cache
inference results keyed on feature values. Caching model artifacts and derived
structures is allowed.

Check your code:

```sh
docker build -t rulecheck tools/rulecheck
docker run --rm -v "$PWD:/work:ro" rulecheck . --binary build/server
```

---

## 4. Model set and request path

The model directory is read-only at `/models`:

```
/models/
  manifest.json
  fraud-v3/model.json
  credit-v1/model.txt
  ...
```

`manifest.json` is only a routing table. Each model file is self-describing. It
contains the trees, objective, base score, ordered feature names, feature types
and ordered category labels.

Request:

```json
{"request_id":"7f3c...","model_family":"fraud","model_version":"v3",
 "features":{"amount":1250.5,"merchant_cat":"grocery","age_days":null}}
```

Response:

```json
{"request_id":"7f3c...","model_family":"fraud","model_version":"v3",
 "output":1257.5,"entity_score":-4211.0390625}
```

Rules that matter most:

- Echo `request_id`, `model_family` and `model_version` byte for byte.
- Numeric features are JSON numbers. Categorical features are JSON strings and
  map to the category-label order stored in the model file.
- `null` is a missing value. Follow the library's missing-value semantics.
- A string not in the category list is a missing value.
- Numeric output tolerance is absolute `1e-4` or relative `1e-3`, whichever is
  looser.
- Status codes and error strings must match the reference exactly.
- Sampled correctness errors above **0.1%** disqualify the run.

The exact error strings are the same as Phase 1:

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

---

## 5. Binary contract

- One file: `server-linux-amd64`, a static ELF64 x86-64 executable.
- At most **256 MiB**.
- No `PT_INTERP`, no shared-library dependencies.
- Published as a GitHub release asset with `server-linux-amd64.sha256`.
- Reproducible offline:

  ```sh
  docker build --network=none -f Dockerfile.build \
    --output type=local,dest=build .
  ```

The runtime image is `FROM scratch` and contains only `/server`. The process runs
as uid 10001 with no capabilities. The root filesystem is read-only. `/models`
and `/certs` are read-only. `/tmp` is a private tmpfs.

Environment:

```
PORT=8443
MODELS_DIR=/models
TLS_CERT_FILE=/certs/server.crt
TLS_KEY_FILE=/certs/server.key
```

Lifecycle:

1. `GET /healthz` returns 200 within **120 seconds**, with all models loaded.
2. A 60-second warm-up follows. It is not scored.
3. On `SIGTERM`, exit within 10 seconds.
4. Do not crash, restart or exit before `SIGTERM`.

---

## 6. Development

Start from your Phase 1 server. Replace the stub output with model inference.

Suggested order:

1. Load `manifest.json` and every model at startup.
2. Validate model files against the sample set.
3. Build a tree layout that is cache-friendly: flat node arrays, iterative walk,
   no pointer chasing.
4. Handle numeric and categorical features, missing values and both libraries.
5. Compare every sample request against the reference harness before optimising.
6. Add SIMD or lookup tables only after correctness is stable.
7. Measure with the same load shape as the benchmark.

The sample model set and reference harness are released at the start of Phase 2.
Use them. Do not tune to specific model names, feature names or labels.

---

## 7. Local testing

```sh
docker build --network=none -f Dockerfile.build \
  --output type=local,dest=build .

kit/make_certs.sh /tmp/certs

PORT=8443 \
MODELS_DIR="$PWD/kit/sample/models" \
TLS_CERT_FILE=/tmp/certs/server.crt \
TLS_KEY_FILE=/tmp/certs/server.key \
./build/server
```

Run the conformance suite:

```sh
python3 kit/conformance.py --port 8443 --ca /tmp/certs/ca.pem \
  --manifest kit/sample/models/manifest.json \
  --corpus kit/sample/corpus.jsonl \
  --store /tmp/data/entities.store --sinks /tmp/sinks
```

Run the local benchmark:

```sh
kit/run_local_benchmark.sh 0-3 4-7
```

Run the local qualification check against nginx:

```sh
python3 -m venv .venv
.venv/bin/pip install -r kit/requirements.txt
kit/qualify.py --binary build/server --python .venv/bin/python
```

The local check is for development. Phase 2 is scored by the organisers on
bare metal.

---

## 8. Benchmark protocol

| Item | Setting |
|---|---|
| Host | Dedicated cloud bare metal, `linux/amd64` |
| Duration | 20 minutes scored, after a 60-second warm-up |
| Concurrency | 256 closed-loop QUIC connections |
| Slow clients | 64 connections hold a partial request open |
| Legacy attempts | About 20 per second; one accepted attempt fails the run |
| Request mix | Fresh corpus, payloads about 1 KB to 32 KB |
| Memory | 4 GiB cgroup limit |
| Model directory | `/models`, read-only |

Metrics:

- p50 latency, client-side, over successful requests;
- p99 latency, client-side, over successful requests;
- throughput, successful requests in the scored window;
- error rate, failed requests over total requests.

The benchmark composite is:

| Component | Weight |
|---|---:|
| Throughput | 60% |
| p99 | 25% |
| p50 | 15% |

Each metric is normalised against the best gated team.

---

## 9. Scoring and gates

100 points:

| Component | Points |
|---|---:|
| Conformance (SHOULD checks) | 5 |
| Benchmark composite | 60 |
| Design note | 15 |
| Development process and benchmark methodology | 10 |
| Code quality and reproducibility | 5 |
| AI usage disclosure | 5 |

Gates:

- [ ] `rulecheck` passes on the tagged commit.
- [ ] All MUST conformance checks pass.
- [ ] Error rate at most 0.1%.
- [ ] Sampled correctness check passes.
- [ ] `GET /healthz` returns 200 within 120 seconds.
- [ ] No accepted legacy-protocol attempt.
- [ ] Repository access, history, `phase2-submission` tag and release are in
      place by the deadline.
- [ ] AI disclosure is complete.
- [ ] Integrity review and offline rebuild pass.

The Phase 1 performance score is the first tie-breaker for Phase 2 ranking. It
is not added to the Phase 2 100 points.

---

## 10. Deliverables

At the `phase2-submission` tag:

- [ ] Source code, `hackathon.toml` and `Dockerfile.build`; CI green.
- [ ] Release with `server-linux-amd64` and its checksum.
- [ ] `DESIGN.md`, at most 2 pages: architecture, model loading, tree evaluation,
      routing, threading, memory model, key optimisations and limitations.
- [ ] `RESULTS.md`: hardware, exact commands, measured p50/p99/throughput,
      methodology, raw outputs and what moved the numbers.
- [ ] `AI_USAGE.md` and `transcripts/`, per member.
- [ ] A short per-member contribution note in `README.md`.
- [ ] Tests, runnable with a documented command.

Submit on EvalAI with the repository, the `phase2-submission` tag and any
`host_requests`. A host setting you do not list is not enabled.

---

## 11. Common mistakes

| Mistake | Result |
|---|---|
| Hardcoding model names, features or labels | Disqualification. |
| Caching per-request outputs | Disqualification. |
| Retraining or quantising a model | Disqualification. |
| Allocation outside the allowed file | R3 gate failure. |
| Dynamic linking or missing `Dockerfile.build` | R9 gate failure. |
| Startup over 120 seconds | Gate failure. |
| Crash, restart or slow `SIGTERM` | Run fails. |
| One accepted old HTTP/TLS/QUIC attempt | Run fails. |
| Missing AI disclosure or transcripts | No score. |
| A binary that does not match the tagged source | Disqualification. |
