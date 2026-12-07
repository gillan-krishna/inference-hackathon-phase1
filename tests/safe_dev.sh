#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
cd "$ROOT_DIR"

# Hard PC-protection defaults (adapted dynamically to Docker Engine NCPU)
SAFE_ENGINE_CPUS=$(docker info --format '{{.NCPU}}' 2>/dev/null || echo 4)
[ "$SAFE_ENGINE_CPUS" -ge 1 ] 2>/dev/null || SAFE_ENGINE_CPUS=4
if [ "$SAFE_ENGINE_CPUS" -ge 8 ]; then
    DEFAULT_SRV_CPUS="0-3"
    DEFAULT_LG_CPUS="4-7"
    DEFAULT_THREADS="4"
elif [ "$SAFE_ENGINE_CPUS" -ge 5 ]; then
    DEFAULT_SRV_CPUS="0-3"
    DEFAULT_LG_CPUS="4-$((SAFE_ENGINE_CPUS - 1))"
    DEFAULT_THREADS="$((SAFE_ENGINE_CPUS - 4))"
else
    DEFAULT_SRV_CPUS="0-$((SAFE_ENGINE_CPUS - 1))"
    DEFAULT_LG_CPUS="$DEFAULT_SRV_CPUS"
    DEFAULT_THREADS="$SAFE_ENGINE_CPUS"
fi

SAFE_CPUS="${SAFE_CPUS:-$DEFAULT_SRV_CPUS}"
SAFE_LOADGEN_CPUS="${SAFE_LOADGEN_CPUS:-$DEFAULT_LG_CPUS}"
SAFE_MEM="${SAFE_MEM:-2g}"
SAFE_ENTITIES="${SAFE_ENTITIES:-50000}"
SAFE_DURATION="${SAFE_DURATION:-10}"
SAFE_WARMUP="${SAFE_WARMUP:-2}"
SAFE_THREADS="${SAFE_THREADS:-$DEFAULT_THREADS}"
SAFE_MAX_WORKERS="${SAFE_MAX_WORKERS:-4}"
SAFE_PORT="${SAFE_PORT:-18443}"
SAFE_CONNECTIONS="${SAFE_CONNECTIONS:-128}"
SAFE_SLOW="${SAFE_SLOW:-16}"
SAFE_LEGACY_PER_SEC="${SAFE_LEGACY_PER_SEC:-10}"

DOCKER_TOUCHED=0

usage() {
    cat <<'EOF'
Usage: tests/safe_dev.sh <command>

Resource-capped local development commands (safe for personal PC):
  build           Build static server via Dockerfile.build (--cpu-quota=400000)
  rulecheck       Build rulecheck image if needed and check R3/R9 (2 CPUs, 1 GiB)
  conformance     Run kit/conformance.py against capped server (2 GiB, 50k entities)
  quick-qualify   Run short capped baseline-vs-candidate check (4 GiB, 50k entities)
  cleanup         Remove any lingering safe-dev-* Docker containers
  -h, --help      Show this help message

PC-protection defaults (override via env if needed):
  SAFE_CPUS=0-3           Server cpuset (4 of 20 logical CPUs)
  SAFE_LOADGEN_CPUS=4-7   Load generator cpuset
  SAFE_MEM=2g             Container memory cap (4g for quick-qualify)
  SAFE_ENTITIES=50000     Small ~40 MiB store instead of 7 GiB
  SAFE_DURATION=10        Short benchmark window (seconds)
  SAFE_WARMUP=2           Short warmup window (seconds)
  SAFE_THREADS=4          Loadgen thread count
  SERVER_MAX_WORKERS=4    Passed to server container
  SERVER_MEM_MB=128       Passed to server container (512 for quick-qualify)
EOF
}

cleanup_containers() {
    if command -v docker >/dev/null 2>&1; then
        local ids
        ids=$(docker ps -aq --filter 'name=^/safe-dev-' 2>/dev/null || true)
        if [ -n "$ids" ]; then
            # shellcheck disable=SC2086
            docker rm -f $ids >/dev/null 2>&1 || true
        fi
    fi
}

cleanup() {
    if [ "$DOCKER_TOUCHED" -eq 1 ]; then
        cleanup_containers
    fi
}
trap cleanup EXIT

find_python() {
    if [ -n "${SAFE_PYTHON:-}" ]; then
        printf '%s\n' "$SAFE_PYTHON"
    elif [ -x ".venv/bin/python" ]; then
        printf '%s\n' ".venv/bin/python"
    else
        printf '%s\n' "python3"
    fi
}

ensure_loadgen() {
    local lg="kit/loadgen/target/release/loadgen"
    if [ ! -x "$lg" ]; then
        echo "== building kit/loadgen (CARGO_BUILD_JOBS=4) =="
        (cd kit/loadgen && CARGO_BUILD_JOBS=4 cargo build --release)
    fi
}

ensure_store_and_certs() {
    local data_dir=".local/safe-data"
    local certs_dir=".local/safe-certs"
    local meta="$data_dir/.entities"
    local have="0"
    if [ -f "$meta" ]; then
        have=$(tr -d '[:space:]' < "$meta")
    fi
    if [ "$have" != "$SAFE_ENTITIES" ] || [ ! -f "$data_dir/entities.store" ] || [ ! -f "$data_dir/entities.keys" ]; then
        mkdir -p "$data_dir"
        python3 kit/make_store.py "$data_dir" --entities "$SAFE_ENTITIES"
        printf '%s\n' "$SAFE_ENTITIES" > "$meta"
    fi
    if [ ! -f "$certs_dir/ca.pem" ] || [ ! -f "$certs_dir/server.crt" ] || [ ! -f "$certs_dir/server.key" ]; then
        kit/make_certs.sh "$certs_dir"
    fi
}

build_candidate_image() {
    local tag="$1"
    [ -f "build/server" ] || { echo "ERROR: build/server not found; run 'tests/safe_dev.sh build' first." >&2; exit 1; }
    local ctx
    ctx=$(mktemp -d "${TMPDIR:-/tmp}/safe-dev-img.XXXXXX")
    cp build/server "$ctx/server"
    chmod 555 "$ctx/server"
    mkdir -p "$ctx/tmp"
    cat > "$ctx/Dockerfile" <<'EOF'
FROM scratch
COPY --chmod=555 server /server
COPY tmp /tmp
USER 10001:10001
ENTRYPOINT ["/server"]
EOF
    docker build -q --platform linux/amd64 --cpu-quota=400000 -t "$tag" "$ctx" >/dev/null
    rm -rf "$ctx"
}

start_server_container() {
    local image="$1"
    local cname="$2"
    local cpuset="$3"
    local mem="$4"
    local sinks_dir="$5"
    local server_mem_mb="$6"

    DOCKER_TOUCHED=1
    docker rm -f "$cname" >/dev/null 2>&1 || true
    rm -rf "$sinks_dir"
    mkdir -p "$sinks_dir"
    chmod 777 "$sinks_dir"

    docker run -d --name "$cname" --platform linux/amd64 \
        --cpuset-cpus "$cpuset" --memory "$mem" --memory-swap "$mem" \
        --pids-limit 4096 --read-only --tmpfs /tmp:size=256m,mode=1777 \
        --cap-drop ALL --security-opt no-new-privileges \
        --ulimit nofile=1048576:1048576 --user 10001:10001 \
        -p "127.0.0.1:${SAFE_PORT}:8443/udp" \
        -e PORT=8443 -e MODELS_DIR=/models \
        -e TLS_CERT_FILE=/certs/server.crt -e TLS_KEY_FILE=/certs/server.key \
        -e DATA_DIR=/data -e SINK_DIR=/sinks \
        -e SERVER_MAX_WORKERS="$SAFE_MAX_WORKERS" \
        -e SERVER_MEM_MB="$server_mem_mb" \
        -v "$PWD/kit/sample/models:/models:ro" \
        -v "$PWD/.local/safe-certs:/certs:ro" \
        -v "$PWD/.local/safe-data:/data:ro" \
        -v "$PWD/$sinks_dir:/sinks" \
        "$image" >/dev/null
}

wait_ready() {
    local lg="kit/loadgen/target/release/loadgen"
    local ca=".local/safe-certs/ca.pem"
    for _ in $(seq 1 150); do
        if "$lg" --mode probe --ca "$ca" --target "127.0.0.1:${SAFE_PORT}" --timeout 1 --threads 1 >/dev/null 2>&1; then
            return 0
        fi
        sleep 0.1
    done
    echo "ERROR: server did not become healthy on 127.0.0.1:${SAFE_PORT}" >&2
    return 1
}

cmd_build() {
    mkdir -p build
    docker build --network=none --progress=plain --cpu-quota=400000 -f Dockerfile.build --output type=local,dest=build . 2>&1 | tee build.log
}

cmd_rulecheck() {
    [ -f "build/server" ] || { echo "ERROR: build/server not found; run 'tests/safe_dev.sh build' first." >&2; exit 1; }
    [ -f "build.log" ] || { echo "ERROR: build.log not found; run 'tests/safe_dev.sh build' first." >&2; exit 1; }
    if ! docker image inspect rulecheck >/dev/null 2>&1; then
        echo "== building rulecheck image =="
        docker build --cpu-quota=400000 -t rulecheck tools/rulecheck
    fi
    docker run --rm --cpus=2 --memory=1g -v "$PWD:/work:ro" rulecheck . --binary build/server --build-log build.log
}

cmd_conformance() {
    local py
    py=$(find_python)
    local server_mem_mb="${SERVER_MEM_MB:-128}"
    local out_dir="results/safe-conformance-$(date -u +%Y%m%dT%H%M%SZ)"
    local sinks_dir=".local/safe-sinks-conf"
    local cname="safe-dev-conf-$$"
    local cimage="safe-dev-candidate:local"

    ensure_loadgen
    ensure_store_and_certs
    build_candidate_image "$cimage"
    mkdir -p "$out_dir"

    start_server_container "$cimage" "$cname" "$SAFE_CPUS" "$SAFE_MEM" "$sinks_dir" "$server_mem_mb"
    if ! wait_ready; then
        docker logs "$cname" 2>&1 | tail -n 50 >&2 || true
        return 1
    fi

    "$py" kit/conformance.py \
        --host 127.0.0.1 --port "$SAFE_PORT" \
        --ca .local/safe-certs/ca.pem \
        --manifest kit/sample/models/manifest.json \
        --corpus kit/sample/corpus.jsonl \
        --store .local/safe-data/entities.store \
        --sinks "$sinks_dir" \
        --json "$out_dir/conformance.json" | tee "$out_dir/conformance.txt"

    docker stop -t 5 "$cname" >/dev/null 2>&1 || true
    docker rm -f "$cname" >/dev/null 2>&1 || true
    echo "Conformance artifacts written to $out_dir"
}

cpuset_for_cores() {
    local cores="$1"
    local end=$((cores - 1))
    if [ "$cores" -gt "$SAFE_ENGINE_CPUS" ]; then
        end=$((SAFE_ENGINE_CPUS - 1))
    fi
    if [ "$end" -le 0 ]; then
        printf '0\n'
    else
        printf '0-%d\n' "$end"
    fi
}

run_loadgen_pinned() {
    local out_json="$1"
    local lg="kit/loadgen/target/release/loadgen"
    local cmd=(
        "$lg" --ca .local/safe-certs/ca.pem
        --target "127.0.0.1:${SAFE_PORT}"
        --corpus kit/sample/corpus.bin
        --threads "$SAFE_THREADS"
        --connections "$SAFE_CONNECTIONS"
        --slow "$SAFE_SLOW"
        --legacy-per-sec "$SAFE_LEGACY_PER_SEC"
        --warmup "$SAFE_WARMUP"
        --duration "$SAFE_DURATION"
        --entities .local/safe-data/entities.keys
        --entity-mix 0.7,20000,0.01
        --entity-seed 1
    )
    if command -v taskset >/dev/null 2>&1; then
        taskset -c "$SAFE_LOADGEN_CPUS" "${cmd[@]}" > "$out_json"
    else
        "${cmd[@]}" > "$out_json"
    fi
}

cmd_quick_qualify() {
    local qq_mem="${SAFE_QUICK_MEM:-4g}"
    local server_mem_mb="${SERVER_MEM_MB:-512}"
    local cores_list="${SAFE_CORES:-1 2 4}"
    local out_dir="results/safe-quick-qualify-$(date -u +%Y%m%dT%H%M%SZ)"
    local cimage="safe-dev-candidate:local"
    local bimage="starter-baseline-nginx:h3"

    ensure_loadgen
    ensure_store_and_certs
    build_candidate_image "$cimage"
    if ! docker image inspect "$bimage" >/dev/null 2>&1; then
        echo "== building baseline nginx image =="
        docker build -q --platform linux/amd64 --cpu-quota=400000 -t "$bimage" kit/baseline-nginx >/dev/null
    fi
    mkdir -p "$out_dir"

    for c in $cores_list; do
        local cset
        cset=$(cpuset_for_cores "$c")
        for role in baseline candidate; do
            local img="$bimage"
            [ "$role" = "candidate" ] && img="$cimage"
            local cname="safe-dev-${role}-${c}c-$$"
            local sinks_dir=".local/safe-sinks-${role}-${c}c"
            echo "== quick-qualify: $role @ ${c} core(s) (server=$cset mem=$qq_mem loadgen=$SAFE_LOADGEN_CPUS threads=$SAFE_THREADS) =="
            start_server_container "$img" "$cname" "$cset" "$qq_mem" "$sinks_dir" "$server_mem_mb"
            if ! wait_ready; then
                docker logs "$cname" 2>&1 | tail -n 50 >&2 || true
                return 1
            fi
            run_loadgen_pinned "$out_dir/${role}-${c}c.json"
            docker stop -t 5 "$cname" >/dev/null 2>&1 || true
            docker logs "$cname" > "$out_dir/${role}-${c}c.log" 2>&1 || true
            docker rm -f "$cname" >/dev/null 2>&1 || true
        done
    done

    python3 - "$out_dir" $cores_list <<'PY' | tee "$out_dir/summary.txt"
import json, sys
from pathlib import Path

out_dir = Path(sys.argv[1])
cores = sys.argv[2:]
print("| Cores | Base RPS | Cand RPS | Thr Ratio | Base p50 (us) | Cand p50 (us) | p50 Ratio | Base p99 (us) | Cand p99 (us) | p99 Ratio | >=1.20x |")
print("|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|")
all_ok = True
for c in cores:
    b = json.loads((out_dir / f"baseline-{c}c.json").read_text())
    d = json.loads((out_dir / f"candidate-{c}c.json").read_text())
    tr = d["throughput_rps"] / b["throughput_rps"] if b["throughput_rps"] else 0.0
    p50r = b["latency_us"]["p50"] / d["latency_us"]["p50"] if d["latency_us"]["p50"] else 0.0
    p99r = b["latency_us"]["p99"] / d["latency_us"]["p99"] if d["latency_us"]["p99"] else 0.0
    ok = (tr >= 1.20) and (p50r >= 1.20) and (p99r >= 1.20)
    all_ok = all_ok and ok
    print(f"| {c} | {b['throughput_rps']:.1f} | {d['throughput_rps']:.1f} | {tr:.2f}x | {b['latency_us']['p50']} | {d['latency_us']['p50']} | {p50r:.2f}x | {b['latency_us']['p99']} | {d['latency_us']['p99']} | {p99r:.2f}x | {'PASS' if ok else 'FAIL'} |")
print(f"\nquick-qualify overall: {'PASS' if all_ok else 'FAIL'}")
PY
    echo "Quick-qualify artifacts written to $out_dir"
}

cmd_cleanup() {
    cleanup_containers
    echo "Cleaned up any safe-dev-* containers."
}

main() {
    if [ $# -lt 1 ]; then
        usage >&2
        exit 2
    fi
    case "$1" in
        -h|--help|help)
            usage
            exit 0
            ;;
        build)
            cmd_build
            ;;
        rulecheck)
            cmd_rulecheck
            ;;
        conformance)
            cmd_conformance
            ;;
        quick-qualify)
            cmd_quick_qualify
            ;;
        cleanup)
            cmd_cleanup
            ;;
        *)
            echo "ERROR: unknown command: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
}

main "$@"
