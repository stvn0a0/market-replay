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

# Validate once and save a binary capture that loads about ten times faster.
./build/replay convert --input quotes.csv --output quotes.bin
./build/replay run --input quotes.bin

# Replay a short feed at twice the original speed. Use - to read stdin.
./build/replay generate --events 2000 --seed 42 | ./build/replay run --input - --mode paced --speed 2 --sample-every 1

# Release each event much closer to its time, at the cost of a busy CPU core.
./build/replay generate --events 2000 --seed 42 | ./build/replay run --input - --mode paced --wait hybrid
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
| `wait` | Paced only: `sleep` or `hybrid`. Compare `dispatch_lag_ns` only between runs that used the same one. Null in fast mode. |
| `dispatch_lag_ns` | Paced only, all events: observed clock at release from the wait minus target time, before recording lag and invoking the handler. Includes scheduler jitter and backlog. Null in fast mode. |
| `checksum` | Order-sensitive 64-bit hexadecimal fingerprint over all quote fields. A regression check, not a cryptographic proof. |

Timing summaries report sample count, p50, p95, p99 and maximum in
nanoseconds. For p percent over n samples, sort and take one-based rank
`ceil(p × n / 100)`. Exact sorting happens after the timed loop. Nanosecond
units do not imply nanosecond accuracy. Instrumentation, including clock reads
and storing samples, can materially change the measured throughput. Periodic
sampling can miss patterned stalls.

## Replay design

1. Load and validate the entire [CSV](src/feed.cpp) or [binary](src/capture.cpp)
   capture into a contiguous array of integer quotes. Both formats go through the
   same checks, and a bad row stops the run before any callbacks.
2. In [the replay loop](src/replay.hpp), fast mode without instrumentation
   reads the clock only at the start and end. Paced mode releases event i at
   an absolute target of `start + floor((ts_i − ts_0) × 1000 / speed_milli)` ns.
   The scale is fixed-point: `--speed 0.5` gives 500, `--speed 2` gives 2000.
   The timer waits for a future deadline; late events run immediately, in
   order, with no drops. Oversleep does not shift later deadlines.
   `--wait sleep` leaves the whole wait to the scheduler. `--wait hybrid` ends
   the sleep 200 μs early and polls the clock for the rest.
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
- Binary captures are little-endian: an 8-byte signature, a 64-bit event count and
  the 64-bit `checksum` that `run` reports, then one 32-byte record per event (64-bit
  timestamp, then sequence, symbol, bid, ask, bid size and ask size, 32 bits each).
  Truncated files, trailing data and any single flipped bit are rejected.
- Paced speeds 0.001× to 1000× with up to three fractional digits. Maximum
  scheduled duration one hour. Fast mode ignores timestamp gaps and rejects
  the `--speed` and `--wait` flags.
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

Measured on an AMD Ryzen 7 7800X3D running Ubuntu 24.04 under WSL2 on Windows 11,
GCC 13.3, `-O3 -DNDEBUG`, one replay thread, no CPU pinning. The
[driver](bench/run.py) makes unreported warm-up runs, then launches one process per
trial on the same files. Results vary with machine and load.

"Before" is the [first version](bench/before.json) (commit `2693682`, using its own
driver). "After" is [this version](bench/sample.json). Each value is the median of 15
trials; for lag, the median of the 15 percentiles.

| Loading 1,000,000 events, seed 42 | Before | After |
| --- | ---: | ---: |
| CSV | 111.8 ms | **64.2 ms** |
| Binary capture | not available | **9.7 ms** |

| Dispatch lag, 2,000 events | Wait | p50 | p95 | p99 |
| --- | --- | ---: | ---: | ---: |
| 1× speed | sleep | 82.8 μs | 112.0 μs | 286.5 μs |
| 1× speed | hybrid | **0.013 μs** | 21.3 μs | 236.7 μs |
| 10× speed | sleep | 45.3 μs | 89.2 μs | 182.7 μs |
| 10× speed | hybrid | **0.012 μs** | 6.6 μs | 61.2 μs |

The replay loop itself did not change: median 197M events/s, and with every handler
timed, service p50 / p95 / p99 of 22 / 32 / 33 ns including clock overhead. The
million-row fingerprint was `3fd1fa072471f14b` in every run, before and after, from
CSV and from binary.

**What the measurements showed**

- **Reading lines was not the slow part of loading.** Replacing `getline` with block
  reads saved only about 15%. Converting digits was the largest single cost. Reserving
  the array up front and trimming per-field overhead gave most of the CSV gain.
- **A cleverer digit parser was not worth it.** Converting eight digits at a time with
  bit operations was only about 3 ms faster than `std::from_chars`, so the standard
  function stayed. Skipping text altogether is what makes the binary format fast.
- **Most of a plain sleep's lateness is deliberate.** Linux delays wake-ups by up to
  50 μs by default to group timers together. Turning that off cut the median from about
  83 to 33 μs. Polling removes the rest without a Linux-only setting.
- **Hybrid fixes the typical event, not the worst one.** When the operating system or
  virtual machine pauses the process, polling is paused too. In an earlier run of the
  same benchmark, hybrid's 1× p99 was worse than sleep's (630 against 201 μs). It also
  kept a core about 95% busy on this feed.

The same comparison run twice put the CSV gain at 2.3× and 1.7×; the table shows the
second run. At 10×, waits can look shorter because more targets are already due.

### Boundaries and verification

- Memory is O(events + samples); even stdin is fully buffered before replay.
  Each quote uses 32 bytes on the tested build, plus vector capacity and 8
  bytes per stored timing. Timed processing is O(events); each exact
  percentile summary adds O(samples log samples) after the run.
- This is a local synthetic benchmark, not exchange-to-application latency,
  a real-time guarantee, a live feed parser or a full depth book. The short
  hot-loop runs and shared host make absolute rates noisy.
- [GitHub Actions](.github/workflows/ci.yml) runs the tests with GCC and Clang on
  Linux, Clang on macOS, and `make sanitize` (AddressSanitizer with leak checking, and
  UndefinedBehaviorSanitizer). Native Windows is not a target; use WSL.
- The block-reading CSV loader was compared with the original on over 16 million randomly
  damaged inputs: same rows or same error every time, apart from clearer wording for
  overlong rows. Use a new build directory when switching compilers
  or flags, e.g. `make BUILD=build-clang CXX=clang++ test`.
