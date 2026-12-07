# Pinned nginx baseline (local copy)

This is the same nginx 1.27.5 + njs baseline the organisers run: HTTP/3 only,
TLS 1.3 only, no TCP listener, and the full Phase 1 contract implemented in
`infer.js`. `kit/qualify.py` builds this directory into the image
`starter-baseline-nginx:h3` and runs it on your machine next to your server.

Do not edit these files. The organisers run their own pinned copy, so changing
this one only makes your local comparison wrong. The only supported change is
the resource limit on the `docker run` command in `kit/qualify.py`; it must stay
the same for the baseline and for your server.

The baseline is deliberately a competent stock implementation, not a tuned one.
It keeps the store descriptor open, caches the header and reuses buffers, but
does synchronous I/O on the nginx event loop.
