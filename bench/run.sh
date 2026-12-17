#!/usr/bin/env bash
# usage: ./bench/run.sh <label> <server-binary>
#   ./bench/run.sh optimized ./server
#   ./bench/run.sh baseline  ./server_baseline
set -euo pipefail

LABEL=$1
SERVER=$2
OPS=${OPS:-1000000}
OUT="bench/results_${LABEL}.csv"

echo "label,trial,clients,depth,total_ops,ops_per_sec,p50_us,p99_us,p999_us" > "$OUT"

for depth in 1 16; do
  for clients in 1 10 50 100; do
    for trial in 1 2 3; do
      "$SERVER" 2>/dev/null &
      SPID=$!
      sleep 0.3                                   # let the server bind
      line=$(./bench/loadgen --clients "$clients" --depth "$depth" --ops "$OPS" \
             --keys 10000 --value-size 32 --get-ratio 0.9 --port 1234)
      echo "$LABEL,$trial,$line" | tee -a "$OUT"
      kill "$SPID"; wait "$SPID" 2>/dev/null || true
    done
  done
done
echo "wrote $OUT"