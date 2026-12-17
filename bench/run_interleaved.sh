#!/usr/bin/env bash
# Runs all four builds in one session, interleaved, rotating the order each trial
# so that drift (heat, background jobs) affects every build equally.
#
# server_baseline       baseline-vector:       vector buffer, no optimistic write
# server_buffer_only    ablation-buffer-only:  O(1) buffer, no optimistic write
# server_optwrite_only  ablation-optwrite-only: vector buffer, optimistic write
# server                bench:                 O(1) buffer and optimistic write
set -euo pipefail

# refs/heads/ because the bench/ directory makes "bench:server.cpp" ambiguous.
expect_source() {
  local branch=$1
  local want_writes=$2
  local want_vector=$3
  local src writes vector
  src=$(git show "refs/heads/${branch}:server.cpp")
  writes=$(printf '%s\n' "$src" | grep -c 'return handle_write' || true)
  vector=$(printf '%s\n' "$src" | grep -c 'using Buffer = std::vector' || true)
  printf "%-24s writes=%s  vector=%s\n" "$branch" "$writes" "$vector"
  if [[ "$writes" != "$want_writes" || "$vector" != "$want_vector" ]]; then
    echo "abort: $branch expected writes=$want_writes vector=$want_vector" >&2
    exit 1
  fi
}

expect_source baseline-vector 0 1
expect_source ablation-buffer-only 0 0
expect_source ablation-optwrite-only 1 1
expect_source bench 1 0

OPS=${OPS:-1000000}
LABELS=(baseline buffer_only optwrite_only optimized)
BINS=(./server_baseline ./server_buffer_only ./server_optwrite_only ./server)

for l in "${LABELS[@]}"; do
  echo "label,trial,clients,depth,total_ops,ops_per_sec,p50_us,p99_us,p999_us" > "bench/results_${l}.csv"
done

for trial in 1 2 3; do
  for depth in 1 16; do
    for clients in 1 10 50 100; do
      for k in 0 1 2 3; do
        i=$(( (k + trial) % 4 ))          # rotate which build goes first
        "${BINS[$i]}" 2>/dev/null &
        SPID=$!
        sleep 0.3
        line=$(./bench/loadgen --clients "$clients" --depth "$depth" --ops "$OPS" \
               --keys 10000 --value-size 32 --get-ratio 0.9 --port 1234)
        echo "${LABELS[$i]},$trial,$line" | tee -a "bench/results_${LABELS[$i]}.csv"
        kill "$SPID"; wait "$SPID" 2>/dev/null || true
      done
    done
  done
done
echo "done"
