#!/usr/bin/env bash
# ==============================================================================
# Inference-hack Common Entry Point Script (v1.0)
# ==============================================================================
# Every team submission (ZIP upload or Git repo) exposes this exact interface
# so the isolated benchmark host can build, launch, reload models, and test
# any codebase regardless of language (C, C++, Rust, Zig, Go, Haskell, Cython,
# Java Native Image, C# NativeAOT, Kotlin/Native).
#
# Standard commands invoked by the benchmark runner:
#   ./entrypoint.sh build   -> Build static linux/amd64 ELF at $BUILD_OUT/server
#   ./entrypoint.sh start   -> Start the server using env vars (PORT, MODELS_DIR, ...)
#   ./entrypoint.sh reload  -> Optional hot model reload hook (exit 78 => cold restart)
#   ./entrypoint.sh test    -> Run local unit/contract tests
#   ./entrypoint.sh info    -> Emit JSON metadata read from hackathon.toml
#
# Customize ONLY the build_binary() / reload_models() functions if your team
# needs custom steps beyond Dockerfile.build. Keep the CLI contract unchanged.
# ==============================================================================
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$ROOT_DIR"

BUILD_OUT="${BUILD_OUT:-$ROOT_DIR/build}"
BINARY_PATH="${BINARY_PATH:-$BUILD_OUT/server}"
DOCKERFILE="${DOCKERFILE:-$ROOT_DIR/Dockerfile.build}"

# ------------------------------------------------------------------------------
# 1. Build hook (default: offline Docker build contract from Dockerfile.build)
# ------------------------------------------------------------------------------
build_binary() {
  mkdir -p "$BUILD_OUT"

  if [ ! -f "$DOCKERFILE" ]; then
    echo "ERROR: Missing Dockerfile.build at $DOCKERFILE" >&2
    exit 1
  fi

  echo "[entrypoint] Building offline via $DOCKERFILE -> $BUILD_OUT"
  docker build --network=none \
    -f "$DOCKERFILE" \
    --output "type=local,dest=$BUILD_OUT" \
    "$ROOT_DIR"

  if [ ! -f "$BINARY_PATH" ]; then
    echo "ERROR: Expected static binary at $BINARY_PATH after build" >&2
    exit 1
  fi

  chmod 0755 "$BINARY_PATH"
  echo "[entrypoint] Build complete: $BINARY_PATH ($(wc -c < "$BINARY_PATH") bytes)"
}

# ------------------------------------------------------------------------------
# 2. Start hook (runs the compiled binary with standardized env vars)
# ------------------------------------------------------------------------------
start_server() {
  if [ ! -x "$BINARY_PATH" ]; then
    echo "ERROR: Server binary not found or not executable at $BINARY_PATH. Run './entrypoint.sh build' first." >&2
    exit 1
  fi

  export PORT="${PORT:-8443}"
  export MODELS_DIR="${MODELS_DIR:-$ROOT_DIR/kit/sample/models}"
  export DATA_DIR="${DATA_DIR:-$ROOT_DIR/.local/data}"
  export SINK_DIR="${SINK_DIR:-$ROOT_DIR/.local/sinks}"
  export TLS_CERT_FILE="${TLS_CERT_FILE:-/tmp/certs/server.crt}"
  export TLS_KEY_FILE="${TLS_KEY_FILE:-/tmp/certs/server.key}"

  exec "$BINARY_PATH" "$@"
}

# ------------------------------------------------------------------------------
# 3. Model swap / reload hook
#    Sends SIGHUP to $SERVER_PID for zero-downtime hot manifest reload.
#    Exits 78 if SERVER_PID is unavailable so the runner falls back cleanly.
# ------------------------------------------------------------------------------
reload_models() {
  if [ -n "${SERVER_PID:-}" ] && kill -0 "$SERVER_PID" 2>/dev/null; then
    kill -HUP "$SERVER_PID"
    exit 0
  fi
  exit 78
}

# ------------------------------------------------------------------------------
# 4. Test hook
# ------------------------------------------------------------------------------
run_tests() {
  if [ -f "$ROOT_DIR/run_tests.sh" ]; then
    bash "$ROOT_DIR/run_tests.sh"
  else
    echo "[entrypoint] No run_tests.sh found; skipping unit tests."
  fi
}

# ------------------------------------------------------------------------------
# 5. Info hook (reads language/binary from hackathon.toml)
# ------------------------------------------------------------------------------
print_info() {
  local lang="unknown"
  local bin="build/server"
  if [ -f "$ROOT_DIR/hackathon.toml" ]; then
    lang="$(awk -F'=' '/^[[:space:]]*language[[:space:]]*=/{gsub(/["[:space:]]/, "", $2); print $2; exit}' "$ROOT_DIR/hackathon.toml" || echo "unknown")"
    bin="$(awk -F'=' '/^[[:space:]]*binary[[:space:]]*=/{gsub(/["[:space:]]/, "", $2); print $2; exit}' "$ROOT_DIR/hackathon.toml" || echo "build/server")"
  fi
  printf '{"entrypoint_version":"1.0","language":"%s","binary":"%s","dockerfile":"Dockerfile.build"}\n' "$lang" "$bin"
}

cmd="${1:-help}"
shift || true

case "$cmd" in
  build)  build_binary "$@" ;;
  start)  start_server "$@" ;;
  reload) reload_models "$@" ;;
  test)   run_tests "$@" ;;
  info)   print_info ;;
  *)
    echo "Usage: ./entrypoint.sh {build|start|reload|test|info}" >&2
    exit 2
    ;;
esac
