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

The tables below are one interleaved session, built only from these commits.
`bench/run_interleaved.sh` checks the four sources, then rotates which build
starts each trial. The laptop was on battery.

| Build | Branch | Commit |
|---|---|---|
| baseline, vector buffer, no optimistic write | baseline-vector | `ca89a8e7bfe5e5266513bda85c15b27c0b1d1547` |
| buffer only | ablation-buffer-only | `f1644bbfbaa481cf29cf58d04ff6e1e091f1be47` |
| optimistic write only | ablation-optwrite-only | `1b9b7c0cab9fc2190fac577941150f548b6c6c32` |
| both | bench | `44f925025c459a1abcbbe006a6829dc15be057f3` |

Session 1 is in `bench/archive-session1/`. Do not compare those CSVs to each
other as an ablation. The interleaved run from before these commits is in
`bench/archive-session2/`.

## Why the first ablation did not add up

`baseline-vector` at 8fb94ce still had the optimistic write. The commit message
says that call was removed; `return handle_write(conn)` in `handle_read` was
still there. `ablation-optwrite-only` was that same commit, so the archived
`results_optwrite_only.csv` is a later run of the same program as
`results_baseline.csv`. The ~0% gap was the same binary twice. `ca89a8e` is
the commit that actually removes the write, and `1b9b7c0` puts only that
call back.

`ablation-buffer-only` is the O(1) buffer with that write removed. Compared
with the archive "baseline", it was the only build without the write, which
is why it looked 13–18% slower. That is not "the buffer hurts."

A repeat of the old binary (vector buffer, write still present), just before
this session, at 10 clients and depth 1:

```
10,1,1000000,176538.80,46.375,140.125,232.709
```

Session 1's median for that same program was 177,242 ops/s. The machine had
not fallen to the 145k the buffer-only run printed. That 145k matches the
no-write builds in the table below.

## Same-session ablation

Median of 3 trials. Δ is versus the true baseline: `std::vector` buffer,
no optimistic write.

| clients | depth | base ops/s | buffer only | write only | both | buffer Δ | write Δ | both Δ |
|---|---|---|---|---|---|---|---|---|
| 1 | 1 | 48,604 | 48,312 | 51,640 | 51,545 | -0.6% | +6.2% | +6.1% |
| 10 | 1 | 139,350 | 139,879 | 165,734 | 167,116 | +0.4% | +18.9% | +19.9% |
| 50 | 1 | 163,184 | 165,691 | 182,974 | 179,367 | +1.5% | +12.1% | +9.9% |
| 100 | 1 | 158,813 | 159,802 | 176,254 | 181,731 | +0.6% | +11.0% | +14.4% |
| 1 | 16 | 287,234 | 291,580 | 292,944 | 294,698 | +1.5% | +2.0% | +2.6% |
| 10 | 16 | 422,120 | 421,487 | 445,209 | 456,342 | -0.1% | +5.5% | +8.1% |
| 50 | 16 | 429,366 | 435,509 | 473,063 | 469,629 | +1.4% | +10.2% | +9.4% |
| 100 | 16 | 420,508 | 420,551 | 467,287 | 418,896 | +0.0% | +11.1% | -0.4% |

## Validation

One client at depth 1 checks the clock. Baseline p50 is 19.8 µs, and
1,000,000 / 19.8 µs ≈ 51k ops/s, next to the measured 49k.

In a closed loop, average latency is about requests in flight divided by
throughput. Requests in flight are clients × depth. Depth 1 uses the build
with both changes. Depth 16 uses write-only, because the both-changes median
at 100 clients is one slow pair of trials (see below).

| Config | In flight | Throughput | Predicted | p50 |
|---|---|---|---|---|
| 100 clients, depth 1 | 100 | 182k/s | 0.55 ms | 0.50 ms |
| 50 clients, depth 16 | 800 | 473k/s | 1.69 ms | 1.52 ms |
| 100 clients, depth 16 | 1,600 | 467k/s | 3.42 ms | 3.05 ms |

Past saturation, the median is mostly queueing. That is why p50 goes from
about 19 µs to about 3 ms while the work inside one request stays the same.

## Interpretation

The optimistic write is the throughput change, and it reproduces from the
committed source. At depth 1, write-only is +6% at 1 client, +19% at 10,
+12% at 50, and +11% at 100. The run before these commits, same binaries
built from a working tree, was +22% / +8% / +10% at 10 / 50 / 100 clients.
Absolute ops/s for those cells moved by about 1–5%. Each response otherwise
waits for another `poll()`, and this loop rebuilds the fd list every time.
The gain is largest at 10 clients, where the server is not yet at the
~160k depth-1 ceiling. At 50 and 100 clients the thread is full and the
gain settles near 11–12%.

The O(1) buffer alone does not move throughput. Every depth-1 row is within
about 1%, and depth 16 is the same. At these sizes a request is a few dozen
bytes. Depth 1 holds one request, then the buffer is empty. The vector
erase of that is lost next to the syscalls.

Both changes together track write-only, except one cell. At 100 clients and
depth 16 the both-changes median is 419k (−0.4%) because two trials were
415k and 419k and the third was 476k. Write-only at that same config is
459–470k against a baseline of 418–423k, a clean +11%. The median of the
pair is not evidence that the buffer removes the write's gain.

Depth 16 still shows the write, about +2% at 1 client and +6–11% with more
clients. One `read()` already carries the pipeline, so the `poll()` that
the write skips is a smaller fraction than at depth 1, until the fd list
gets long.

Depth-16 p99 is not a result. It swings by milliseconds inside one build.
The medians do not separate cleanly.

## Limitations

- Load generator and server share one machine and compete for CPU.
- The M1 has 4 performance cores and 4 efficiency cores, and macOS does not pin threads. The server thread can land on an efficiency core while the load generator's threads compete for the same 8 cores. That can move p99 on its own.
- Server CPU was not sampled. On a 100-client, depth-16 run the server has to sit near one full core for those rows to be a server limit. Well below that, the load generator is the bottleneck.
- This session ran on battery. Absolute ops/s sit below the archived session. The repeat of the old binary at 177k, and the interleaving, are what make the deltas usable.
- Closed-loop clients understate tail latency under overload (coordinated omission).
- macOS uses poll(); results on Linux with epoll would differ.
