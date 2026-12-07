#!/usr/bin/env bash
set -euo pipefail

OUT_DIR=""
CA=""
TARGET=""
CORPUS=""
ENTITIES=""
DURATION=5
CONNECTIONS=128
THREADS=4
GPROF_BIN=""
ENTITY_MIX="0.7,20000,0.01"
ENTITY_SEED="1"

usage() {
    cat <<'EOF'
Usage: collect_telemetry.sh --out-dir DIR --ca PATH --target HOST:PORT \
           --corpus PATH --entities PATH [options]

Options:
  --duration S        Perf burst duration in seconds (default: 5)
  --connections N     Concurrent QUIC connections for bursts (default: 128)
  --threads N         loadgen worker threads (default: 4)
  --gprof-bin PATH    Optional gprof/debug server binary path for symbol check
  -h, --help          Show this help message
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        --out-dir) OUT_DIR="$2"; shift 2 ;;
        --ca) CA="$2"; shift 2 ;;
        --target) TARGET="$2"; shift 2 ;;
        --corpus) CORPUS="$2"; shift 2 ;;
        --entities) ENTITIES="$2"; shift 2 ;;
        --duration) DURATION="$2"; shift 2 ;;
        --connections) CONNECTIONS="$2"; shift 2 ;;
        --threads) THREADS="$2"; shift 2 ;;
        --gprof-bin) GPROF_BIN="$2"; shift 2 ;;
        -h|--help) usage; exit 0 ;;
        *) echo "ERROR: unknown argument: $1" >&2; usage >&2; exit 2 ;;
    esac
done

for req_var in OUT_DIR CA TARGET CORPUS ENTITIES; do
    if [ -z "${!req_var}" ]; then
        echo "ERROR: missing required argument for $req_var" >&2
        usage >&2
        exit 2
    fi
done

RAW_DIR="$OUT_DIR/telemetry_raw"
mkdir -p "$RAW_DIR"

find_server_pid() {
    local f comm base pid=""
    for f in /proc/[0-9]*/comm; do
        [ -r "$f" ] || continue
        comm=$(tr -d '\r\n' < "$f" 2>/dev/null || true)
        case "$comm" in
            server*)
                base=${f%/comm}
                pid=${base#/proc/}
                if [ "$pid" != "$$" ] && [ "$pid" != "$PPID" ]; then
                    printf '%s\n' "$pid"
                    return 0
                fi
                ;;
        esac
    done

    for pid in $(pgrep -f '/server' 2>/dev/null || true); do
        if [ "$pid" = "$$" ] || [ "$pid" = "$PPID" ]; then
            continue
        fi
        comm=$(tr -d '\r\n' < "/proc/$pid/comm" 2>/dev/null || true)
        case "$comm" in
            bash|sh|dash|pgrep|grep) continue ;;
        esac
        printf '%s\n' "$pid"
        return 0
    done
    return 1
}

SRV_PID=$(find_server_pid || true)
if [ -z "$SRV_PID" ]; then
    echo "ERROR: could not locate target server PID in /proc" >&2
    exit 1
fi

{
    printf 'srv_pid=%s\n' "$SRV_PID"
    printf 'comm=%s\n' "$(tr -d '\r\n' < "/proc/$SRV_PID/comm" 2>/dev/null || echo unknown)"
    printf 'cmdline=%s\n' "$(tr '\0' ' ' < "/proc/$SRV_PID/cmdline" 2>/dev/null || echo unknown)"
    printf 'exe=%s\n' "$(readlink -f "/proc/$SRV_PID/exe" 2>/dev/null || echo unreadable)"
    NM_TARGET=""
    if [ -n "$GPROF_BIN" ] && [ -f "$GPROF_BIN" ]; then
        NM_TARGET="$GPROF_BIN"
    elif [ -r "/proc/$SRV_PID/exe" ]; then
        NM_TARGET="/proc/$SRV_PID/exe"
    fi
    printf 'nm_target=%s\n' "${NM_TARGET:-none}"
    if [ -n "$NM_TARGET" ] && command -v nm >/dev/null 2>&1; then
        sym_count=$(nm -n "$NM_TARGET" 2>/dev/null | wc -l || echo 0)
        printf 'nm_symbol_count=%s\n' "$sym_count"
        printf -- '--- nm head ---\n'
        nm -n "$NM_TARGET" 2>/dev/null | head -n 30 || true
    else
        printf 'nm_symbol_count=0\n'
    fi
} > "$RAW_DIR/proc_meta.txt"

capture_snapshot() {
    local prefix="$1"
    if [ -r "/proc/$SRV_PID/status" ]; then
        cat "/proc/$SRV_PID/status" > "$RAW_DIR/${prefix}_status.txt" 2>/dev/null || true
    fi
    if [ -r "/proc/$SRV_PID/io" ]; then
        cat "/proc/$SRV_PID/io" > "$RAW_DIR/${prefix}_io.txt" 2>/dev/null || true
    fi
    : > "$RAW_DIR/${prefix}_threads.txt"
    local sf tid raw
    for sf in "/proc/$SRV_PID"/task/*/stat; do
        [ -r "$sf" ] || continue
        tid=${sf%/stat}
        tid=${tid##*/}
        raw=$(cat "$sf" 2>/dev/null || true)
        [ -n "$raw" ] || continue
        awk -v tid="$tid" '{
            l = index($0, "(")
            r = 0
            for (i = length($0); i >= 1; i--) {
                if (substr($0, i, 1) == ")") { r = i; break }
            }
            comm = (l > 0 && r > l) ? substr($0, l + 1, r - l - 1) : "unknown"
            rest = (r > 0) ? substr($0, r + 2) : ""
            n = split(rest, f, /[[:space:]]+/)
            majflt = (n >= 10) ? f[10] : 0
            utime = (n >= 12) ? f[12] : 0
            stime = (n >= 13) ? f[13] : 0
            printf "tid=%s comm=%s utime=%s stime=%s majflt=%s\n", tid, comm, utime, stime, majflt
        }' <<< "$raw" >> "$RAW_DIR/${prefix}_threads.txt"
    done

    for cg_file in current peak stat; do
        if [ -r "/sys/fs/cgroup/memory.$cg_file" ]; then
            cat "/sys/fs/cgroup/memory.$cg_file" > "$RAW_DIR/${prefix}_cgroup_memory_${cg_file}.txt" 2>/dev/null || true
        fi
    done
}

capture_snapshot "before"

perf_unavailable=0
perf_stat_unavailable=0
strace_unavailable=0

loadgen \
    --ca "$CA" --target "$TARGET" --corpus "$CORPUS" \
    --connections "$CONNECTIONS" --threads "$THREADS" \
    --warmup 1 --duration "$DURATION" \
    --entities "$ENTITIES" --entity-mix "$ENTITY_MIX" --entity-seed "$ENTITY_SEED" \
    > "$OUT_DIR/perf_loadgen.json" 2> "$RAW_DIR/perf_loadgen.err" &
LG_PID=$!

sleep 1
if command -v perf >/dev/null 2>&1; then
    if ! perf record -e cpu-clock -F 999 -g -p "$SRV_PID" -o "$OUT_DIR/perf.data" -- sleep "$DURATION" \
        > "$RAW_DIR/perf_record.log" 2>&1; then
        perf_unavailable=1
    fi
else
    perf_unavailable=1
    printf 'perf binary not found\n' > "$RAW_DIR/perf_record.log"
fi

wait "$LG_PID" || true
capture_snapshot "after"

if [ "$perf_unavailable" -eq 0 ] && [ -s "$OUT_DIR/perf.data" ]; then
    perf report -i "$OUT_DIR/perf.data" --stdio --no-children --percent-limit 0.5 \
        > "$OUT_DIR/perf_hotspots.txt" 2> "$RAW_DIR/perf_report.err" || true

    loadgen \
        --ca "$CA" --target "$TARGET" --corpus "$CORPUS" \
        --connections "$CONNECTIONS" --threads "$THREADS" \
        --warmup 0 --duration 3 \
        --entities "$ENTITIES" --entity-mix "$ENTITY_MIX" --entity-seed "$ENTITY_SEED" \
        > "$OUT_DIR/perf_stat_loadgen.json" 2> "$RAW_DIR/perf_stat_loadgen.err" &
    LG_STAT_PID=$!
    if ! perf stat -e task-clock,context-switches,cpu-migrations,page-faults,minor-faults,major-faults \
        -p "$SRV_PID" -o "$OUT_DIR/perf_stat.txt" -- sleep 3 \
        > "$RAW_DIR/perf_stat.log" 2>&1; then
        perf_stat_unavailable=1
    fi
    wait "$LG_STAT_PID" || true
else
    perf_stat_unavailable=1
    printf '# perf_unavailable=1\n' > "$OUT_DIR/perf_hotspots.txt"
    printf '# perf_unavailable=1\n' > "$OUT_DIR/perf_stat.txt"
fi

if command -v strace >/dev/null 2>&1; then
    strace -c -f -p "$SRV_PID" -o "$OUT_DIR/strace_summary.txt" \
        2> "$RAW_DIR/strace.err" &
    STRACE_PID=$!
    sleep 0.2
    if ! kill -0 "$STRACE_PID" 2>/dev/null; then
        wait "$STRACE_PID" || true
        strace_unavailable=1
    fi

    loadgen \
        --ca "$CA" --target "$TARGET" --corpus "$CORPUS" \
        --connections "$CONNECTIONS" --threads "$THREADS" \
        --warmup 0 --duration 3 \
        --entities "$ENTITIES" --entity-mix "$ENTITY_MIX" --entity-seed "$ENTITY_SEED" \
        > "$OUT_DIR/strace_loadgen.json" 2> "$RAW_DIR/strace_loadgen.err" || true

    if [ "$strace_unavailable" -eq 0 ] && kill -0 "$STRACE_PID" 2>/dev/null; then
        kill -INT "$STRACE_PID" 2>/dev/null || true
        wait "$STRACE_PID" 2>/dev/null || true
    fi
    if [ ! -s "$OUT_DIR/strace_summary.txt" ]; then
        strace_unavailable=1
    fi
else
    strace_unavailable=1
    printf 'strace binary not found\n' > "$RAW_DIR/strace.err"
fi

gprof_bin_exists=0
gprof_has_mcount=0
if [ -n "$GPROF_BIN" ] && [ -f "$GPROF_BIN" ]; then
    gprof_bin_exists=1
    if command -v nm >/dev/null 2>&1 && nm -n "$GPROF_BIN" 2>/dev/null | grep -qE '(mcount|__fentry__)'; then
        gprof_has_mcount=1
    fi
fi

{
    printf 'perf_unavailable=%s\n' "$perf_unavailable"
    printf 'perf_stat_unavailable=%s\n' "$perf_stat_unavailable"
    printf 'strace_unavailable=%s\n' "$strace_unavailable"
    printf 'gprof_bin=%s\n' "${GPROF_BIN:-none}"
    printf 'gprof_bin_exists=%s\n' "$gprof_bin_exists"
    printf 'gprof_has_pg_mcount=%s\n' "$gprof_has_mcount"
    if [ "$perf_unavailable" -eq 1 ] && [ "$gprof_bin_exists" -eq 1 ]; then
        printf 'fallback_note=perf_event_open unavailable; gprof binary available at %s (mcount=%s)\n' "$GPROF_BIN" "$gprof_has_mcount"
    fi
} > "$RAW_DIR/profiler_status.txt"
