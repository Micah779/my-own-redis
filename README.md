# my-own-redis

A single-threaded, in-memory key-value server in C++, built from scratch with
non-blocking sockets and a poll() event loop. Follows *Build Your Own Redis*
(build-your-own.org), extended with my own benchmarks and optimizations.

## Build & run
```bash
clang++ -std=c++17 -O2 server.cpp -o server && ./server
clang++ -std=c++17 -O2 client.cpp -o client
./client set name micah     # server says: [0]
./client get name           # server says: [0] micah
```

## Design
- Event loop: poll() over the listening socket + all connections; each
  connection is a state machine (want_read / want_write / want_close).
- Buffer: 4-pointer byte buffer with O(1) consume, amortized-O(1) append.
- Protocol: length-prefixed binary, request [nstr][len][str]..., response [status][data].
- Pipelining + optimistic writes.

## Performance

Measured on an Apple M1 (8 GB), macOS. One client with one request in flight does about 52k ops/s, p50 19 µs. At 100 clients and the same depth, about 182k ops/s, p50 0.50 ms. With pipeline depth 16, 100 clients reach about 467k ops/s on the write-only build, p50 3.1 ms. The optimistic write is the throughput gain: about +19% at 10 clients and +11–12% at 50–100 clients, depth 1. The O(1) buffer alone stays within about 1% of the vector baseline at these sizes. About 3–4× behind real Redis under deep pipelining on the same machine (different load clients; see caveats). Full table and commit hashes: [bench/RESULTS.md](bench/RESULTS.md).

## Roadmap
Custom hashtable with progressive rehashing, less allocation per request, RESP protocol support, timer engine.
