# Vendored Generated QUIC / TLS Headers

Generated offline from our pinned git submodules in `dependencies/` so static analysis (`rulecheck`) resolves configured headers (`wolfssl/options.h`, `ngtcp2/version.h`, `nghttp3/version.h`) without executing `./configure`.

- **wolfSSL**
  - url: https://github.com/wolfSSL/wolfssl.git
  - version: v5.9.4-stable (commit 3c5eead44904df64e6a5a1f4ebdce377d35a849a)
  - sha256: 62747c444fa61fa9caf48b2d47b98418197f203908fe9db42c8161ba2d873473 (wolfssl/options.h)

- **ngtcp2**
  - url: https://github.com/ngtcp2/ngtcp2.git
  - version: v1.26.0 (commit 6a22a4d7a111f6b52391910e40ad3681a09cfb9c)
  - sha256: f4c2f9c7ae87a9a28b82b33e8e4e3549a3ce8fb29185e6ad1fcebb25510a8afa (ngtcp2/version.h)

- **nghttp3**
  - url: https://github.com/ngtcp2/nghttp3.git
  - version: v1.19.0 (commit dc83309ca5fd2beb91cc5c030a2d30525e9f2a00)
  - sha256: e00b6c49d69eb671e30c6bab797452a3b54b1242ee3d730bbda3ccb98a8d73f5 (nghttp3/version.h)
