# Load generator spec

## Goal
Measure throughput (ops/sec) and per-request latency (p50/p99/p99.9) of the
server under N concurrent clients at a fixed pipeline depth D.

## Protocol (same as client.cpp)
Request:  [4B total len][4B nstr]([4B len][bytes])...   little-endian
Response: [4B total len][4B status][data]

## Keys and values (deterministic so every GET can be verified)
- key i   = "key:" + i,  for i in [0, keys)
- value i = value_size copies of char ('a' + i % 26)
- Timed-phase SETs always write the same value for a key, so a GET on key i
  must always return value i.

## Phases
1. Pre-populate: one connection SETs every key (not timed).
2. All client threads connect, then wait on a shared start flag.
3. Timed phase: --ops total operations split evenly across clients.
   Each op is GET with probability get_ratio, else SET (per-thread RNG seeded
   with the thread index so runs are reproducible). Key chosen uniformly.

## Pipelining
Each client keeps exactly D requests in flight: send D, then for every
response received: record its latency, send one more, until its ops are done.
Responses arrive in order per connection, so a FIFO of send timestamps works.

## Measurement
- Latency = steady_clock time from sending a request to fully reading its
  response. Stored as nanoseconds in a pre-reserved vector per thread.
- The first 10% of each thread's latencies are discarded as warmup.
- Throughput = total timed ops / wall time from start flag to last thread done.

## Correctness
Every GET must return status 0 and exactly value i. Every SET must return
status 0. Any mismatch: print the key, expected vs got, exit(1).

## Output
One CSV line, no header:
clients,depth,total_ops,ops_per_sec,p50_us,p99_us,p999_us