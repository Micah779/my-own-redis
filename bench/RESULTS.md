# Benchmark results

## Setup

### Hardware
- CPU: Apple M1
- Cores: 8
- RAM: 8 GB
- OS: macOS 26.6.2
- Compiler: Apple clang version 17.0.0 (clang-1700.6.4.2)
- Flags: -std=c++17 -O2

Load generator: bench/loadgen.cpp, method in bench/SPEC.md.
10,000 keys, 32-byte values, 90% GET / 10% SET, 1M ops per run,
median of 3 trials, fresh server per trial.

## Optimized vs baseline

Baseline = same server with a `std::vector` buffer (O(n) front erase)
and no optimistic write. Branch: baseline-vector.

The optimized binary contains both changes. These runs do not separate them.

| clients | depth | ops/s base | ops/s opt | Δ ops/s | p50 base (µs) | p50 opt (µs) | p99 base (µs) | p99 opt (µs) | Δ p99 |
|---|---|---|---|---|---|---|---|---|---|
| 1 | 1 | 57,350 | 54,735 | -4.6% | 17.2 | 18.2 | 35.9 | 29.5 | -17.9% |
| 10 | 1 | 177,242 | 200,237 | +13.0% | 47.2 | 42.1 | 119.8 | 95.5 | -20.3% |
| 50 | 1 | 191,450 | 214,517 | +12.0% | 228.4 | 211.2 | 551.7 | 434.6 | -21.2% |
| 100 | 1 | 189,212 | 214,246 | +13.2% | 482.8 | 452.2 | 1052.3 | 792.8 | -24.7% |
| 1 | 16 | 313,259 | 323,975 | +3.4% | 47.5 | 47.6 | 100.0 | 79.2 | -20.8% |
| 10 | 16 | 453,846 | 443,186 | -2.3% | 252.6 | 360.2 | 2018.8 | 755.0 | -62.6% |
| 50 | 16 | 476,315 | 512,998 | +7.7% | 1525.3 | 1429.6 | 7470.4 | 10607.4 | +42.0% |
| 100 | 16 | 472,523 | 499,573 | +5.7% | 3138.8 | 2942.1 | 9048.9 | 12075.1 | +33.4% |

## Validation

One client at depth 1 checks the clock. Baseline p50 is 17.2 µs, and 1,000,000 / 17.2 µs ≈ 58k ops/s, next to the measured 57k.

In a closed loop, average latency is about requests in flight divided by throughput. Requests in flight are clients × depth. Once the server is busy, that prediction sits next to p50:

| Config | In flight | Throughput | Predicted | p50 |
|---|---|---|---|---|
| 100 clients, depth 1 | 100 | 214k/s | 0.47 ms | 0.45 ms |
| 50 clients, depth 16 | 800 | 513k/s | 1.56 ms | 1.43 ms |
| 100 clients, depth 16 | 1,600 | 500k/s | 3.2 ms | 2.9 ms |

The load generator's timestamps agree with the wall-clock rate. Past saturation, the median is mostly queueing: it tracks how many requests are waiting. That is why p50 goes from 18 µs to about 3 ms while the work inside one request stays the same.

## Interpretation

Both optimizations landed in one build, so a row cannot be assigned to the buffer or the optimistic write. The notes below are hypotheses. Two more binaries, one change each, are what would turn them into measurements.

The effects that repeat across all three trials:

- Depth 1, 10–100 clients: throughput is 12–13% higher (about 177–191k ops/s vs 200–214k) and p99 drops 20–25%. This is consistent with the optimistic write. Every response is its own trip around the loop, and the loop rebuilds the `poll()` set each time, so skipping a round costs more as the fd list grows. A front-erase of one small request is an unlikely source of that gap. Throughput also flattens between 50 and 100 clients on both builds. More clients add wait, which is the same queueing as in the table above.
- 1 client, depth 16: throughput +3.4%, p50 flat, p99 down 21% (100 µs to 79 µs). One `read()` already carries the pipeline, so `poll()` is amortized. A likely cause is the front-erase: each consume on the baseline memmoves whatever of the batch is left. That is not separated from the optimistic write yet.
- 10 clients, depth 16: throughput is a tie (−2.3%) and p99 falls 63% (2.0 ms to 0.76 ms). p50 gets worse (253 µs to 360 µs). Every optimized p50 (351–369 µs) is above every baseline p50 (244–253 µs).
- 50 and 100 clients, depth 16: throughput is up 6–8% and p50 is slightly better, but p99 is worse by 33–42% (7.5 ms to 10.6 ms at 50 clients, 9.0 ms to 12.1 ms at 100). Every optimized p99 is worse than every baseline p99.

The tail regression is a hypothesis, and the batching story has a wrinkle. Both builds already process every complete request in `while (try_one_request)` before returning to `poll()`. The difference on that path is whether `write()` runs in the same pass or on the next poll round. Writing immediately may hold the thread on the connection that just woke up and leave the others waiting, which would fit the higher p50 at 10×16 and the higher p99 at 50×16 and 100×16. The buffer change is in the same binary, so the regression could be the write, the consume, or the combination. An ablation is what narrows it.

One client at depth 1 is noise. Optimized trials span 53–61k ops/s and baseline trials 56–57k. The median is 4.6% slower and p50 is about 1 µs worse; p99 is better (36 µs to 30 µs). The trials overlap.

## Limitations

- Load generator and server share one machine and compete for CPU.
- The M1 has 4 performance cores and 4 efficiency cores, and macOS does not pin threads. The server thread can land on an efficiency core while the load generator's threads compete for the same 8 cores. That alone can move p99. It fits the spread at depth 16: optimized p99 at 50 clients ranged 7.9–11.8 ms across the three trials. Redis on this machine printed the same kind of stall ("Event loop cycle off-CPU (starvation)").
- Server CPU was not sampled. On a 100-client, depth-16 run the server has to sit near one full core for those rows to be a server limit. Well below that, the load generator is the bottleneck and the depth-16 numbers describe the client.
- Closed-loop clients understate tail latency under overload (coordinated omission).
- macOS uses poll(); results on Linux with epoll would differ.
