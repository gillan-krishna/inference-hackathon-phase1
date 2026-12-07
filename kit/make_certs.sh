#!/usr/bin/env bash
# Create a fresh CA and an ECDSA P-256 server certificate for one run.
# usage: make_certs.sh OUT_DIR   ->  OUT_DIR/{ca.pem,server.crt,server.key}
set -euo pipefail
OUT="$1"
mkdir -p "$OUT"
openssl ecparam -name prime256v1 -genkey -noout -out "$OUT/ca.key"
openssl req -x509 -new -key "$OUT/ca.key" -sha256 -days 30 -subj "/CN=hackathon-bench-ca" \
    -out "$OUT/ca.pem" 2>/dev/null
openssl ecparam -name prime256v1 -genkey -noout -out "$OUT/server.key"
openssl req -new -key "$OUT/server.key" -subj "/CN=bench.local" -out "$OUT/server.csr" 2>/dev/null
printf 'subjectAltName=DNS:bench.local\nextendedKeyUsage=serverAuth\nkeyUsage=digitalSignature\n' \
    > "$OUT/ext.cnf"
openssl x509 -req -in "$OUT/server.csr" -CA "$OUT/ca.pem" -CAkey "$OUT/ca.key" -CAcreateserial \
    -days 30 -sha256 -extfile "$OUT/ext.cnf" -out "$OUT/server.crt" 2>/dev/null
rm -f "$OUT/server.csr" "$OUT/ext.cnf" "$OUT/ca.srl" "$OUT/ca.key"
chmod 644 "$OUT/server.crt" "$OUT/server.key" "$OUT/ca.pem"
