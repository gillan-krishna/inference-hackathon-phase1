#!/usr/bin/env bash
# Local benchmark with the same load shape as the organisers' harness, against
# the public sample. Absolute numbers depend on your machine; compare your own
# runs with each other, not with anyone else's.
#
# The local entity store (kit/make_store.py, .local/data) is small enough to
# sit in your page cache. The benchmark's store is 6 to 8 GiB with a 4 GiB
# memory limit that includes page cache: to see that effect locally, make a
# bigger store (--entities 4000000) and run the server under a memory limit,
# for example `systemd-run --user --scope -p MemoryMax=4G ./build/server`.
#
# The last phase uses kit/sample/corpus-large.bin: about a quarter of the
# requests carry a body close to the 64 KiB limit, to stress request buffers,
# parsing and memory. It runs against a separate sink directory.
#
# For the Phase 1 qualification check (nginx baseline vs your server at 1, 2
# and 4 cores on this machine), use kit/qualify.py. This script is the deeper
# local benchmark: conformance, capacity, sinks and large-body pressure.
#
# usage: kit/run_local_benchmark.sh [SERVER_CPUS] [LOADGEN_CPUS]   e.g. 0-3 4-7
set -euo pipefail
SERVER_CPUS="${1:-0-3}"
LOADGEN_CPUS="${2:-4-7}"
OUT="results/$(date -u +%Y%m%dT%H%M%SZ)"
DATA=.local/data
SINKS=.local/sinks
mkdir -p "$OUT/counts" "$SINKS"
[ -f "$DATA/entities.store" ] || python3 kit/make_store.py "$DATA" --entities 200000

(cd kit/loadgen && cargo build --release)
LG=kit/loadgen/target/release/loadgen
kit/make_certs.sh "$OUT/certs"
CA="$OUT/certs/ca.pem"
ENT=(--entities "$DATA/entities.keys" --entity-mix 0.7,20000,0.01 --entity-seed 1)
LARGE_JSON=kit/sample/corpus-large.jsonl
LARGE_BIN=kit/sample/corpus-large.bin
python3 kit/make_large_corpus.py kit/sample

start_server() {
    rm -f "$SINKS"/sink-*.log
    PORT=8443 MODELS_DIR="$PWD/kit/sample/models" DATA_DIR="$PWD/$DATA" SINK_DIR="$PWD/$SINKS" \
        TLS_CERT_FILE="$OUT/certs/server.crt" TLS_KEY_FILE="$OUT/certs/server.key" \
        taskset -c "$SERVER_CPUS" ./build/server &
    SERVER=$!
    for i in $(seq 1 300); do "$LG" --mode probe --ca "$CA" --timeout 1 >/dev/null && break; sleep 0.1; done
}
trap 'kill $SERVER 2>/dev/null || true' EXIT

start_server
python3 kit/conformance.py --port 8443 --ca "$CA" --manifest kit/sample/models/manifest.json \
    --corpus kit/sample/corpus.jsonl --store "$DATA/entities.store" --sinks "$SINKS" \
    --json "$OUT/conformance.json" | tee "$OUT/conformance.txt"
python3 kit/conformance.py --port 8443 --ca "$CA" --manifest kit/sample/models/manifest.json \
    --corpus "$LARGE_JSON" --store "$DATA/entities.store" --sinks "$SINKS" \
    --json "$OUT/conformance-large.json" | tee "$OUT/conformance-large.txt"
kill "$SERVER"; wait "$SERVER" || true

start_server
ps -o rss= -p "$SERVER" > "$OUT/rss_start.txt"
taskset -c "$LOADGEN_CPUS" "$LG" --ca "$CA" --corpus kit/sample/corpus.bin --connections 256 --slow 64 \
    --legacy-per-sec 20 --warmup 60 --duration 300 "${ENT[@]}" --dump-counts "$OUT/counts/closed.tsv" \
    | tee "$OUT/closed.json"
for users in 500 1000 2000 4000 8000; do
    taskset -c "$LOADGEN_CPUS" "$LG" --ca "$CA" --corpus kit/sample/corpus.bin --mode capacity --legacy-per-sec 20 \
        --users "$users" --think-ms 50-150 --warmup 5 --duration 30 "${ENT[@]}" \
        --dump-counts "$OUT/counts/capacity-$users.tsv" | tee "$OUT/capacity-$users.json"
done
ps -o rss= -p "$SERVER" > "$OUT/rss_end.txt"
kill "$SERVER"; wait "$SERVER" || true
python3 kit/sinkcheck.py --expect kit/sample/sinks.expect --dir "$SINKS" --counts "$OUT/counts" \
    | tee "$OUT/sinkcheck.json" || true

# Memory-pressure phase: large bodies, separate sinks and counters.
SINKS="$OUT/sinks-large"
mkdir -p "$SINKS" "$OUT/counts-large"
start_server
echo "== memory pressure: 60 KiB request bodies =="
taskset -c "$LOADGEN_CPUS" "$LG" --ca "$CA" --corpus "$LARGE_BIN" --connections 256 --slow 64 \
    --legacy-per-sec 20 --warmup 10 --duration 60 "${ENT[@]}" \
    --dump-counts "$OUT/counts-large/closed.tsv" | tee "$OUT/closed-large.json"
for users in 1000 2000 4000; do
    taskset -c "$LOADGEN_CPUS" "$LG" --ca "$CA" --corpus "$LARGE_BIN" --mode capacity --legacy-per-sec 20 \
        --users "$users" --think-ms 0-0 --warmup 5 --duration 30 "${ENT[@]}" \
        --dump-counts "$OUT/counts-large/capacity-$users.tsv" | tee "$OUT/capacity-large-$users.json"
done
ps -o rss= -p "$SERVER" > "$OUT/rss_large_end.txt"
kill "$SERVER"; wait "$SERVER" || true
python3 kit/sinkcheck.py --expect kit/sample/sinks.expect --dir "$SINKS" --counts "$OUT/counts-large" \
    | tee "$OUT/sinkcheck-large.json" || true
{ lscpu; uname -a; } > "$OUT/machine.txt"
echo "raw results in $OUT; commit them and reference them from REPORT.md"
