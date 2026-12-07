#!/bin/sh
set -eu

ROOT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
cd "$ROOT_DIR"

fail() {
    echo "FAIL: $*" >&2
    exit 1
}

# 1. Required scaffold files must exist.
for req in hackathon.toml Dockerfile.build Makefile src/alloc.c include/alloc.h src/main.c \
    tests/hillclimb/Dockerfile.lab tests/hillclimb/run_hillclimb.sh \
    tests/hillclimb/collect_telemetry.sh tests/hillclimb/analyze_iteration.py; do
    if [ ! -f "$req" ]; then
        fail "missing required file: $req"
    fi
done

# 2. Dockerfile.build contract checks (digest pin + scratch final stage).
if ! grep -Fq '@sha256:' Dockerfile.build; then
    fail "Dockerfile.build must pin its base image with @sha256:"
fi
if ! grep -Eq '^[[:space:]]*FROM[[:space:]]+scratch([[:space:]]|$)' Dockerfile.build; then
    fail "Dockerfile.build must use a FROM scratch final stage"
fi

# 3. Ensure no .c, .h, .sh, .py, Dockerfile.build, or hillclimb file contains CRLF (\r).
crlf_fail=0
while IFS= read -r f; do
    [ -n "$f" ] || continue
    if ! tr -d '\r' < "$f" | cmp -s - "$f"; then
        echo "FAIL: CRLF line ending found in $f" >&2
        crlf_fail=1
    fi
done <<EOF
$(find . \( -path './.git' -o -path './.local' -o -path './build' -o -path './target' -o -path './kit/loadgen/target' -o -path './dependencies' -o -path './vendor' -o -path './results' -o -path './transcripts' \) -prune -o \
    \( -name '*.c' -o -name '*.h' -o -name '*.sh' -o -name '*.py' -o -name 'Dockerfile.build' -o -name 'Dockerfile.lab' \) -type f -print)
EOF
for f in tests/hillclimb/Dockerfile.lab tests/hillclimb/run_hillclimb.sh \
    tests/hillclimb/collect_telemetry.sh tests/hillclimb/analyze_iteration.py; do
    if ! tr -d '\r' < "$f" | cmp -s - "$f"; then
        echo "FAIL: CRLF line ending found in $f" >&2
        crlf_fail=1
    fi
done
if [ "$crlf_fail" -ne 0 ]; then
    exit 1
fi

# 4. Rule R3 pre-check: alloc_init in alloc.c and main.c; no malloc/calloc/realloc/free elsewhere.
if ! grep -Eq '(^|[^[:alnum:]_])alloc_init([^[:alnum:]_]|$)' src/alloc.c; then
    fail "alloc_init not found in src/alloc.c"
fi
if ! grep -Eq '(^|[^[:alnum:]_])alloc_init([^[:alnum:]_]|$)' src/main.c; then
    fail "alloc_init not found in src/main.c"
fi

alloc_fail=0
while IFS= read -r f; do
    [ -n "$f" ] || continue
    base=$(basename "$f")
    if [ "$base" = "alloc.c" ] || [ "$base" = "alloc.h" ]; then
        continue
    fi
    if grep -nE '(^|[^[:alnum:]_])(malloc|calloc|realloc|free)[[:space:]]*\(' "$f" >&2; then
        echo "FAIL: forbidden heap allocation call in $f (must be in alloc.c/alloc.h)" >&2
        alloc_fail=1
    fi
done <<EOF
$(find src include \( -name '*.c' -o -name '*.h' \) -type f -print)
EOF
if [ "$alloc_fail" -ne 0 ]; then
    exit 1
fi

# 5. Run compiled C unit test binary if present.
if [ -x ./build/test_runner ]; then
    ./build/test_runner
fi

echo "PASS: foundation checks succeeded"
exit 0
