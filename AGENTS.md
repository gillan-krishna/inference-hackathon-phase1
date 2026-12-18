# Engineering & Production-Fidelity Rules

These rules apply unconditionally to every agent, subagent, strategy doc, and optimization pass in this repository (Phase 1 and Phase 2).

## 1. Production-Usable Engineering Only (No Benchmark Gaming)

Every optimization must be **sound in a real production inference server** serving live, unpredictable, changing traffic. Passing automated gates (`rulecheck`, conformance, `p1score`) is necessary but **never sufficient** if an optimization breaks the spirit of the specification.

**Explicitly prohibited (even if not caught by automated checks):**
- **Precomputing derived answers ahead of requests**: Never scan the entity store at startup or on a background thread to pre-reduce records into scalar scores, precomputed outputs, or collapsed tables.
- **Caching derived outputs / reduced scalars**: Only raw store data (sorted index, raw `f32` record bytes) may be cached in memory, and it must be populated **strictly on demand** from actual incoming requests. Every request must execute its real computation (Phase 1 `sum_f32_le()` + feature stub sum; Phase 2 full lossless model evaluation).
- **Exploiting benchmark lifecycle artifacts**: Never design around warm-up windows, fixed corpus/entity distributions, static-store assumptions, request ID patterns, client socket counts, or scorer timing.
- **Lossy shortcuts in Phase 2**: Never approximate, quantize, prune, or skip trees/features unless mathematically lossless and exact to spec.

## 2. Adversarial Review Before Adoption

- Internal strategy and handoff documents under `docs/` are **unvetted proposals**, never pre-approved requirements.
- Before implementing any optimization from a strategy doc or profiling review, explicitly verify:
  1. *Would a senior systems engineer ship this in a real production router?*
  2. *Does it obey both the letter and the spirit of `phase-1-http-server.md` / `phase-2-inference-engine.md` and `RULES.md`?*
- If an optimization only wins by bypassing the work the benchmark is measuring, **reject it** and solve the actual systems bottleneck instead (e.g., async non-blocking I/O pools, batching, SIMD, zero-copy parsing, cache-conscious layouts).

## 3. Suspicious-Zero Profiling Audit

Whenever a profile or benchmark shows a required subsystem dropping to near-zero work or syscalls (for example: `pread64 = 0.0/req`, `store_hit = 50 ns`, or `0` disk reads on a cold-store workload), treat it as a **red flag**, not a victory. Immediately inspect the implementing source code to verify the real work is actually happening on demand per request.

## 4. Hard Technical Guardrails

- **R3**: All memory allocation/free lives exclusively in `src/alloc.c` (within the 4 GiB cgroup limit).
- **R9**: Offline static `Dockerfile.build` (`--network=none`), vendored deps, zero warnings under all `-Werror` flags.
- **R10**: Keep every change modular, clean, and explainable in a code walkthrough.
- **C17 / C18**: Sink writes must complete before sending a `200` response and survive mid-load `SIGKILL` with 0 errors.
