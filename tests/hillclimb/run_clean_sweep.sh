#!/usr/bin/env bash
set -euo pipefail
export MSYS_NO_PATHCONV=1
export MSYS2_ARG_CONV_EXCL="*"

if [ $# -lt 1 ]; then
    echo "Usage: tests/hillclimb/run_clean_sweep.sh <run_dir>" >&2
    exit 2
fi

OUT_DIR="$1"
ROOT_DIR="$(cd "$(dirname "$0")/../.." && pwd)"
LAB_IMAGE="hillclimb-lab:local"
CAND_IMAGE="hc-candidate:local"
RUN_ID="$(date -u +%Y%m%dT%H%M%SZ)-$$"

host_path() {
    if command -v cygpath >/dev/null 2>&1; then
        cygpath -m "$1"
    else
        printf '%s\n' "$1"
    fi
}

HOST_MODELS="$(host_path "$ROOT_DIR/kit/sample/models")"
HOST_SAMPLE="$(host_path "$ROOT_DIR/kit/sample")"
HOST_CERTS="$(host_path "$ROOT_DIR/.local/hc-certs")"
HOST_DATA="$(host_path "$ROOT_DIR/.local/hc-data-50000")"
SINKS_ROOT="$ROOT_DIR/.local/hc-sinks-$RUN_ID-clean"
mkdir -p "$OUT_DIR" "$SINKS_ROOT"

cleanup() {
    for c in 1 2 4; do
        docker rm -f "hc-srv-clean-${c}c-$RUN_ID" >/dev/null 2>&1 || true
    done
    rm -rf "$SINKS_ROOT" || true
}
trap cleanup EXIT

for c in 1 2 4; do
    case "$c" in
        1) srv_cpus="0";   lg_cpus="1-5"; lg_threads=4 ;;
        2) srv_cpus="0-1"; lg_cpus="2-5"; lg_threads=4 ;;
        4) srv_cpus="0-3"; lg_cpus="4-5"; lg_threads=2 ;;
    esac
    cname="hc-srv-clean-${c}c-$RUN_ID"
    sinks_dir="$SINKS_ROOT/c${c}"
    mkdir -p "$sinks_dir"
    chmod 777 "$sinks_dir" || true
    host_sinks="$(host_path "$sinks_dir")"

    echo "== Clean 256-conn zero-slow sweep @ ${c}c (srv=$srv_cpus lg=$lg_cpus threads=$lg_threads) =="
    docker run -d --name "$cname" --platform linux/amd64 \
        --cpuset-cpus "$srv_cpus" --memory 2g --memory-swap 2g \
        --pids-limit 4096 --read-only --tmpfs /tmp:size=256m,mode=1777 \
        --cap-drop ALL --security-opt no-new-privileges \
        --ulimit nofile=1048576:1048576 --user 10001:10001 \
        -e PORT=8443 -e MODELS_DIR=/models \
        -e TLS_CERT_FILE=/certs/server.crt -e TLS_KEY_FILE=/certs/server.key \
        -e DATA_DIR=/data -e SINK_DIR=/sinks \
        -e SERVER_MAX_WORKERS="$c" -e SERVER_MEM_MB=512 \
        -v "$HOST_MODELS:/models:ro" \
        -v "$HOST_CERTS:/certs:ro" \
        -v "$HOST_DATA:/data:ro" \
        -v "$host_sinks:/sinks" \
        "$CAND_IMAGE" >/dev/null

    docker run --rm --name "hc-lab-probe-$RUN_ID" \
        --network "container:$cname" --cpus=1 --memory=256m \
        -v "$HOST_CERTS:/certs:ro" \
        "$LAB_IMAGE" bash -c '
for _ in $(seq 1 150); do
    if loadgen --mode probe --ca /certs/ca.pem --target 127.0.0.1:8443 --timeout 1 --threads 1 >/dev/null 2>&1; then
        exit 0
    fi
    sleep 0.1
done
exit 1
'

    docker run --rm --name "hc-lab-clean-${c}c-$RUN_ID" \
        --network "container:$cname" --cpuset-cpus "$lg_cpus" --memory 2g \
        -v "$HOST_CERTS:/certs:ro" -v "$HOST_DATA:/data:ro" \
        -v "$HOST_SAMPLE:/sample:ro" \
        "$LAB_IMAGE" loadgen \
        --ca /certs/ca.pem --target 127.0.0.1:8443 \
        --threads "$lg_threads" --entities /data/entities.keys \
        --entity-mix 0.7,20000,0.01 --entity-seed 1 \
        --corpus /sample/corpus.bin --connections 256 --slow 0 \
        --legacy-per-sec 0 --warmup 2 --duration 10 \
        > "$OUT_DIR/clean_${c}c.json"

    docker stop -t 5 "$cname" >/dev/null 2>&1 || true
    docker rm -f "$cname" >/dev/null 2>&1 || true
done

for c in 1 2 4; do
    echo "--- clean_${c}c.json ---"
    cat "$OUT_DIR/clean_${c}c.json"
done
