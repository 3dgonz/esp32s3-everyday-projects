#!/bin/sh
# Test servers for pqc_tls_bench: six self-signed certificates, six TLS 1.3
# servers on ports 4431-4436. Needs OpenSSL 3.5 or newer (ML-KEM and ML-DSA).
#   ./servers.sh          make certificates if missing, (re)start the servers
#   ./servers.sh stop     stop them
# Set OPENSSL=/path/to/openssl if the default one is too old (macOS ships
# LibreSSL; Homebrew's is at /opt/homebrew/bin/openssl).
set -e
O="${OPENSSL:-openssl}"
DIR="$(cd "$(dirname "$0")" && pwd)/server"
KEX_GROUPS="secp256r1:x25519:MLKEM512:MLKEM768:MLKEM1024:X25519MLKEM768"
mkdir -p "$DIR" && cd "$DIR"

pkill -f "s_server -accept 443[1-6]" 2>/dev/null || true
[ "$1" = "stop" ] && exit 0

if ! "$O" list -kem-algorithms 2>/dev/null | grep -q ML-KEM; then
  echo "$O has no ML-KEM (needs OpenSSL 3.5 or newer). Set OPENSSL=/path/to/openssl." >&2
  exit 1
fi

gen() { # name, then -newkey arguments
  n="$1"; shift
  [ -f "$n.crt" ] || "$O" req -x509 -newkey "$@" -nodes -keyout "$n.key" \
    -out "$n.crt" -days 365 -subj "/CN=pqc-bench.local" 2>/dev/null
}
gen rsa rsa:2048
gen ecdsa ec -pkeyopt ec_paramgen_curve:P-256
gen ed25519 ed25519
gen mldsa44 ML-DSA-44
gen mldsa65 ML-DSA-65
gen mldsa87 ML-DSA-87

port=4431
for n in rsa ecdsa ed25519 mldsa44 mldsa65 mldsa87; do
  nohup "$O" s_server -accept $port -tls1_3 -cert $n.crt -key $n.key \
    -groups "$KEX_GROUPS" -brief > $n.log 2>&1 < /dev/null &
  echo "port $port: $n"
  port=$((port + 1))
done
