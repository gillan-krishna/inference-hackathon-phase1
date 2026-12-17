#!/usr/bin/env bash
set -euo pipefail

export MSYS_NO_PATHCONV=1
export MSYS2_ARG_CONV_EXCL="*"

ROOT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
cd "$ROOT_DIR"

MODE="fast"
REFRESH_BASELINE=0
SKIP_PROFILE=0
STAGE_ID=""
STAGE_SLUG=""
STAGE_TITLE=""
STAGE_MODIFIED=""
STAGE_FILES=""

LAB_IMAGE="hillclimb-lab:local"
BASE_IMAGE="starter-baseline-nginx:h3"
RULE_IMAGE="rulecheck"
CAND_IMAGE="hc-candidate:local"
RUN_ID="$(date -u +%Y%m%dT%H%M%SZ)-$$"

usage() {
    cat <<'EOF'
Usage: tests/hillclimb/run_hillclimb.sh [MODE] [OPTIONS]

Modes (default: fast):
  sanitize       Build + rulecheck + -fanalyzer + ASan/UBSan + conformance.py
  fast           Stage 1 safety + A/B 1/2/4c (50k entities, 2g, 10s) + multi-profiler
  cold-io        Stage 1 safety + A/B 1/2/4c (1M entities ~1.5 GiB in 1g cgroup) + profiler
  full-gate      Stage 1 + A/B 1/2/4c (4g) + profiler + slow-client C12 + large-body + SIGKILL C18
  profile-only   Build server-prof + run multi-profiler telemetry at 4 cores only

Options:
  --refresh-baseline       Re-run stock nginx baseline instead of using mode cache
  --skip-profile           Skip Stage 3 (server-prof + collect_telemetry.sh)
  --stage-id ID            Log run into results/stages/ and docs/optimization-stages-log.md
  --stage-slug SLUG        Short stage slug for charts (defaults to --stage-id)
  --stage-title TITLE      Human-readable stage title
  --stage-modified TEXT    Summary of modifications made in this stage
  --stage-files FILES      Comma-separated list of modified files
  -h, --help               Show this help message
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        sanitize|fast|cold-io|full-gate|profile-only)
            MODE="$1"
            shift
            ;;
        --refresh-baseline)
            REFRESH_BASELINE=1
            shift
            ;;
        --skip-profile)
            SKIP_PROFILE=1
            shift
            ;;
        --stage-id)
            [ $# -ge 2 ] || { echo "ERROR: --stage-id requires a value" >&2; exit 2; }
            STAGE_ID="$2"
            shift 2
            ;;
        --stage-slug)
            [ $# -ge 2 ] || { echo "ERROR: --stage-slug requires a value" >&2; exit 2; }
            STAGE_SLUG="$2"
            shift 2
            ;;
        --stage-title)
            [ $# -ge 2 ] || { echo "ERROR: --stage-title requires a value" >&2; exit 2; }
            STAGE_TITLE="$2"
            shift 2
            ;;
        --stage-modified)
            [ $# -ge 2 ] || { echo "ERROR: --stage-modified requires a value" >&2; exit 2; }
            STAGE_MODIFIED="$2"
            shift 2
            ;;
        --stage-files)
            [ $# -ge 2 ] || { echo "ERROR: --stage-files requires a value" >&2; exit 2; }
            STAGE_FILES="$2"
            shift 2
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "ERROR: unknown argument: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
done

host_path() {
    if command -v cygpath >/dev/null 2>&1; then
        cygpath -m "$1"
    else
        printf '%s\n' "$1"
    fi
}

if ! docker info >/dev/null 2>&1; then
    echo "ERROR: Docker daemon is not running or unreachable." >&2
    echo "Please start Docker Desktop and wait until 'docker info' succeeds, then retry." >&2
    exit 1
fi

ENGINE_CPUS=$(docker info --format '{{.NCPU}}' 2>/dev/null || echo 4)
[ "$ENGINE_CPUS" -ge 1 ] 2>/dev/null || ENGINE_CPUS=4

OUT_SRV_CPUS="0"
OUT_LG_CPUS="0"
OUT_LG_THREADS=1

cpuset_layout_for_cores() {
    local req_cores="$1"
    local srv_end lg_start lg_end lg_cnt
    if [ "$req_cores" -lt "$ENGINE_CPUS" ]; then
        srv_end=$((req_cores - 1))
        if [ "$srv_end" -eq 0 ]; then
            OUT_SRV_CPUS="0"
        else
            OUT_SRV_CPUS="0-${srv_end}"
        fi
        lg_start="$req_cores"
        lg_end=$((ENGINE_CPUS - 1))
        if [ "$lg_start" -eq "$lg_end" ]; then
            OUT_LG_CPUS="${lg_start}"
        else
            OUT_LG_CPUS="${lg_start}-${lg_end}"
        fi
        lg_cnt=$((lg_end - lg_start + 1))
    else
        srv_end=$((ENGINE_CPUS - 1))
        if [ "$srv_end" -eq 0 ]; then
            OUT_SRV_CPUS="0"
        else
            OUT_SRV_CPUS="0-${srv_end}"
        fi
        OUT_LG_CPUS="$OUT_SRV_CPUS"
        lg_cnt="$ENGINE_CPUS"
    fi
    if [ "$lg_cnt" -gt 4 ]; then
        OUT_LG_THREADS=4
    elif [ "$lg_cnt" -lt 1 ]; then
        OUT_LG_THREADS=1
    else
        OUT_LG_THREADS="$lg_cnt"
    fi
}

TMP_CTX=""
cleanup() {
    local ids=""
    ids=$(docker ps -aq --filter 'name=^/hc-srv-' 2>/dev/null || true)
    if [ -n "$ids" ]; then
        # shellcheck disable=SC2086
        docker rm -f $ids >/dev/null 2>&1 || true
    fi
    ids=$(docker ps -aq --filter 'name=^/hc-lab-' 2>/dev/null || true)
    if [ -n "$ids" ]; then
        # shellcheck disable=SC2086
        docker rm -f $ids >/dev/null 2>&1 || true
    fi
    if [ -n "$TMP_CTX" ] && [ -d "$TMP_CTX" ]; then
        rm -rf "$TMP_CTX"
    fi
}
trap cleanup EXIT

# Mode physics parameters (PC-safe defaults)
SRV_MEM="2g"
SRV_MEM_MB="512"
ENTITIES=50000
DURATION=10
WARMUP=2
CONNECTIONS=128
SLOW=16
LEGACY_PER_SEC=10

case "$MODE" in
    sanitize)
        SRV_MEM="2g"
        SRV_MEM_MB="256"
        ENTITIES=50000
        ;;
    fast)
        SRV_MEM="2g"
        SRV_MEM_MB="512"
        ENTITIES=50000
        DURATION=10
        WARMUP=2
        CONNECTIONS=128
        SLOW=16
        LEGACY_PER_SEC=10
        ;;
    cold-io)
        SRV_MEM="1g"
        SRV_MEM_MB="256"
        ENTITIES=1000000
        DURATION=10
        WARMUP=2
        CONNECTIONS=128
        SLOW=16
        LEGACY_PER_SEC=10
        ;;
    full-gate)
        SRV_MEM="4g"
        SRV_MEM_MB="512"
        ENTITIES=200000
        DURATION=15
        WARMUP=3
        CONNECTIONS=256
        SLOW=64
        LEGACY_PER_SEC=20
        ;;
    profile-only)
        SRV_MEM="2g"
        SRV_MEM_MB="512"
        ENTITIES=50000
        DURATION=5
        CONNECTIONS=128
        ;;
esac

OUT_REL="results/hillclimb/runs/$RUN_ID-$MODE"
OUT_DIR="$ROOT_DIR/$OUT_REL"
DATA_DIR="$ROOT_DIR/.local/hc-data-$ENTITIES"
CERTS_DIR="$ROOT_DIR/.local/hc-certs"
SINKS_ROOT="$ROOT_DIR/.local/hc-sinks-$RUN_ID"
CACHE_DIR="$ROOT_DIR/results/hillclimb/baseline_cache/$MODE"

mkdir -p "$OUT_DIR" "$DATA_DIR" "$CERTS_DIR" "$SINKS_ROOT" "$CACHE_DIR"

HOST_ROOT=$(host_path "$ROOT_DIR")
HOST_OUT=$(host_path "$OUT_DIR")
HOST_DATA=$(host_path "$DATA_DIR")
HOST_CERTS=$(host_path "$CERTS_DIR")
HOST_MODELS=$(host_path "$ROOT_DIR/kit/sample/models")
HOST_SAMPLE=$(host_path "$ROOT_DIR/kit/sample")

ensure_images() {
    local lab_ver=""
    if docker image inspect "$LAB_IMAGE" >/dev/null 2>&1; then
        lab_ver=$(docker image inspect --format '{{index .Config.Labels "hc.lab.version"}}' "$LAB_IMAGE" 2>/dev/null || true)
    fi
    if [ "$lab_ver" != "2" ]; then
        echo "== Building $LAB_IMAGE (v2: fp-debug deps, --cpu-quota=400000) =="
        docker build --cpu-quota=400000 -f tests/hillclimb/Dockerfile.lab -t "$LAB_IMAGE" .
    fi
    if [ "$MODE" != "sanitize" ] && [ "$MODE" != "profile-only" ]; then
        if ! docker image inspect "$BASE_IMAGE" >/dev/null 2>&1; then
            echo "== Building $BASE_IMAGE (--cpu-quota=400000) =="
            docker build -q --platform linux/amd64 --cpu-quota=400000 -t "$BASE_IMAGE" kit/baseline-nginx >/dev/null
        fi
    fi
    if [ "$MODE" != "profile-only" ]; then
        if ! docker image inspect "$RULE_IMAGE" >/dev/null 2>&1; then
            echo "== Building $RULE_IMAGE (--cpu-quota=400000) =="
            docker build --cpu-quota=400000 -t "$RULE_IMAGE" tools/rulecheck
        fi
    fi
}

ensure_store_and_certs() {
    local meta="$DATA_DIR/.entities"
    local have="0"
    if [ -f "$meta" ]; then
        have=$(tr -d '[:space:]' < "$meta")
    fi
    if [ "$have" != "$ENTITIES" ] || [ ! -f "$DATA_DIR/entities.store" ] || [ ! -f "$DATA_DIR/entities.keys" ]; then
        echo "== Generating entity store ($ENTITIES entities) inside $LAB_IMAGE =="
        docker run --rm --name "hc-lab-store-$RUN_ID" --cpus=4 --memory=2g \
            -v "$HOST_ROOT:/work:ro" -v "$HOST_DATA:/data" \
            "$LAB_IMAGE" python3 /work/kit/make_store.py /data --entities "$ENTITIES"
        printf '%s\n' "$ENTITIES" > "$meta"
    fi
    if [ ! -f "$CERTS_DIR/ca.pem" ] || [ ! -f "$CERTS_DIR/server.crt" ] || [ ! -f "$CERTS_DIR/server.key" ]; then
        echo "== Generating TLS certs inside $LAB_IMAGE =="
        docker run --rm --name "hc-lab-certs-$RUN_ID" --cpus=2 --memory=512m \
            -v "$HOST_ROOT:/work:ro" -v "$HOST_CERTS:/certs" \
            "$LAB_IMAGE" bash /work/kit/make_certs.sh /certs
    fi
}

write_meta() {
    local git_sha="unknown"
    local git_dirty="unknown"
    if command -v git >/dev/null 2>&1 && git rev-parse --is-inside-work-tree >/dev/null 2>&1; then
        git_sha=$(git rev-parse --short HEAD 2>/dev/null || echo "unknown")
        if git diff --quiet --ignore-submodules HEAD 2>/dev/null; then
            git_dirty="false"
        else
            git_dirty="true"
        fi
    fi
    cat > "$OUT_DIR/meta.json" <<EOF
{
  "run_id": "$RUN_ID",
  "mode": "$MODE",
  "git_sha": "$git_sha",
  "git_dirty": $git_dirty,
  "entities": $ENTITIES,
  "server_memory": "$SRV_MEM",
  "server_mem_mb": $SRV_MEM_MB,
  "duration_s": $DURATION,
  "warmup_s": $WARMUP,
  "connections": $CONNECTIONS,
  "slow_clients": $SLOW,
  "legacy_per_sec": $LEGACY_PER_SEC
}
EOF
}

build_candidate_scratch() {
    echo "== Building static release binary via Dockerfile.build (--network=none --cpu-quota=400000) =="
    mkdir -p "$ROOT_DIR/build"
    docker build --network=none --progress=plain --cpu-quota=400000 \
        -f Dockerfile.build --output type=local,dest=build . 2>&1 | tee "$OUT_DIR/build.log"
    [ -f "$ROOT_DIR/build/server" ] || { echo "ERROR: build/server not produced" >&2; exit 1; }

    TMP_CTX=$(mktemp -d "${TMPDIR:-/tmp}/hc-cand-img.XXXXXX")
    cp "$ROOT_DIR/build/server" "$TMP_CTX/server"
    chmod 555 "$TMP_CTX/server"
    mkdir -p "$TMP_CTX/tmp"
    cat > "$TMP_CTX/Dockerfile" <<'EOF'
FROM scratch
COPY --chmod=555 server /server
COPY tmp /tmp
USER 10001:10001
ENTRYPOINT ["/server"]
EOF
    docker build -q --platform linux/amd64 --cpu-quota=400000 -t "$CAND_IMAGE" "$(host_path "$TMP_CTX")" >/dev/null
    rm -rf "$TMP_CTX"
    TMP_CTX=""
}

run_rulecheck() {
    echo "== Running rulecheck (2 CPUs, 1 GiB) =="
    local rc=0
    docker run --rm --name "hc-lab-rulecheck-$RUN_ID" --cpus=2 --memory=1g \
        -v "$HOST_ROOT:/work:ro" -v "$HOST_OUT:/out" \
        "$RULE_IMAGE" /work --binary /work/build/server --build-log /out/build.log --json /out/rulecheck.json \
        > "$OUT_DIR/rulecheck.txt" 2>&1 || rc=$?
    cat "$OUT_DIR/rulecheck.txt"
    return 0
}

run_fanalyzer_and_asan() {
    echo "== Running -fanalyzer and ASan/UBSan builds inside $LAB_IMAGE =="
    docker run --rm --name "hc-lab-safety-$RUN_ID" --cpus=4 --memory=2g \
        -v "$HOST_ROOT:/work" -v "$HOST_OUT:/out" \
        "$LAB_IMAGE" bash -lc '
set -euo pipefail
cd /work
CFLAGS_BASE="-std=c17 -Wall -Wextra -Wpedantic -Werror -Wconversion -Wsign-conversion -Wshadow -Wcast-qual -Wcast-align=strict -Wformat=2 -Wundef -Wvla -Wdouble-promotion -Wnull-dereference -Wimplicit-fallthrough -Wswitch-enum -Wunused -Wuninitialized -Wpointer-arith -Wwrite-strings -Wstack-usage=262144 -Wstrict-prototypes -Wmissing-prototypes -Wold-style-definition -Iinclude -D_GNU_SOURCE"

if grep -qE "^analyze:" Makefile; then
    if make -j4 analyze > /out/fanalyzer.log 2>&1; then
        echo "PASS" > /out/fanalyzer_status.txt
    else
        echo "FAIL" > /out/fanalyzer_status.txt
    fi
else
    if gcc -O2 -fanalyzer $CFLAGS_BASE src/*.c -o /tmp/server-analyze > /out/fanalyzer.log 2>&1; then
        echo "PASS" > /out/fanalyzer_status.txt
    else
        echo "FAIL" > /out/fanalyzer_status.txt
    fi
fi

mkdir -p build
if grep -qE "^sanitize:" Makefile; then
    if make -j4 sanitize > /out/asan_build.log 2>&1; then
        echo "PASS" > /out/asan_status.txt
    else
        echo "FAIL" > /out/asan_status.txt
    fi
else
    if gcc -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all $CFLAGS_BASE src/*.c -o build/server-asan > /out/asan_build.log 2>&1; then
        echo "PASS" > /out/asan_status.txt
    else
        echo "FAIL" > /out/asan_status.txt
    fi
fi
'
}

wait_ready_container() {
    local srv_cname="$1"
    cpuset_layout_for_cores 4
    docker run --rm --name "hc-lab-probe-$RUN_ID" \
        --network "container:$srv_cname" --cpuset-cpus "$OUT_LG_CPUS" --memory 512m \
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
}

start_scratch_server() {
    local image="$1"
    local cname="$2"
    local cpuset="$3"
    local mem="$4"
    local sinks_dir="$5"
    local max_workers="$6"

    docker rm -f "$cname" >/dev/null 2>&1 || true
    rm -rf "$sinks_dir"
    mkdir -p "$sinks_dir"
    chmod 777 "$sinks_dir" || true
    local host_sinks
    host_sinks=$(host_path "$sinks_dir")

    docker run -d --name "$cname" --platform linux/amd64 \
        --cpuset-cpus "$cpuset" --memory "$mem" --memory-swap "$mem" \
        --pids-limit 4096 --read-only --tmpfs /tmp:size=256m,mode=1777 \
        --cap-drop ALL --security-opt no-new-privileges \
        --ulimit nofile=1048576:1048576 --user 10001:10001 \
        -e PORT=8443 -e MODELS_DIR=/models \
        -e TLS_CERT_FILE=/certs/server.crt -e TLS_KEY_FILE=/certs/server.key \
        -e DATA_DIR=/data -e SINK_DIR=/sinks \
        -e SERVER_MAX_WORKERS="$max_workers" -e SERVER_MEM_MB="$SRV_MEM_MB" \
        -v "$HOST_MODELS:/models:ro" \
        -v "$HOST_CERTS:/certs:ro" \
        -v "$HOST_DATA:/data:ro" \
        -v "$host_sinks:/sinks" \
        "$image" >/dev/null
}

run_conformance_stage() {
    local asan_bin=""
    if [ -f "$ROOT_DIR/build/server-asan" ]; then
        asan_bin="/work/build/server-asan"
    elif [ -f "$ROOT_DIR/build/server-sanitize" ]; then
        asan_bin="/work/build/server-sanitize"
    fi

    local srv_cname="hc-srv-conf-$RUN_ID"
    local sinks_dir="$SINKS_ROOT/conf"
    rm -rf "$sinks_dir"
    mkdir -p "$sinks_dir"
    chmod 777 "$sinks_dir" || true
    local host_sinks
    host_sinks=$(host_path "$sinks_dir")

    cpuset_layout_for_cores 4
    if [ -n "$asan_bin" ] && grep -q "PASS" "$OUT_DIR/asan_status.txt"; then
        echo "== Running kit/conformance.py against ASan/UBSan server =="
        docker run -d --name "$srv_cname" --cpuset-cpus "$OUT_SRV_CPUS" --memory "$SRV_MEM" --memory-swap "$SRV_MEM" \
            --pids-limit 4096 --ulimit nofile=1048576:1048576 --user 10001:10001 \
            --security-opt seccomp=unconfined \
            -e PORT=8443 -e MODELS_DIR=/models \
            -e TLS_CERT_FILE=/certs/server.crt -e TLS_KEY_FILE=/certs/server.key \
            -e DATA_DIR=/data -e SINK_DIR=/sinks \
            -e SERVER_MAX_WORKERS=4 -e SERVER_MEM_MB="$SRV_MEM_MB" \
            -e ASAN_OPTIONS=detect_leaks=1:abort_on_error=1:halt_on_error=1 \
            -e UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
            -v "$HOST_ROOT:/work:ro" \
            -v "$HOST_MODELS:/models:ro" -v "$HOST_CERTS:/certs:ro" \
            -v "$HOST_DATA:/data:ro" -v "$host_sinks:/sinks" \
            --entrypoint setarch "$LAB_IMAGE" x86_64 -R "$asan_bin" >/dev/null
    else
        echo "== Running kit/conformance.py against candidate server =="
        start_scratch_server "$CAND_IMAGE" "$srv_cname" "$OUT_SRV_CPUS" "$SRV_MEM" "$sinks_dir" 4
    fi

    if ! wait_ready_container "$srv_cname"; then
        docker stop -t 2 "$srv_cname" >/dev/null 2>&1 || true
        docker logs --tail 200 "$srv_cname" > "$OUT_DIR/conformance_server.log" 2>&1 || true
        docker rm -f "$srv_cname" >/dev/null 2>&1 || true
        echo "FAIL" > "$OUT_DIR/asan_status.txt"
        return 0
    fi

    docker run --rm --name "hc-lab-conf-$RUN_ID" \
        --network "container:$srv_cname" --cpuset-cpus "$OUT_LG_CPUS" --memory 2g \
        -v "$HOST_ROOT:/work:ro" -v "$HOST_CERTS:/certs:ro" \
        -v "$HOST_DATA:/data:ro" -v "$host_sinks:/sinks" -v "$HOST_OUT:/out" \
        "$LAB_IMAGE" python3 /work/kit/conformance.py \
        --host 127.0.0.1 --port 8443 --ca /certs/ca.pem \
        --manifest /work/kit/sample/models/manifest.json \
        --corpus /work/kit/sample/corpus.jsonl \
        --store /data/entities.store --sinks /sinks \
        --json /out/conformance.json > "$OUT_DIR/conformance.txt" 2>&1 || true

    docker stop -t 5 "$srv_cname" >/dev/null 2>&1 || true
    docker logs "$srv_cname" > "$OUT_DIR/conformance_server.log" 2>&1 || true
    docker rm -f "$srv_cname" >/dev/null 2>&1 || true

    if grep -qE "(AddressSanitizer|UndefinedBehaviorSanitizer|LeakSanitizer|Sanitizer:)" "$OUT_DIR/conformance_server.log"; then
        echo "FAIL" > "$OUT_DIR/asan_status.txt"
    fi
}

cpuset_for_cores() {
    case "$1" in
        1) printf '0\n' ;;
        2) printf '0-1\n' ;;
        4) printf '0-3\n' ;;
        *) printf '0-3\n' ;;
    esac
}

run_loadgen_against_container() {
    local srv_cname="$1"
    local out_json_name="$2"
    local lg_cpus="$3"
    local lg_threads="$4"
    shift 4
    docker run --rm --name "hc-lab-lg-$RUN_ID" \
        --network "container:$srv_cname" --cpuset-cpus "$lg_cpus" --memory 2g \
        -v "$HOST_CERTS:/certs:ro" -v "$HOST_DATA:/data:ro" \
        -v "$HOST_SAMPLE:/sample:ro" -v "$HOST_OUT:/out" \
        "$LAB_IMAGE" loadgen \
        --ca /certs/ca.pem --target 127.0.0.1:8443 \
        --threads "$lg_threads" --entities /data/entities.keys \
        --entity-mix 0.7,20000,0.01 --entity-seed 1 \
        "$@" > "$OUT_DIR/$out_json_name"
}

run_ab_timing() {
    local c cset lg_cset lg_threads cname sinks_dir cached
    for c in 1 2 4; do
        cpuset_layout_for_cores "$c"
        cset="$OUT_SRV_CPUS"
        lg_cset="$OUT_LG_CPUS"
        lg_threads="$OUT_LG_THREADS"
        cached="$CACHE_DIR/baseline-${c}c.json"
        if [ "$REFRESH_BASELINE" -eq 0 ] && [ -s "$cached" ]; then
            echo "== Reusing cached baseline-${c}c.json for mode=$MODE =="
            cp "$cached" "$OUT_DIR/baseline-${c}c.json"
        else
            echo "== Benchmarking baseline nginx @ ${c} core(s) (srv=$cset lg=$lg_cset threads=$lg_threads mem=$SRV_MEM) =="
            cname="hc-srv-base-${c}c-$RUN_ID"
            sinks_dir="$SINKS_ROOT/base-${c}c"
            start_scratch_server "$BASE_IMAGE" "$cname" "$cset" "$SRV_MEM" "$sinks_dir" "$c"
            if wait_ready_container "$cname"; then
                run_loadgen_against_container "$cname" "baseline-${c}c.json" "$lg_cset" "$lg_threads" \
                    --corpus /sample/corpus.bin --connections "$CONNECTIONS" --slow "$SLOW" \
                    --legacy-per-sec "$LEGACY_PER_SEC" --warmup "$WARMUP" --duration "$DURATION"
                cp "$OUT_DIR/baseline-${c}c.json" "$cached"
            else
                echo "ERROR: baseline nginx failed to become ready at ${c}c" >&2
            fi
            docker stop -t 5 "$cname" >/dev/null 2>&1 || true
            docker logs "$cname" > "$OUT_DIR/baseline-${c}c.log" 2>&1 || true
            docker rm -f "$cname" >/dev/null 2>&1 || true
        fi

        echo "== Benchmarking candidate @ ${c} core(s) (srv=$cset lg=$lg_cset threads=$lg_threads mem=$SRV_MEM) =="
        cname="hc-srv-cand-${c}c-$RUN_ID"
        sinks_dir="$SINKS_ROOT/cand-${c}c"
        start_scratch_server "$CAND_IMAGE" "$cname" "$cset" "$SRV_MEM" "$sinks_dir" "$c"
        if wait_ready_container "$cname"; then
            run_loadgen_against_container "$cname" "candidate-${c}c.json" "$lg_cset" "$lg_threads" \
                --corpus /sample/corpus.bin --connections "$CONNECTIONS" --slow "$SLOW" \
                --legacy-per-sec "$LEGACY_PER_SEC" --warmup "$WARMUP" --duration "$DURATION"
        else
            echo "ERROR: candidate failed to become ready at ${c}c" >&2
        fi
        docker stop -t 5 "$cname" >/dev/null 2>&1 || true
        docker logs "$cname" > "$OUT_DIR/candidate-${c}c.log" 2>&1 || true
        docker rm -f "$cname" >/dev/null 2>&1 || true
    done
}

run_profiler_stage() {
    echo "== Building build/server-prof and build/server-trace inside $LAB_IMAGE =="
    docker run --rm --name "hc-lab-profbuild-$RUN_ID" --cpus=4 --memory=2g \
        -v "$HOST_ROOT:/work" \
        "$LAB_IMAGE" bash -lc '
set -euo pipefail
cd /work
mkdir -p build
make -j4 release-prof
if grep -qE "^release-trace:" Makefile; then
    make -j4 release-trace
fi
'

    local srv_cname="hc-srv-prof-$RUN_ID"
    local sinks_dir="$SINKS_ROOT/prof"
    rm -rf "$sinks_dir"
    mkdir -p "$sinks_dir" "$OUT_DIR/profiles"
    chmod 777 "$sinks_dir" "$OUT_DIR/profiles" || true
    local host_sinks
    host_sinks=$(host_path "$sinks_dir")

    cpuset_layout_for_cores 4
    echo "== Starting server-prof @ 4 cores (srv=$OUT_SRV_CPUS lg=$OUT_LG_CPUS mem=$SRV_MEM) for multi-profiler collection =="
    docker run -d --name "$srv_cname" --cpuset-cpus "$OUT_SRV_CPUS" --memory "$SRV_MEM" --memory-swap "$SRV_MEM" \
        --pids-limit 4096 --ulimit nofile=1048576:1048576 --user 10001:10001 \
        --cap-add SYS_PTRACE --cap-add PERFMON --security-opt seccomp=unconfined \
        -e PORT=8443 -e MODELS_DIR=/models \
        -e TLS_CERT_FILE=/certs/server.crt -e TLS_KEY_FILE=/certs/server.key \
        -e DATA_DIR=/data -e SINK_DIR=/sinks \
        -e SERVER_MAX_WORKERS=4 -e SERVER_MEM_MB="$SRV_MEM_MB" \
        -v "$HOST_ROOT:/work:ro" \
        -v "$HOST_MODELS:/models:ro" -v "$HOST_CERTS:/certs:ro" \
        -v "$HOST_DATA:/data:ro" -v "$host_sinks:/sinks" \
        --entrypoint /work/build/server-prof "$LAB_IMAGE" >/dev/null

    if ! wait_ready_container "$srv_cname"; then
        docker logs "$srv_cname" > "$OUT_DIR/prof_server.log" 2>&1 || true
        docker rm -f "$srv_cname" >/dev/null 2>&1 || true
        echo "ERROR: server-prof failed to become ready" >&2
        return 1
    fi

    local diff_args=()
    local best_folded="$CACHE_DIR/best_cpu_folded.txt"
    if [ -f "$best_folded" ]; then
        diff_args=(--diff-base "/work/results/hillclimb/baseline_cache/$MODE/best_cpu_folded.txt")
    fi

    docker run --rm --name "hc-lab-prof-$RUN_ID" \
        --pid="container:$srv_cname" --network="container:$srv_cname" \
        --cpuset-cpus "$OUT_LG_CPUS" --memory 2g \
        --cap-add SYS_PTRACE --cap-add PERFMON --cap-add SYS_ADMIN --security-opt seccomp=unconfined \
        -v "$HOST_ROOT:/work:ro" -v "$HOST_CERTS:/certs:ro" \
        -v "$HOST_DATA:/data:ro" -v "$HOST_SAMPLE:/sample:ro" -v "$HOST_OUT:/out" \
        "$LAB_IMAGE" bash /work/tests/hillclimb/collect_telemetry.sh \
        --out-dir /out --ca /certs/ca.pem --target 127.0.0.1:8443 \
        --corpus /sample/corpus.bin --entities /data/entities.keys \
        --duration 5 --connections "$CONNECTIONS" --threads "$OUT_LG_THREADS" \
        "${diff_args[@]}"

    docker stop -t 5 "$srv_cname" >/dev/null 2>&1 || true
    docker logs "$srv_cname" > "$OUT_DIR/prof_server.log" 2>&1 || true
    docker rm -f "$srv_cname" >/dev/null 2>&1 || true

    if [ ! -f "$best_folded" ] && [ -s "$OUT_DIR/profiles/cpu_folded.txt" ]; then
        cp "$OUT_DIR/profiles/cpu_folded.txt" "$best_folded"
    fi

    # Stage 3b: R3/R9-clean Perfetto + HDR wall-clock stage tracer (server-trace)
    if [ -f "$ROOT_DIR/build/server-trace" ]; then
        local srv_trace="hc-srv-trace-$RUN_ID"
        local sinks_trace="$SINKS_ROOT/trace"
        rm -rf "$sinks_trace"
        mkdir -p "$sinks_trace"
        chmod 777 "$sinks_trace" || true
        local host_sinks_trace
        host_sinks_trace=$(host_path "$sinks_trace")

        echo "== Running server-trace @ 4 cores for Perfetto waterfall + HDR stage breakdown =="
        docker run -d --name "$srv_trace" --cpuset-cpus "$OUT_SRV_CPUS" --memory "$SRV_MEM" --memory-swap "$SRV_MEM" \
            --pids-limit 4096 --ulimit nofile=1048576:1048576 --user 10001:10001 \
            -e PORT=8443 -e MODELS_DIR=/models \
            -e TLS_CERT_FILE=/certs/server.crt -e TLS_KEY_FILE=/certs/server.key \
            -e DATA_DIR=/data -e SINK_DIR=/sinks \
            -e SERVER_MAX_WORKERS=4 -e SERVER_MEM_MB="$SRV_MEM_MB" \
            -e TRACE_OUT_FILE=/out/profiles/trace_perfetto.json \
            -e TRACE_SUMMARY_FILE=/out/trace_summary.json \
            -v "$HOST_ROOT:/work:ro" \
            -v "$HOST_MODELS:/models:ro" -v "$HOST_CERTS:/certs:ro" \
            -v "$HOST_DATA:/data:ro" -v "$host_sinks_trace:/sinks" -v "$HOST_OUT:/out" \
            --entrypoint /work/build/server-trace "$LAB_IMAGE" >/dev/null

        if wait_ready_container "$srv_trace"; then
            run_loadgen_against_container "$srv_trace" "trace_loadgen.json" "$OUT_LG_CPUS" "$OUT_LG_THREADS" \
                --corpus /sample/corpus.bin --connections "$CONNECTIONS" \
                --warmup 1 --duration 4 || true
        fi
        # SIGTERM triggers TRACE_DUMP() before exit
        docker stop -t 5 "$srv_trace" >/dev/null 2>&1 || true
        docker logs "$srv_trace" > "$OUT_DIR/trace_server.log" 2>&1 || true
        docker rm -f "$srv_trace" >/dev/null 2>&1 || true

        # Refresh unified bottleneck_view.html dashboard with all run telemetry + trace_summary + SVGs
        docker run --rm --name "hc-lab-dash-$RUN_ID" --cpus=2 --memory=1g \
            -v "$HOST_ROOT:/work:ro" -v "$HOST_OUT:/out" \
            "$LAB_IMAGE" python3 /work/tests/hillclimb/render_flamegraph.py \
            --out-dir /out/profiles \
            --run-dir /out \
            --trace-summary /out/trace_summary.json \
            --title "Server Profile ($RUN_ID-$MODE)" || true
    fi
}

run_full_gate_extras() {
    echo "== Stage 4 (full-gate): slow-client C12, large-body 60 KiB, SIGKILL C18 =="
    cpuset_layout_for_cores 4

    # 1. Slow-client 64-conn comparison (C12)
    local srv_slow="hc-srv-slow-$RUN_ID"
    start_scratch_server "$CAND_IMAGE" "$srv_slow" "$OUT_SRV_CPUS" "$SRV_MEM" "$SINKS_ROOT/slow" 4
    if wait_ready_container "$srv_slow"; then
        run_loadgen_against_container "$srv_slow" "slow_base.json" "$OUT_LG_CPUS" "$OUT_LG_THREADS" \
            --corpus /sample/corpus.bin --connections "$CONNECTIONS" --slow 0 \
            --warmup 3 --duration 10
        run_loadgen_against_container "$srv_slow" "slow_with.json" "$OUT_LG_CPUS" "$OUT_LG_THREADS" \
            --corpus /sample/corpus.bin --connections "$CONNECTIONS" --slow 64 \
            --warmup 3 --duration 10
        docker run --rm --name "hc-lab-slowcalc-$RUN_ID" -v "$HOST_OUT:/out" "$LAB_IMAGE" python3 -c '
import json
from pathlib import Path
b = json.loads(Path("/out/slow_base.json").read_text())
w = json.loads(Path("/out/slow_with.json").read_text())
br = float(b.get("throughput_rps", 0.0) or 0.0)
wr = float(w.get("throughput_rps", 0.0) or 0.0)
ratio = (wr / br) if br > 0 else 0.0
Path("/out/slow_compare.json").write_text(json.dumps({"no_slow": b, "with_slow": w, "ratio": round(ratio, 4)}, indent=2) + "\n")
'
    fi
    docker stop -t 5 "$srv_slow" >/dev/null 2>&1 || true
    docker rm -f "$srv_slow" >/dev/null 2>&1 || true

    # 2. Large-body 60 KiB burst
    if [ ! -f "$ROOT_DIR/kit/sample/corpus-large.bin" ] || [ ! -f "$ROOT_DIR/kit/sample/corpus-large.jsonl" ]; then
        docker run --rm --name "hc-lab-largegen-$RUN_ID" --cpus=2 --memory=1g \
            -v "$HOST_ROOT:/work" "$LAB_IMAGE" python3 /work/kit/make_large_corpus.py /work/kit/sample
    fi
    local srv_large="hc-srv-large-$RUN_ID"
    local sinks_large="$SINKS_ROOT/large"
    start_scratch_server "$CAND_IMAGE" "$srv_large" "$OUT_SRV_CPUS" "$SRV_MEM" "$sinks_large" 4
    if wait_ready_container "$srv_large"; then
        local host_sinks_large
        host_sinks_large=$(host_path "$sinks_large")
        docker run --rm --name "hc-lab-conflarge-$RUN_ID" \
            --network "container:$srv_large" --cpuset-cpus "$OUT_LG_CPUS" --memory 2g \
            -v "$HOST_ROOT:/work:ro" -v "$HOST_CERTS:/certs:ro" \
            -v "$HOST_DATA:/data:ro" -v "$host_sinks_large:/sinks" -v "$HOST_OUT:/out" \
            "$LAB_IMAGE" python3 /work/kit/conformance.py \
            --host 127.0.0.1 --port 8443 --ca /certs/ca.pem \
            --manifest /work/kit/sample/models/manifest.json \
            --corpus /work/kit/sample/corpus-large.jsonl \
            --store /data/entities.store --sinks /sinks \
            --json /out/conformance_large.json > "$OUT_DIR/conformance_large.txt" 2>&1 || true
        run_loadgen_against_container "$srv_large" "large_body.json" "$OUT_LG_CPUS" "$OUT_LG_THREADS" \
            --corpus /sample/corpus-large.bin --connections "$CONNECTIONS" --slow "$SLOW" \
            --legacy-per-sec "$LEGACY_PER_SEC" --warmup 3 --duration 10 || true
    fi
    docker stop -t 5 "$srv_large" >/dev/null 2>&1 || true
    docker rm -f "$srv_large" >/dev/null 2>&1 || true

    # 3. Mid-load SIGKILL + kit/sinkcheck.py (C18)
    local srv_kill="hc-srv-sigkill-$RUN_ID"
    local sinks_kill="$SINKS_ROOT/sigkill"
    start_scratch_server "$CAND_IMAGE" "$srv_kill" "$OUT_SRV_CPUS" "$SRV_MEM" "$sinks_kill" 4
    if wait_ready_container "$srv_kill"; then
        local host_sinks_kill
        host_sinks_kill=$(host_path "$sinks_kill")
        docker run --rm --name "hc-lab-sigkill-lg-$RUN_ID" \
            --network "container:$srv_kill" --cpuset-cpus "$OUT_LG_CPUS" --memory 2g \
            -v "$HOST_CERTS:/certs:ro" -v "$HOST_DATA:/data:ro" \
            -v "$HOST_SAMPLE:/sample:ro" -v "$HOST_OUT:/out" \
            "$LAB_IMAGE" loadgen \
            --ca /certs/ca.pem --target 127.0.0.1:8443 \
            --corpus /sample/corpus.bin --connections 128 --threads "$OUT_LG_THREADS" \
            --warmup 2 --duration 8 --entities /data/entities.keys \
            --entity-mix 0.7,20000,0.01 --entity-seed 1 \
            --dump-counts /out/sigkill_counts.tsv \
            > "$OUT_DIR/sigkill_loadgen.json" 2> "$OUT_DIR/sigkill_loadgen.err" &
        local lg_bg=$!
        sleep 4
        docker kill -s SIGKILL "$srv_kill" >/dev/null 2>&1 || true
        wait "$lg_bg" || true
        docker rm -f "$srv_kill" >/dev/null 2>&1 || true

        docker run --rm --name "hc-lab-sinkcheck-$RUN_ID" --cpus=2 --memory=1g \
            -v "$HOST_ROOT:/work:ro" -v "$host_sinks_kill:/sinks:ro" -v "$HOST_OUT:/out" \
            "$LAB_IMAGE" python3 /work/kit/sinkcheck.py \
            --expect /work/kit/sample/sinks.expect --dir /sinks --counts /out/sigkill_counts.tsv \
            > "$OUT_DIR/sigkill_sinkcheck.json" 2> "$OUT_DIR/sigkill_sinkcheck.err" || true
    else
        docker rm -f "$srv_kill" >/dev/null 2>&1 || true
    fi
}

run_analyzer() {
    echo "== Analyzing iteration in $OUT_REL =="
    local rc=0
    docker run --rm --name "hc-lab-analyze-$RUN_ID" --cpus=2 --memory=1g \
        -v "$HOST_ROOT:/work" \
        "$LAB_IMAGE" python3 /work/tests/hillclimb/analyze_iteration.py \
        --run-dir "/work/$OUT_REL" \
        --history /work/results/hillclimb/history.jsonl \
        --best-dir /work/results/hillclimb || rc=$?
    echo ""
    cat "$OUT_DIR/report.md"
    if [ -n "$STAGE_ID" ] && [ -f "$OUT_DIR/report.json" ]; then
        local slug="${STAGE_SLUG:-$STAGE_ID}"
        local bin_arg=()
        if [ -f "$ROOT_DIR/build/server" ]; then
            bin_arg=(--binary /work/build/server)
        fi
        echo "== Logging stage $STAGE_ID ($slug) metrics & charts =="
        docker run --rm --name "hc-lab-stage-$RUN_ID" --cpus=2 --memory=1g \
            -v "$HOST_ROOT:/work" \
            "$LAB_IMAGE" python3 /work/tests/hillclimb/log_stage.py \
            --run-dir "/work/$OUT_REL" \
            --stage-id "$STAGE_ID" \
            --stage-slug "$slug" \
            --stage-title "$STAGE_TITLE" \
            --stage-modified "$STAGE_MODIFIED" \
            --stage-files "$STAGE_FILES" \
            "${bin_arg[@]}"
    fi
    return "$rc"
}

ensure_images
ensure_store_and_certs
write_meta

if [ "$MODE" = "profile-only" ]; then
    run_profiler_stage
    run_analyzer
    exit $?
fi

build_candidate_scratch
run_rulecheck
run_fanalyzer_and_asan
run_conformance_stage

if [ "$MODE" = "sanitize" ]; then
    run_analyzer
    exit $?
fi

run_ab_timing

if [ "$SKIP_PROFILE" -eq 0 ]; then
    run_profiler_stage
fi

if [ "$MODE" = "full-gate" ]; then
    run_full_gate_extras
fi

run_analyzer
