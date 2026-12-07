# Phase 1 hints (non-binding)

These notes do not change any requirement, gate or score in
`phase-1-http-server.md`. That document is authoritative.

- The compute per request is trivial, so this phase is dominated by QUIC packet processing, encryption, syscalls, memory traffic and parsing. Measure before assuming where the time goes.
- Some request bodies are close to the 64 KiB limit. Keep request buffers fixed and reused, and do not allocate or copy the body per request.
- Writing QUIC and TLS 1.3 yourself is not expected. Vendor a mature stack and spend your time on what surrounds it.
  - Prefer stacks with a poll-style API to callback-based ones. They are easier to drive from a fixed event loop and tend to perform better.
    - quiche's Rust API is fully poll-based.
    - Its C API is poll-based except for header iteration, which takes a callback. The same is true of most C QUIC stacks (ngtcp2, nghttp3, lsquic, picoquic, msquic).
    - The garbage-collected stacks are also usable: quic-go, System.Net.Quic, Netty QUIC, and so on.
  - Vendored code is not checked by `rulecheck`, but your code that drives it is.
- Batch UDP I/O (`recvmmsg`/`sendmmsg`, GSO/GRO), one socket per core with `SO_REUSEPORT`, and a connection-ID scheme that routes packets to the right core matter more than JSON tricks.
- Scaling cleanly from 1 to 4 cores is a scored property, not an afterthought. Read your affinity at startup and spawn one worker per core, each with its own `SO_REUSEPORT` socket and its own connection table, sharing nothing on the hot path. A design that serialises on one accept thread or one shared lock will look fine on 1 core and lose badly on 4. On 1 core, make sure you do not spawn more busy threads than cores.
- With 256 closed-loop clients, each sending one request at a time, your throughput ceiling is `256 / latency`. Tail latency matters for throughput, not only for the p99 score.
- The capacity test opens thousands of mostly idle QUIC connections. Per-connection memory and timer handling decide how far you get.
- R3 keeps every allocation in one auditable file. The designs that perform best here also use fixed connection tables, preallocated buffers and explicit state machines.
- The key-order guarantee lets you route before parsing the whole body, but the stub still needs every feature value.
- Commit benchmark scripts and raw outputs as you go. They are scored, and they make `REPORT.md` easy to write.
- The entity store is larger than the 4 GiB limit, and the page cache counts against it. Think about what is worth keeping in memory (the index is small next to the records), and about keeping many reads in flight rather than blocking a worker on each one.
- Writing each request's sink lines with its own `write` call is correct but costs a system call per request. Lines of many requests may share one write, provided each response waits for the write that holds its lines.
