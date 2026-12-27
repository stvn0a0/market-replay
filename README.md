# Market Replay

A single-threaded C++20 command-line tool that rebuilds Nasdaq's order books, meaning every
visible order waiting at each price, from the exchange's order-by-order data, and measures
how fast it does so. It has two parts:

- **`replay book`** rebuilds the full order book of every stock from Nasdaq's
  order-by-order feed, TotalView-ITCH 5.0. `replay fills` uses it to estimate how likely an
  order is to be filled, depending on its place in line.
- **`replay run`** replays synthetic top-of-book quotes, to measure the replay itself.

**Case study:** [stvn0a0.dev/work/market-replay](https://stvn0a0.dev/work/market-replay/).
**Quickest check:** `make test`, then `make demo`. That takes about 20 seconds with the build on
the PC named below, and needs no data.

This is a solo project: the feed decoder, both order books, the fill estimate, the replay
timer, the feed generators, the tests and the benchmarks were built for it. The data format
and the sample files are Nasdaq's, and the code uses only the standard libraries of C++ and
Python. This project is not affiliated with Nasdaq.

Highlights, measured on a Ryzen 7 7800X3D desktop under WSL2 and explained below:

- 31.4 million real Nasdaq messages (November 28, 2025, up to 09:31), at an average of
  92 ns per message with the file already in memory: the median of 7 runs, which ranged from
  87 to 101 ns.
- 2.9 times as fast on the same data as a simple book built on standard maps. The simple
  book doubles as the correctness check: on a generated feed, both have to agree after
  every message.
- In that data, all 288,368 executions at the displayed price hit the order this book has
  first in line. (The other 2,627 traded at another price.) An early version put some orders
  in the wrong place in line. Both books agreed on that mistake, and only
  [checking against real trades](#is-it-right) found it.
- Binary captures load one million quotes in 9.7 ms. The current CSV loader takes 64.2 ms,
  and the first one took 111.8 ms.

Both parts answer the same two questions: **How quickly can the handler process preloaded
events?** And **how late does the process wake up when following the original event
clock?**

Every run reports the same data-dependent checks for the same input, so switching
between throughput and paced modes should change the timings, not the result.
No credentials, network connection or trading logic, and no exchange data in this
repository: a generator writes feeds in Nasdaq's format, and Nasdaq offers real ones.

## First run

On Linux or macOS, or on Windows in WSL, use a C++20 compiler and GNU Make. [GitHub
Actions](.github/workflows/ci.yml) runs the tests on Ubuntu 24.04 and macOS 15. The CLI and
tests do not need third-party libraries. The benchmark drivers need Python 3.10+ with its
standard library.

```sh
git clone https://github.com/stvn0a0/market-replay.git
cd market-replay
make
make test   # four lines should end in "passed"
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

# Validate once and save a binary capture that loads more than six times faster.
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

## Order book

```sh
# A generated feed: 64 stocks, one million messages.
./build/replay generate --format itch --events 1000000 > feed.itch
./build/replay book --input feed.itch --symbol SYM07 --depth 3
./build/replay book --input feed.itch --symbol SYM07 --queue 3
./build/replay book --input feed.itch --order 509503
./build/replay book --input feed.itch
```

The first `book` command prints one stock's book. Prices are in dollars, best first:

```text
SYM07 at 09:31:29, after 1000065 messages
  orders      shares          bid | ask                shares  orders
       3        1357        55.67 | 55.68                 100       1
      22       10582        55.66 | 55.70                2990       6
       1         300        55.65 | 55.71                1300       3
```

The second shows who is first in line at its best bid and best ask. Orders at one price
are filled one after another, so the shares ahead of an order matter as much as its price:

```text
SYM07 at 09:31:29, after 1000065 messages
best bid 55.67: 3 orders, 1357 shares
   place      shares  shares ahead                 order
       1         573             0                507974
       2         700           573                509377
       3          84          1273                509503
best ask 55.68: 1 order, 100 shares
   place      shares  shares ahead                 order
       1         100             0                519028
```

The third looks up a single order:

```text
SYM07 at 09:31:29, after 1000065 messages
order 509503: bid for 84 shares of SYM07 at 55.67
place 3 of 3 in line, 1273 shares ahead
```

The last writes a JSON report with message counts, speed and a checksum, and takes the
same timing options as `run`.

### Real Nasdaq data

Nasdaq publishes [sample days](https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/) of several
gigabytes each. The first 200 MB of one covers the hours before the market opens:

```sh
curl -r 0-209715199 -o day.gz "https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/S112825-v50.txt.gz"
gzip -dc day.gz > day.itch   # "unexpected end of file" is expected: the download is partial
./build/replay book --input day.itch --until 09:00:00 --symbol NVDA
```

`--until` stops at a time of day. A partial file needs it because it ends in the middle
of a message, and a full day because at most 4 GiB of unpacked messages are loaded.

The speed table below needs the first 500 MB (`-r 0-524287999`), which reaches 09:35. It
unpacks to 1.3 GB, and everything up to `--until` is held in memory:

```sh
python3 bench/book.py ./build/replay --feed day.itch --until 09:31:00
```

### How it works

- **Decoding** reads fields [in place](src/itch.hpp) from the loaded bytes, following
  [Nasdaq's specification](https://www.nasdaqtrader.com/content/technicalsupport/specifications/dataproducts/NQTVITCHspecification.pdf).
  Adds, executions, cancels, deletes and replaces change the book. Everything else, such
  as trades against hidden orders, is timed but leaves the book alone.
- **Orders** live in [one flat hash table](src/order_book.hpp) keyed by order number.
  Loading counts adds minus deletes, which is an upper bound on live orders, so the table
  is sized once and never pauses to grow. Deleting closes the gap instead of leaving a
  marker, because almost every order is eventually deleted.
- **Prices** are one sorted array per side of each stock, best price last, with a binary
  search. Scanning from the best price looked just as good on data from before the open,
  where 93% of scans ended within four steps. With the open included, 5% ran past 256
  steps. (These step counts were measured separately and are not in this repository.) In
  [a direct comparison](bench/book-search.json) on real data up to 09:31, the binary search cut
  the median from 95 to 70 ns per message and p99 from 880 to 401 ns. On the generated
  feed, where prices stay close together, the scan is faster: 39 against 46 ns. Both versions
  are from before places in line were added, so the current speed is in the table below.
- **Places in line** go by order number, lowest first. The orders at a price form a linked
  list in the order they were added, and a place is worked out only when somebody asks.
  That way adding or removing an order takes the same few steps however long the line is.
  Keeping every line sorted was slower on real data, in separate measurements that are not
  in this repository. A new order is compared only with the last one at its price, so if
  none showed up out of turn, the first in line is known without a search.
- **Impossible input stops the run** with the message number: an unknown or repeated order
  number, a change that names another stock than its order has, more shares removed than an
  order has, time running backwards, a wrong length.

### Is it right?

- A deliberately simple [second book](src/simple_book.hpp), built on `std::map` and
  `std::unordered_map`, has to match the fast one: full depth and every line after every
  message of a generated feed, and through 200,000 random calls, many of them impossible.
- Both report the same `checksum`. It covers the best price level after every change, and
  every level and order left at the end, with its stock and side.
- On real data up to 09:31, 290,993 of 290,995 executions were at the best price in this
  book, as they should be. The other two came at 09:30:00, at the price of the opening
  auction. After each of 29.3 million changes, no bid was at or above an ask while the
  stock was trading, only while it was halted, paused or quote-only. Both checks were
  one-off programs that are not in this repository.
- In the same data, all 288,368 executions at the displayed price hit the order that
  this book has first in line. The other 2,627 (message type C) traded at another price
  than the one displayed, so their place in that line does not apply. Both counts are in the
  [saved results](bench/book-places.json).

That last check caught a wrong assumption. At first, new orders went to the back of the
line in the order they appeared. That matched every execution before 9:30 and missed about
one in twenty after it. In each miss, the order that traded had a lower number than the one
it passed. Nasdaq assigns that number when it *receives* an order, and in the first minute
after 9:30 it adds 2.3 million orders with lower numbers than others already in the same
stock. The two books agreed with each other all along, because both had the same mistake.
The numbers in this paragraph were measured separately and are not in this repository.

### How fast is it?

The current version (commit `ac5defc`):

| Feed | Book | Per message | Lowest–highest run | Messages/s | p50 (ns) | p99 (ns) |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Real | fast | 91.6 ns | 86.5–100.6 ns | 10.9M | 119 | 481 |
| Real | simple | 264.4 ns | 254.1–282.7 ns | 3.8M | 176 | 1,365 |
| Generated | fast | 50.7 ns | 49.0–58.4 ns | 19.7M | 65 | 130 |
| Generated | simple | 189.9 ns | 186.8–211.1 ns | 5.3M | 184 | 455 |

The version before the books tracked places in line (commit `17e3578`), measured in the same
session:

| Feed | Book | Per message | Lowest–highest run | Messages/s | p50 (ns) | p99 (ns) |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Real | fast | 75.2 ns | 71.9–82.6 ns | 13.3M | 108 | 401 |
| Real | simple | 193.7 ns | 182.6–203.7 ns | 5.2M | 130 | 986 |
| Generated | fast | 45.2 ns | 43.2–47.0 ns | 22.1M | 54 | 119 |
| Generated | simple | 114.1 ns | 112.0–120.4 ns | 8.8M | 119 | 292 |

Tracking places in line made the fast book 22% slower on real data, and raised its p99 from
401 to 481 ns. It is still 2.9 times as fast as the simple one on real data and 3.7 times
on the generated feed. Real data has far more stocks and live orders, so less of the
book fits in the CPU's fastest caches. The times cover decoding and updating the book, not
the network or the disk.

[Measured](bench/book-places.json) with [bench/book.py](bench/book.py), which builds both
versions from git and takes turns between them. The machine is described under
[Benchmark](#benchmark), other heavy programs were closed, and Windows was on its Power saver
plan. "Per message" is the median of 7 runs without sampling. The percentiles are medians of 7
more runs that time every message. They include about 20 ns for reading the clock, which moves
in steps of about 10 ns. The real feed is Nasdaq's sample for November 28, 2025 up to 09:31:00:
31.4 million messages and up to 3,867,434 live orders. Its stock directory lists 12,076
symbols; how many of them had orders was not recorded. That is the day after Thanksgiving,
when Nasdaq closes early, so it is not a typical full day.

[An earlier measurement](bench/book-sample.json) of the version before places in line gave
127 ns per message and a p99 of 487 ns. What else the PC was doing then was not recorded, so
compare the two versions only within the tables above.

To repeat both comparisons with your own copy of the sample, which has to reach past 09:31 (the
first 500 MB do). They took about 7 and 2 minutes on this PC, without the builds:

```sh
python3 bench/book.py --commit ac5defc --commit 17e3578 --feed day.itch --until 09:31:00
python3 bench/book.py --commit c311fc3 --commit f845cbd --engine fast --feed day.itch --until 09:31:00
```

Not included: matching orders, hidden orders, and live feeds.

### What is a place in line worth?

Being first in line only helps if somebody trades before the price moves away. `replay
fills` measures how much it helps:

```sh
# Needs about 1.6 GB of the sample file, because it covers trading after 9:45.
./build/replay fills --input day.itch --from 09:45:00 --until 10:00:10 --symbol PLUG
```

```text
PLUG: chance of a fill within 10 s, joining every second from 09:45:00 to 09:59:59
  shares in line   samples     front    middle      back
            1-99         0         -         -         -
         100-499         0         -         -         -
        500-1999         1      0.0%      0.0%      0.0%
       2000-9999       121     22.3%     16.5%     16.5%
          10000+      1678     10.9%      3.0%      3.0%
```

At the front of PLUG's long lines, an order had about three and a half times the chance of
an order at the back. In NVDA at the same time, with 100–499 shares in line, the front had
89.5% and the back 88.8%: the price moved so quickly that the place hardly mattered.
The PLUG and NVDA results were measured separately on Nasdaq's sample file, and their output
is not saved in this repository.

- **Method.** Every second, [the program](src/fills.hpp) imagines one-share orders at the
  front, in the middle and at the back of the line, at the best bid and the best ask. It
  then follows the real feed. An imagined order is filled when an order behind it or at a
  worse price trades, or when an order arrives on the other side that would have traded
  with it.
- **Why imagined orders?** Most real orders are cancelled, and not at random, so the ones
  that stay until they trade are not a fair sample.
- **Why three places at once?** Lines are long in some stocks and short in others. Comparing
  long lines with short ones would compare different stocks. Here only the place differs.
- **Check.** Real orders took the part of imagined ones. Between 9:45 and 10:00, 278,825 of
  them counted as filled, and all but 2 had left the book by then. Those 2 were filled in an
  auction that Nasdaq finished reporting 0.3 ms later. The same check had found a mistake
  before: during a halt, orders can cross without trading. This check on real data was done
  separately and is not in this repository. The [tests](tests/fills.cpp) repeat it on a
  generated feed.
- **Limits.** This describes 15 minutes of one day; odds change during the day, so it is not
  a forecast. Samples a second apart overlap, so they count for less than their number
  suggests. One share does not move the market, but a large order would. Hidden orders and
  auctions are ignored.

## What the numbers mean

These fields are from `run`. `book` reports `messages` and `messages_per_second` instead
of `events`, and its `checksum` is described above.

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

## Quote replay design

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
make -s benchmark-book
# Or choose the workload and save machine-readable results:
python3 bench/run.py ./build/replay --events 1000000 --trials 7 > my-run.json
```

Measured on an AMD Ryzen 7 7800X3D running Ubuntu 24.04 under WSL2 on Windows 11,
GCC 13.3, `-O3 -DNDEBUG`, one replay thread, no CPU pinning. The
[driver](bench/run.py) makes unreported warm-up runs, then launches one process per
trial on the same files. Results vary with machine and load.

"Before" is the [first version](bench/before.json) (commit `2693682`, using its own
driver). "After" is commit `c3fd19a` ([results](bench/sample.json)), before the order book was
added. Each value is the median of 15 trials; for lag, the median of the 15 percentiles.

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

The full-speed replay loop did not change. Its medians, 212M events/s before and 197M
after, differ by less than the spread between trials. With every handler timed, service
p50 / p95 / p99 was 22 / 32 / 33 ns including clock overhead. The million-row fingerprint
was `3fd1fa072471f14b` in every run, before and after, from CSV and from binary.

**What the measurements showed**

The tables above come from the files in [bench](bench). The other numbers below come from
experiments and earlier runs during development, which are not in this repository.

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
  a real-time guarantee or a live feed parser. The hot-loop runs are
  short and other programs were running on the PC, so absolute rates are noisy.
- [GitHub Actions](.github/workflows/ci.yml) runs the tests with GCC and Clang on
  Linux, Clang on macOS, and `make sanitize` (AddressSanitizer with leak checking, and
  UndefinedBehaviorSanitizer). Native Windows is not a target; use WSL.
- In a one-off test that is not in this repository, the block-reading CSV loader was compared
  with the original on 14.5 million randomly damaged inputs: same rows or same error every
  time, apart from clearer wording for overlong rows. Use a new build directory when
  switching compilers or flags, e.g. `make BUILD=build-clang CXX=clang++ test`.

## Author

Created and maintained by Wei-Han (Steven) Chen · [stvn0a0.dev](https://stvn0a0.dev)

Released under the [MIT License](LICENSE).
