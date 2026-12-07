# Phase 2 hints (non-binding)

These notes do not change any requirement, gate or score in
`phase-2-inference-engine.md`. That document is authoritative.

- Inference is now real work, but a GBDT ensemble is still memory-bound tree walks. Compile each model at startup into a cache-friendly layout; a flat node array walked iteratively beats a pointer-chasing tree.
- Categorical splits and missing values are where custom evaluators most often diverge from the reference. Validate every objective and both libraries against the reference harness before optimising.
- R3 pushes all model structures and buffers into startup. Size per-connection and per-request scratch from the loaded model's maximum depth, node count and class count, and reuse it.
- The model mix is non-uniform and heterogeneous in cost. A few models may dominate the request share and the per-request cost; profile against the sample mix, but do not hardcode to it.
- Use all cores: one worker per core, each with its own `SO_REUSEPORT` QUIC socket and connection table, sharing only the read-only compiled models.
- The 120 s startup budget is generous but not unlimited with several-thousand-tree models. Parse and compile in parallel across cores.
