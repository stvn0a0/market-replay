# Market Replay

A single-threaded C++20 command-line tool that replays synthetic top-of-book quotes.
Use it to answer two different questions: **How quickly can the handler process
preloaded events?** And **how late does the process wake up when following the
original event clock?**

Every run reports the same data-dependent checks for the same input, so switching
between throughput and paced modes should change the timings, not the result.
No credentials, network connection, exchange data or trading logic.

## First run

From this directory on Linux or macOS, use a C++20 compiler and GNU Make.
The CLI and tests do not need third-party libraries. The benchmark driver needs
Python 3.8+ with its standard library.

```sh
make
make test
make demo
```

The demo uses [five quotes](examples/quotes.csv) for symbols 7 and 3. Look for
checksum `07102afbfcabc154`, 2 bid changes, a maximum spread of 3 ticks and
final displayed size 95: symbol 7 ends at 32 + 48 units, symbol 3 at 10 + 5.
Two events share a timestamp; row order breaks the tie.

```sh
# Create one repeatable input. Fast mode measures the loop, not CSV decoding.
./build/replay generate --events 1000000 --seed 42 > quotes.csv
./build/replay run --input quotes.csv

# Measure service time separately, sampling rows 1, 101, 201, ...
./build/replay run --input quotes.csv --sample-every 100

# Replay a short feed at twice the original speed. Use - to read stdin.
./build/replay generate --events 2000 --seed 42 | ./build/replay run --input - --mode paced --speed 2 --sample-every 1
```

Each successful `run` writes one JSON object. Invalid captures and argument
errors return a nonzero exit code with a diagnostic on stderr. Use
`./build/replay --help` for the complete invocation.

## What the numbers mean

| JSON field | Measurement |
| --- | --- |
| `load_ns` | Read, parse, validate and store the full capture, after file open. Includes waiting on stdin if piped. |
| `elapsed_ns` | Monotonic wall time around the replay loop, including pacing and enabled instrumentation. Excludes preload, cache initialization, buffer reservation, final cache scan, percentile sorting and output. |
| `events_per_second` | Event count × 10⁹ / elapsed_ns. Null for zero elapsed ticks. Use **fast, sampling off** for throughput. |
| `service_ns` | Time bracketing the quote handler, including timer overhead. Does not include the pacing wait. Null by default. `--sample-every N` times zero-based indices 0, N, 2N, …; zero disables it. |
| `dispatch_lag_ns` | Paced only, all events: observed clock at release from the wait minus target time, before recording lag and invoking the handler. Includes scheduler jitter and backlog. Null in fast mode. |
| `checksum` | Order-sensitive 64-bit hexadecimal fingerprint over all quote fields. A regression check, not a cryptographic proof. |

Timing summaries report sample count, p50, p95, p99 and maximum in
nanoseconds. For p percent over n samples, sort and take one-based rank
`ceil(p × n / 100)`. Exact sorting happens after the timed loop. Nanosecond
units do not imply nanosecond accuracy. Instrumentation, including clock reads
and storing samples, can materially change the measured throughput. Periodic
sampling can miss patterned stalls.

## Replay design

1. [Load and validate](src/feed.cpp) the entire capture into a contiguous
   array of integer quotes. A bad row stops the run before any callbacks.
2. In [the replay loop](src/replay.hpp), fast mode without instrumentation
   reads the clock only at the start and end. Paced mode releases event i at
   an absolute target of `start + floor((ts_i − ts_0) × 1000 / speed_milli)` ns.
   The scale is fixed-point: `--speed 0.5` gives 500, `--speed 2` gives 2000.
   The timer sleeps until a future deadline; late events run immediately, in
   order, with no drops. Oversleep does not shift later deadlines.
3. The handler indexes a fixed 4,096-slot cache by symbol, replaces the
   previous bid, ask and sizes, counts bid changes after the first quote per
   symbol, tracks the maximum spread and updates a rolling checksum. After
   replay, a scan totals the final displayed sizes across both sides.
4. [The CLI](src/main.cpp) emits statistics. A fake timer in the
   [unit tests](tests/unit.cpp) deliberately wakes up late to verify pacing
   without fragile wall-clock assertions. [Shell tests](tests/cli.sh) exercise
   actual file, stdin, error and reporting paths.

### Input contract

```csv
seq,ts_ns,symbol,bid_ticks,ask_ticks,bid_size,ask_size
1,0,7,995,997,50,80
2,1000000,3,2000,2002,20,40
```

- Exact header, seven unsigned decimal fields, no quotes or whitespace.
  LF and CRLF are accepted; the last newline is optional. Maximum 160 bytes
  per row excluding its line ending.
- 1 to 5,000,000 rows. Sequence starts at 1 and advances by 1. Timestamps
  are unsigned 64-bit nanoseconds, nondecreasing; the initial epoch is arbitrary.
- Symbol IDs 0–4095. Prices in ticks and sizes are positive unsigned 32-bit
  integers. Require strictly positive spread; locked and crossed quotes are
  rejected deliberately. Every event is a complete snapshot for one symbol.
- Paced speeds 0.001× to 1000× with up to three fractional digits. Maximum
  scheduled duration one hour. Fast mode ignores timestamp gaps and rejects
  the `--speed` flag.
- The synthetic generator uses a seeded `mt19937_64` stream (default seed 42),
  64 symbols, short bid random walks, 1–4 tick spreads and intervals of
  50–150 μs with roughly 10% tied timestamps. It is a test workload, not a
  statistical model of any venue.

## Benchmark

```sh
make -s benchmark
# Or choose the workload and save machine-readable results:
python3 bench/run.py ./build/replay --events 1000000 --trials 7 > my-run.json
```

[Reference results](bench/sample.json) from a shared Linux x86-64 cloud
environment: Debian 13, reported Intel Xeon Platinum 8370C, GCC 14.2,
`-O3 -DNDEBUG`, one replay thread, no CPU pinning. The
[driver](bench/run.py) runs one unreported warm-up, then launches one process
per trial on the same file. Results vary with machine and load.

| Workload | Observed result |
| --- | --- |
| 7 fast passes × 1,000,000 events, seed 42 | Median **152.3M events/s**; range 128.2M to 166.3M. Median loop 6.56 ms; median CSV load 165.09 ms. |
| Separate 1,000,000-event fast pass, every handler timed | Service p50 / p95 / p99: **20 / 28 / 30 ns**, including clock overhead. Throughput fell to 17.2M events/s. |
| 2,000-event paced fixture, 1× | Dispatch lag p50 / p95 / p99: **57.2 / 74.3 / 126.5 μs**. |
| Same paced fixture, 10× | Dispatch lag p50 / p95 / p99: **31.7 / 62.1 / 99.0 μs**. |

The million-row fingerprint was `3fd1fa072471f14b` with and without sampling.
The short fixture matched its own fast baseline at both speeds.

**Interpretation:** the median CSV load took about 25 times as long as the
uninstrumented loop. A faster parser or a validated binary capture format is a
better first experiment for reducing total runtime than optimizing the handler.
The 10× fixture can incur shorter measured waits because more targets are
already due; one trial per speed is not evidence of better scheduling.

### Boundaries and verification

- Memory is O(events + samples); even stdin is fully buffered before replay.
  Each quote uses 32 bytes on the tested build, plus vector capacity and 8
  bytes per stored timing. Timed processing is O(events); each exact
  percentile summary adds O(samples log samples) after the run.
- This is a local synthetic benchmark, not exchange-to-application latency,
  a real-time guarantee, a live feed parser or a full depth book. The short
  hot-loop runs and shared host make absolute rates noisy.
- `make sanitize` builds separate AddressSanitizer and UndefinedBehaviorSanitizer
  tests. Release and sanitizer tests passed on the Linux host; its tracing
  environment prevented LeakSanitizer from running, so the sanitizer pass used
  `ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 make sanitize`.
  macOS was not tested. Use a new build directory when switching compilers
  or flags, e.g. `make BUILD=build-clang CXX=clang++ test`.
