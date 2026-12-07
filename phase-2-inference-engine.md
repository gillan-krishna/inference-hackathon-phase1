# Phase 2: High-Throughput, Low-Latency ML Inference Engine

**Status:** Current v1.0
**Track:** Internal Hackathon, main round
**Build window:** 14 days, plus benchmark day
**Team size:** 1 to 3 people
**Read with:** `RULES.md`, `submission-and-ai-policy.md`, `hackathon-overview.md`; optional non-binding hints in `hints/phase-2-hints.md`

This document is self-contained. It is the complete Phase 2 problem.

---

## 1. Objective

Build an **ML inference engine**: a server that accepts feature payloads as JSON over HTTP/3, routes each request to the correct model from a set of gradient-boosted tree models, runs inference with that model, and returns the model's output in the HTTP response.

The engine is judged on **per-request latency (p50 and p99)** and **total requests successfully processed in a fixed 20-minute window**, under a standard load generator on dedicated cloud bare-metal hardware.

The models are **not known in advance**. During the build window you receive the model format specification, a sample model set, and a reference harness. The actual benchmark models are supplied on benchmark day. The engine must therefore load and serve any conforming model set at startup, with no model-specific code.

Phase 1 built the HTTP front end. Phase 2 replaces its stub with real tree evaluation, behind the same HTTP/3 contract.

## 2. Who can take part

- Only the **teams that qualified in Phase 1**. Teams are formed before Phase 1 (1 to 3 people) and carry over unchanged; Phase 2 is played by the same team that qualified.
- A team may drop a member between phases, but may not add or swap in anyone who was not on the team during Phase 1.
- A team works in one repository (§10). Every member commits under their own GitHub identity.
- The team's **own Phase 1 code** may be reused. Code from other teams' Phase 1 submissions may not.

## 3. Allowed languages

Only these **ten compiled languages** are allowed. Submissions in any other language are not accepted.

| # | Language | Notes |
|---|---|---|
| 1 | C | |
| 2 | C++ | |
| 3 | Zig | |
| 4 | Rust | |
| 5 | Haskell | garbage-collected (see §5) |
| 6 | Cython | compiled with `--embed`, statically linked against libpython; garbage-collected |
| 7 | Go | garbage-collected |
| 8 | Java | compiled ahead of time to a native static executable (GraalVM `native-image`); garbage-collected |
| 9 | C# | compiled ahead of time with .NET NativeAOT; garbage-collected |
| 10 | Kotlin | compiled with Kotlin/Native; garbage-collected |

Your whole engine is written in one of these languages. Vendored open-source libraries in other languages (for example a C tree-evaluation or QUIC library) are allowed only when compiled into your static binary.

The official reference libraries (`xgboost`, `lightgbm`) are Python packages. You may call them, reimplement their inference, or use a compiler such as Treelite, provided the output matches within tolerance (§8) and the language rule holds.

## 4. Protocol

The engine speaks **HTTP/3** (RFC 9114) over **QUIC version 1** (RFC 9000) with **TLS 1.3** (RFC 8446, RFC 9001) and ALPN `h3`, and nothing else.

### 4.1 Endpoint

| Item | Requirement |
|---|---|
| Transport | HTTP/3 on UDP port `$PORT` (always `8443` on the benchmark host). At least 100 concurrent bidirectional streams per connection and an idle timeout of at least 30 s. |
| Certificate | PEM certificate chain in the file named by `TLS_CERT_FILE`, PEM private key (ECDSA P-256) in `TLS_KEY_FILE`. A fresh pair for `bench.local` is provided per run. |
| Inference | `POST /v1/infer`, `:scheme https`, `content-type: application/json`, with `content-length`. |
| Response | `content-type: application/json`, with `content-length`. |
| Health | `GET /healthz` returns `200` with body `{"status":"ok"}` once **all models are loaded** and the service is ready. |
| Unknown path | `404` with body `{"error":"not found"}`. Other methods on known paths: any 4xx. The connection stays usable. |
| Body size | Bodies up to **64 KiB** must be accepted. Larger bodies are rejected with `413` or `400`, or the stream is reset. |
| Model directory | The value of `MODELS_DIR` (always `/models` on the benchmark host), read-only. |

### 4.2 Protocol versions

Only the current versions are allowed. The benchmark load mixes in connection attempts that use older HTTP, TLS and QUIC versions, about 20 per second. Each must be refused, and any attempt the engine accepts counts as a failed request.

| Attempt | What counts as refused |
|---|---|
| HTTP/1.1 clear text over TCP on the service port | Refused, reset or closed, or any non-2xx response |
| TLS 1.0, 1.1 or 1.2 over TCP | The TLS handshake does not complete |
| TLS 1.3 over TCP with ALPN `h2` or `http/1.1` | The TLS handshake does not complete |
| QUIC v1 with ALPN `h3-29` (draft HTTP/3) | The QUIC handshake fails (`no_application_protocol`) |
| QUIC Initial with version `0xff00001d` or another unknown version | A Version Negotiation packet listing `0x00000001`, or no reply |

The simplest compliant design has no TCP listener at all.

## 5. Development rules

All code the team writes must follow the three rules in `RULES.md`:

| Rule | Summary |
|---|---|
| R3 | All memory allocation in one file; at most 4 GiB |
| R9 | Static binary, vendored dependencies, all warnings as errors from day one |
| R10 | Every line of submitted code is understood by its author |

- **R3 and R9** are checked by **`rulecheck`** (`tools/rulecheck/`) in CI on every push, and by the organisers on your tagged commit with the canonical image. That result is final.
- R10 is checked in the code walkthrough.
- **R3** means every allocation and free is in the allowed allocation file (`alloc.c`, `alloc.cpp`, `alloc.rs`, `alloc.zig`, `alloc.go`, `Alloc.java`, `Alloc.cs`, `Alloc.kt`, `Alloc.hs` or `alloc.pyx`), which defines `alloc_init` and is called from `main` at startup. No other file allocates. The engine container is limited to **4 GiB** of memory.
- **R9** means the binary is static, every dependency is vendored or a submodule, and every compiler warning is an error from the first commit.
- **Building on existing projects** is allowed. Put each one in `dependencies/<name>/` as a git submodule. `rulecheck` skips `dependencies/`, including any patches you make there, and checks only the code the team writes on top. Say in the design note what you took and what you wrote.
- There are **no rule exemptions**. R3 applies to every language, including the garbage-collected languages and Rust.
- A failed rule at the submission tag is a **gate failure**: no score.

These rules shape the engine, not just the HTTP layer:

- **R3** means model loading, tree compilation, lookup-table building and every buffer allocate through the allocation file, inside the 120 s startup budget (§7). The file's allocation functions may be used throughout the run, but no other source file allocates or frees memory. Keep the allocation file small enough to audit.
- **R9** means the engine is one static binary with vendored dependencies and warnings as errors from the first commit.

## 6. Request and response

### 6.1 Request schema

The request body is a single JSON object with exactly four top-level keys. The load generator always emits them in this order, with no whitespace before `request_id` and `features` last:

```json
{"request_id":"7f3c...","model_family":"fraud","model_version":"v3","features":{"amount":1250.5,"merchant_cat":"grocery","age_days":null}}
```

- **`request_id`**: a string, unique per request, echoed back verbatim.
- **`model_family`** and **`model_version`**: strings that together identify one model in the model set (§7).
- **`features`**: a JSON object mapping feature name to value.
  - **Numeric features** are JSON numbers.
  - **Categorical features** are JSON strings. The string is one of the category labels declared in the model file; its position in that label list is the integer code the model was trained on. A string not in the list is a **missing value**.
  - **`null`** is a missing value for either feature type, handled per the library's missing-value semantics (default-direction traversal in XGBoost; default-direction / right-child rules in LightGBM).
- Feature names, order, types and category labels are defined **inside each model file** (§7.3). The request carries no schema of its own.
- Features present in the request but not used by the target model are **ignored**. Features the model needs but the request omits are treated as **missing**.
- Feature count ranges from about 20 to 2 000, and payload size from about 1 KB to 32 KB.

### 6.2 Response schema

**Success (200):**

```json
{"request_id":"7f3c...","model_family":"fraud","model_version":"v3","output":0.0137}
```

`request_id`, `model_family` and `model_version` are echoed byte for byte. `output` is the prediction as returned by the reference library's `predict()` with default arguments, that is **after** the objective's output transform. Raw margins are not accepted.

| Objective | XGBoost `objective` | LightGBM `objective` | `output` |
|---|---|---|---|
| Binary classification | `binary:logistic` | `binary` | one number: probability of the positive class |
| Multiclass classification | `multi:softprob` | `multiclass` | array of K numbers: class probabilities, summing to 1, in class-index order |
| Regression | `reg:squarederror` | `regression` | one number: predicted value |
| Poisson regression | `count:poisson` | `poisson` | one number: predicted rate, strictly positive |

No other objectives appear in the model set. The objective is stored in each model file.

### 6.3 Error responses

The body is `{"request_id":<string or null>,"error":"<exact string>"}`. The `error` value is exactly one of:

| Status | `error` | When |
|---|---|---|
| 400 | `malformed JSON body` | Not valid JSON, or valid JSON that is not an object |
| 400 | `invalid routing fields` | `request_id`, `model_family` or `model_version` missing or not a string |
| 400 | `features must be an object` | `features` missing or not an object |
| 400 | `invalid feature value` | A feature value whose JSON type is wrong for its declared feature type (for example an array or object, or a number where a categorical string is required) |
| 400 | `unsupported content type` | `content-type` present and not `application/json` (parameters such as `; charset=utf-8` are allowed) |
| 404 | `model not found` | Valid request, but `(model_family, model_version)` is not in the model set |
| 413 | `payload too large` | Body over 64 KiB (400 `malformed JSON body` is also accepted) |

When several apply, use the first in this order. `request_id` is included whenever it parsed as a string, otherwise `null`. Any **5xx** counts as a failed request.

### 6.4 Correctness

- The reference output is `predict()` from the pinned official library (`xgboost` or `lightgbm`) on the same input, with categorical features passed as pandas `category` dtype using the label order stored in the model file.
- Numeric outputs must match the reference within **absolute tolerance 1e-4** or **relative tolerance 1e-3**, whichever is looser, per element.
- Status codes and error strings must match the reference exactly. Echoed fields must be byte-identical.
- Correctness is validated on a sampled subset of benchmark responses. A response that fails any check counts as a **failed request**. A team whose sampled error rate exceeds **0.1%** is disqualified from the leaderboard for that run.

The reference harness (§9) is the executable definition of this section.

## 7. Model set

Every model is an **XGBoost** or **LightGBM** gradient-boosted tree ensemble. No other model types appear. Each model file is **self-describing**: it contains the trees, the objective, the base score, the ordered feature-name list, each feature's type, and the ordered category-label list for every categorical feature. The manifest carries routing information only.

### 7.1 Formats

- **XGBoost: JSON**, as produced by `Booster.save_model("model.json")` (XGBoost ≥ 2.0 schema), loadable via `Booster(model_file="model.json")`. Feature names and types (`float` / `int` / `c` for categorical) are in `learner.feature_names` and `learner.feature_types`. Category labels are a booster attribute named `categories`, stored under `learner.attributes.categories` as a JSON-encoded string mapping each categorical feature name to its ordered label list.
- **LightGBM: native text**, as produced by `Booster.save_model("model.txt")`, loadable via `Booster(model_file="model.txt")`. Feature names, feature order and the objective are in the header. Category labels are in the `pandas_categorical` line at the end of the file, one ordered list per categorical feature, in the order those features appear in the header's `feature_names`.

Both formats are human-readable and documented. You may load them with the official libraries or parse them directly into a custom evaluator. All models are trained from pandas DataFrames with categorical columns as `category` dtype, so the stored label lists are exactly what the libraries use when predicting on such a DataFrame.

### 7.2 Directory layout

The model directory is mounted read-only at `/models`:

```
/models/
  manifest.json
  fraud-v3/
    model.json
  credit-v1/
    model.txt
  churn-v2/
    model.json
  ...
```

`manifest.json` is a routing table and nothing more:

```json
{
  "models": [
    { "model_family": "fraud",  "model_version": "v3", "library": "xgboost",  "path": "fraud-v3/model.json" },
    { "model_family": "credit", "model_version": "v1", "library": "lightgbm", "path": "credit-v1/model.txt" },
    { "model_family": "churn",  "model_version": "v2", "library": "xgboost",  "path": "churn-v2/model.json" }
  ]
}
```

`(model_family, model_version)` uniquely identifies one model and selects it for a request.

### 7.3 What is provided

**During the build window (day P2-0):**

- This specification. It pins the exact `xgboost` and `lightgbm` versions used to produce the models (the latest released as of day P2-0). You may build on any library version, or none, provided outputs match within tolerance.
- A **sample model set** of 5 to 10 models in the exact layout of benchmark day, covering all four objectives, a spread of depths, tree counts and feature counts, at least one model with several thousand trees, and at least one model per library using native categorical splits.
- A **sample request corpus** representative of the benchmark distribution.
- The **reference harness** (§9).

**On benchmark day:**

- The actual model set and manifest, in the same layout. Model count, sizes, feature counts and objective mix are within the ranges of the sample set, but the specific models, feature names and labels differ.
- The benchmark request corpus.

Teams **must not** hardcode anything about specific models, features or labels. The engine loads whatever conforming manifest and artifacts are present at `/models` at startup. Model mix is heterogeneous in cost; do not assume uniform per-model cost or per-model request share.

### 7.4 Model transformation

You may parse, convert, compile or re-lay-out the model artifacts **at startup**, within the 120 s readiness budget, provided outputs stay within tolerance. Custom tree evaluators, compiled trees, SIMD layouts and lookup tables are encouraged. **Retraining, pruning, quantising or distilling to a different model is prohibited.** All transformation happens at runtime, since the models are not available before benchmark day.

## 8. Binary contract and sandbox

### 8.1 What you submit

- One file, **`server-linux-amd64`**: a statically linked ELF64 x86-64 executable of at most **256 MiB**, with no `PT_INTERP` and no shared-library dependencies.
- Published as a GitHub release asset by the provided release workflow, from a tag on the team repository, together with `server-linux-amd64.sha256`.
- Reproducible from the tagged commit, offline:

  ```
  docker build --network=none -f Dockerfile.build --output type=local,dest=build .
  ```

  The final stage of `Dockerfile.build` contains only `/server`, and all base images are pinned by digest.

### 8.2 How it is run

| Item | Setting |
|---|---|
| Image | `FROM scratch` containing only your binary at `/server`. No shell, nothing else. |
| Command | `/server` with no arguments. Configuration comes only from the environment. |
| Environment | `PORT=8443`, `MODELS_DIR=/models`, `TLS_CERT_FILE=/certs/server.crt`, `TLS_KEY_FILE=/certs/server.key`. |
| User | Unprivileged uid 10001, no capabilities, `no-new-privileges`. |
| Runtime | A hardware-isolated or user-space-kernel container runtime (Kata/Firecracker or gVisor), not plain `runc`. |
| Filesystem | Root filesystem read-only. `/models` and `/certs` read-only. `/tmp` is a private tmpfs. |
| Machine | A dedicated cloud bare-metal host (§11). The engine should use **all cores** of the machine. |
| Memory | A **4 GiB** cgroup limit for the engine container. |
| Network | Serve HTTP/3 on UDP `0.0.0.0:$PORT`. No route to anything outside the benchmark network. |
| System calls | Normal networking (including `sendmmsg`/`recvmmsg` and UDP GSO/GRO), threading, `epoll` and `io_uring` are allowed. Kernel administration, tracing, `bpf`, mounting and namespace calls are blocked. |

**Requesting host settings.** If your engine depends on a specific host OS or
kernel configuration, you may request it. State every such requirement in your
EvalAI submission, in the `host_requests` field, as an explicit list; a setting
you do not name will not be enabled. Each request is reviewed by the organisers,
granted only if it is safe, does not weaken the sandbox or isolation (§11), and
can be applied identically to every team and to the baseline, and is logged in
your results. A request that is refused does not fail your submission; your
engine must still run under the defaults above. The organisers do not advise on
what to request.

### 8.3 Lifecycle

1. `GET /healthz` returns 200 within **120 seconds** of the process starting, with all models loaded. Startup work (parsing, compiling trees, building tables) must fit in this budget.
2. A **60-second warm-up** precedes the scored window. Warm-up requests are not scored.
3. On `SIGTERM` the engine exits within 10 seconds.
4. The engine must not crash, restart itself, or exit before `SIGTERM`.

### 8.4 Prohibited behaviour

These lead to disqualification:

- Detecting or adapting to the benchmark (by request IDs, timing, source address, or corpus fingerprints).
- Caching of inference results keyed on feature values. Caching of model artifacts and derived structures is allowed; caching of per-request outputs is not.
- Hardcoding anything about specific models, features or labels.
- Retraining, pruning, quantising or distilling the models.
- Executing other programs, reaching the network, persisting data between runs, or probing the sandbox.
- Shipping a binary not built from the tagged commit.

## 9. Testing during the build window

The starter repository gives the team the same tools the organisers use, against public sample data:

| Component | Purpose |
|---|---|
| `kit/sample/` | The sample model set, manifest and request corpus. The benchmark set is generated differently and never published. |
| **Reference harness** | A script that loads each model with the official library, reads the feature schema and category labels from the model file, builds a pandas DataFrame from a request corpus, and emits `predict()` outputs, so the team can self-validate correctness. |
| `kit/conformance.py` | The HTTP/3 conformance suite (§12.1), run against a live engine (`pip install -r kit/requirements.txt`). |
| `kit/make_certs.sh` | Creates a CA and a `bench.local` server certificate, as the harness does for every run. |
| `kit/loadgen/` | The HTTP/3 load generator: closed-loop and think-time modes, slow clients, legacy-protocol attempts, every response verified against the reference. |
| `kit/run_local_benchmark.sh` | A full local run with the official load shape. |
| `tools/rulecheck/` | The rule checker (§5). |

**Practice runs** on the benchmark harness are available during the build window, subject to instance availability, each with a fresh unpublished corpus. Commit your raw outputs; they are scored (§13 D).

## 10. Repository and submission

- The team works in a **private** fork of the Phase 2 starter repository, or continues one member's Phase 1 repository on a new branch with history preserved. Grant the organiser reviewer account Read access within 24 hours of the first commit.
- Commit history is part of the submission and is scored. No force-pushes or history rewriting after access is granted.
- Submit by pushing the tag **`phase2-submission`** on the commit to be scored, after the release workflow succeeds, then entering the commit SHA on the submission form. The SHA is authoritative.
- The EvalAI submission is a small JSON file: the repository, the `phase2-submission` tag, and `host_requests` (an explicit list of any host OS or kernel settings your engine needs; empty if none — see §8.2). Anything not listed there is not enabled.
- Full rules for the repository, the release and binary provenance, the offline rebuild check, and rule disputes are in `submission-and-ai-policy.md`.

### 10.1 AI tools

Coding agents, chat assistants and inline completion are allowed. Their use must be disclosed per member: tools, exact model IDs, token usage, and the complete, unedited transcripts, committed with the code. `AI_USAGE.md` has one summary table per member plus a team total. Undisclosed use, edited transcripts, or fabricated benchmark numbers disqualify the team. Disclosure is a gate: missing or incomplete disclosure means no score.

## 11. Benchmark protocol

### 11.1 Hosts

| Item | Setting |
|---|---|
| Server host | One dedicated cloud bare-metal instance per official run. Planned: `c7i.metal-24xl` (x86-64, Intel Sapphire Rapids, 48 physical cores / 96 vCPUs, 192 GiB). CPU only, no GPU. `linux/amd64` only. |
| Load generator | A separate instance in the same placement group and subnet. The server host holds no corpus and has no network route except answering the load generator. |
| Runtime | The submission runs in the sandbox of §8.2. |

### 11.2 Load profile

| Item | Setting |
|---|---|
| Duration | 20 minutes scored, after a 60 s warm-up. |
| Concurrency | Closed-loop load generator with 256 concurrent QUIC connections. Each connection issues its next request as soon as it receives the previous response. |
| Slow clients | 64 connections hold a partial request open throughout, trickling bytes. |
| Legacy attempts | About 20 older-protocol attempts per second (§4.2). One accepted attempt fails the run. |
| Request mix | Drawn from the benchmark corpus, generated fresh with a secret seed. Model selection follows a fixed, non-uniform distribution whose shape the sample corpus reflects but whose benchmark-day shares are not disclosed. Payloads about 1 KB to 32 KB. |

### 11.3 Metrics

All latency is measured client-side at the load generator, from the first byte of the request stream to the last byte of the response.

| Metric | Definition |
|---|---|
| p50 latency | Median end-to-end latency over successful requests in the scored window. |
| p99 latency | 99th percentile end-to-end latency over successful requests in the scored window. |
| Throughput | Count of **successful** requests (HTTP 200 and passing the correctness check) completed in the 20-minute window. |
| Error rate | Failed requests over total requests. Reported, and a gate (§6.4). |

### 11.4 Gates

Applied before scoring. Failing any gate means no leaderboard score for that run:

1. `rulecheck` passes on the tagged commit and binary.
2. All MUST conformance checks pass (§12.1).
3. Error rate at most **0.1%** over the scored window.
4. The sampled correctness check passes (§6.4).
5. `GET /healthz` returns 200 within 120 s with the benchmark-day model set.
6. No accepted legacy-protocol attempt.
7. Repository access, history, the `phase2-submission` tag and release are in place by the deadline.
8. AI disclosure is complete.
9. The integrity review passes, including the offline rebuild check.

Each team gets **one official scored run**. Practice runs with the sample set are available during the build window.

## 12. Evaluation

### 12.1 Conformance

MUST checks are gates; SHOULD checks earn points (§13 A). They are the HTTP/3 functional checks of the shared conformance suite (health, routing, the exact error responses, keep-alive and concurrent streams, 32 KB and 64 KB payloads, protocol-version rejection, Version Negotiation, and the robustness checks), run against a live engine with the sample model set, plus correctness of `output` against the reference harness.

### 12.2 Benchmark composite

For the official run, a composite of the three metrics, each normalised against the best gated team:

| Component | Weight | Normalisation |
|---|---|---|
| Throughput | 60% | Linear, relative to the best team (yours / best) |
| p99 latency | 25% | Inverse linear, relative to the best team (best / yours) |
| p50 latency | 15% | Inverse linear, relative to the best team (best / yours) |

The best team on every metric scores the full benchmark weight.

## 13. Scoring (100 points)

| | Component | Points | How it is assessed |
|---|---|---|---|
| A | Conformance | 5 | SHOULD checks of the conformance suite. MUST checks are gates. |
| B | Benchmark composite | 60 | §12.2, relative to the best gated team. |
| C | Design note | 15 | Soundness and clarity of the engineering decisions; see the design-note deliverable (§14). |
| D | Development process | 10 | Commit history that shows measure-then-optimise cycles, and benchmark methodology: `RESULTS.md` complete, raw outputs committed, numbers reproducible. |
| E | Code quality and reproducibility | 5 | Clear structure, hot path obvious, offline build works first time, dependencies vendored and pinned. |
| F | AI usage disclosure | 5 | Completeness and traceability of `AI_USAGE.md` and `transcripts/` (§10.1). Full marks for an honest, complete disclosure whatever the amount of AI use. Missing or incomplete disclosure is a gate failure, not a deduction. |

The code walkthrough (where R10 is checked) is part of the integrity review and the gate in §11.4, not a separate scored component. Teams are ranked by total score; ties are broken by the benchmark composite.

**Phase 1 performance carry-over.** The Phase 1 performance component (B, 40 points) measures how far each team was above the 20% nginx bar at 1, 2 and 4 cores. That score is published with the Phase 2 cohort and is the first tie-breaker for the Phase 2 ranking. It is not added to the 100 Phase 2 points; it is the record of the team's measured Phase 1 margin, so a team that qualified with a large margin keeps that advantage when Phase 2 scores are close.

## 14. Deliverables

All committed and present at the `phase2-submission` tag:

1. **Source code**, `hackathon.toml` and `Dockerfile.build`. CI green on the tagged commit.
2. **The release** with `server-linux-amd64` and its checksum, published by the release workflow.
3. **`DESIGN.md`** (max 2 pages): architecture; model loading and tree-evaluation strategy; routing; HTTP/3 and QUIC handling; threading, connection and memory model; key optimisations with the measured effect of each; known limitations.
4. **`RESULTS.md`**: hardware and exact commands; the team's measured p50 / p99 / throughput from practice runs against the sample set, with methodology; raw outputs; what moved the numbers.
5. **`AI_USAGE.md`** and **`transcripts/`**, per `submission-and-ai-policy.md`, per member.
6. **A per-member contribution note** (a short paragraph per member in `README.md`).
7. **Tests**, runnable with a documented command.

## 15. Timeline

| Milestone | When |
|---|---|
| Phase 2 problem, format spec, sample models, reference harness, sample corpus released | P2-0 |
| Deadline to grant organisers repository access | within 24 h of first commit |
| Practice harness available | P2-0 onward |
| Submission deadline (`phase2-submission` tag and release, design note, disclosure) | P2-14 |
| Benchmark day: models released, official runs, results | P2-15 |
