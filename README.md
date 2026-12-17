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

Measured on an Apple M1 (8 GB), macOS. One client with one request in flight does about 55k ops/s, p50 18 µs. At 100 clients and the same depth, about 214k ops/s, p50 0.45 ms. With pipeline depth 16, 100 clients reach about 500k ops/s, p50 2.9 ms. Against the vector-buffer baseline, both changes together are about +13% throughput and 20–25% lower p99 when many clients each have one request in flight. About 3× behind real Redis under deep pipelining on the same machine (different load clients; see caveats). Full table: [bench/RESULTS.md](bench/RESULTS.md).

## Roadmap
Custom hashtable with progressive rehashing, less allocation per request, RESP protocol support, timer engine.
