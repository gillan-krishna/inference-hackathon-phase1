# Inference Router Hackathon: Phase 1 starter

Fork this repository as a **private** repository, add the organiser reviewer
account with Read access, and build your server here. Read these first:

1. `phase-1-http-server.md`: the problem, the binary contract, scoring.
2. `candidate-guide-phase1.md`: the practical checklist.
3. `RULES.md`: the three development rules (R3, R9, R10), checked by `rulecheck`.
4. `submission-and-ai-policy.md`: repository, submission and AI disclosure rules.

## Layout

| Path | What it is |
|---|---|
| `hackathon.toml` | Your language and source directories. Set it first. |
| `candidate-guide-phase1.md` | Practical Phase 1 checklist and commands. |
| `candidate-guide-phase2.md` | Practical Phase 2 checklist for qualified teams. |
| `Dockerfile.build` | The build contract: offline build, final stage holds only `/server`. |
| `src/`, `include/` | Your code. Checked by `rulecheck`. |
| `dependencies/` | Existing projects you build on, each a git submodule (`git submodule add <url> dependencies/<name>`). Not checked by `rulecheck`, including your patches to them. Clone with `git clone --recurse-submodules`. |
| `vendor/` | Other vendored dependencies: package-manager vendor output, or one directory each with `VENDOR.md`. |
| `tests/`, `run_tests.sh` | Your tests. |
| `tools/rulecheck/` | The rule checker. Do not modify it; the organisers run their own copy. |
| `kit/conformance.py` | Functional checks, the same ones the organisers run (`pip install -r kit/requirements.txt`). |
| `kit/make_certs.sh` | Creates a CA and server certificate the way the harness does. |
| `kit/reference.py` | Executable definition of validation, routing and the stub output. |
| `kit/sample/` | Public sample manifest and 1 000-request corpus. |
| `kit/loadgen/` | The load generator the organisers use. |
| `kit/baseline-nginx/` | The pinned nginx baseline, so you can measure it on your own machine. Do not edit it. |
| `kit/qualify.py` | Measures the nginx baseline and your server at 1, 2 and 4 cores on this machine, then applies the 20% qualification rule. |
| `kit/run_local_benchmark.sh` | Local benchmark with the official load shape, including large bodies. |
| `REPORT.md` (Phase 1); `DESIGN.md`, `RESULTS.md` (Phase 2); `AI_USAGE.md`, `transcripts/` | Required deliverables. |

## Protocol

Your server speaks HTTP/3 over QUIC v1 with TLS 1.3 only, on UDP port `$PORT`, using the
certificate in `$TLS_CERT_FILE` and `$TLS_KEY_FILE`. Older HTTP, TLS and QUIC versions must be
refused; the benchmark load includes such attempts. Vendor a QUIC/HTTP-3 stack (prefer a
poll-style API, such as quiche's Rust API; see the hints in phase-1-http-server.md).

## Allowed languages

Only these ten compiled languages are allowed: C, C++, Zig, Rust, Haskell,
Cython, Go, Java, C#, Kotlin. Java, C# and Kotlin must be compiled ahead of
time to a native static executable (GraalVM `native-image --static`, .NET
NativeAOT, Kotlin/Native).

## Build examples for Dockerfile.build

Pin every base image by digest (`docker pull IMAGE` prints it).

| Language | Base image idea | Static link |
|---|---|---|
| C, C++ | `gcc` or `alpine` with `build-base` | `-static` (musl on Alpine is simplest) |
| Rust | `rust` with the `x86_64-unknown-linux-musl` target | `cargo build --release --offline --target x86_64-unknown-linux-musl` |
| Zig | an image with the Zig release tarball | `-target x86_64-linux-musl` |
| Go | `golang` | `CGO_ENABLED=0 go build -mod=vendor` |
| Haskell | an Alpine GHC image you build and publish yourself | `-static -optl-static` |
| Cython | a Python image with a static libpython | `cython --embed`, link libpython statically |
| Java | GraalVM native-image with musl | `native-image --static --libc=musl` |
| C# | .NET SDK with NativeAOT for `linux-musl-x64` | `PublishAot=true`, `StaticExecutable=true` |
| Kotlin | Kotlin/Native toolchain image | `-linker-options -static` |

If your toolchain is not in any public image, publish your own toolchain image
from a `Dockerfile.toolchain` committed to this repository and pin it by digest.

## Repository limits

- Keep the Git repository at or below **1 GiB**. CI fails above this, and the
  organisers' monitor flags it. Git LFS is not permitted.
- Commit small raw outputs under `results/`; do not commit generated data or
  large binaries.

## Memory allocation (R3)

All allocation and free code goes in one file:

| Language | Allocation file |
|---|---|
| C | `alloc.c` (declarations in `alloc.h`) |
| C++ | `alloc.cpp` (declarations in `alloc.hpp`) |
| Rust | `alloc.rs` |
| Zig | `alloc.zig` |
| Go | `alloc.go` |
| Java | `Alloc.java` |
| C# | `Alloc.cs` |
| Kotlin | `Alloc.kt` |
| Haskell | `Alloc.hs` |
| Cython | `alloc.pyx` (declarations in `alloc.pxd`) |

The file must define `alloc_init`, and `main` must call it before the server
starts accepting requests. No other file may allocate or free memory. The
server may use at most **4 GiB** of memory in total.

## Every day

```
docker build --network=none -f Dockerfile.build --output type=local,dest=build .
docker build -t rulecheck tools/rulecheck
docker run --rm -v "$PWD:/work:ro" rulecheck . --binary build/server
kit/qualify.py --binary build/server
kit/run_local_benchmark.sh 0-3 4-7
```

`kit/qualify.py` builds and runs the same nginx image as the organisers, then
runs your binary under the same 4 GiB sandbox at 1, 2 and 4 cores. It prints a
table of throughput, p50 and p99 ratios, runs the conformance suite and the
slow-client comparison, and says whether you clear the local 20% bar on all
three metrics at every core count **and** pass the other gates. The official
session uses `p1score`, more rounds and a fresh corpus; this script is the quick
check. Pass `--python <venv>/bin/python` if aioquic is not in your default
Python.

## Practice runs on the benchmark host

Open an issue titled "Benchmark results" with the label `benchmark`, then push
a tag named `p1-practice-<n>`. The release workflow publishes your binary; the
organisers' queue benchmarks it on the official host with a fresh, unpublished
corpus and posts aggregate results on that issue. Two practice runs per day.

## Submitting

Push the tag `phase1-submission` on the commit you want scored, wait for the
release workflow to finish, and enter the commit SHA on the submission form.
