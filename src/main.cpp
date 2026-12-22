#include "book_replay.hpp"
#include "book_text.hpp"
#include "capture.hpp"
#include "feed.hpp"
#include "fills.hpp"
#include "itch.hpp"
#include "order_book.hpp"
#include "replay.hpp"
#include "simple_book.hpp"

#include <charconv>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace std::string_view_literals;
constexpr auto usage = R"(Usage:
  replay generate --events N [--seed S] [--format csv|itch] > FILE
  replay convert --input FILE --output FILE
  replay run --input FILE [TIMING]
  replay book --input FILE [--until HH:MM:SS] [--engine fast|simple] [TIMING]
  replay book --input FILE [--until HH:MM:SS] --symbol NAME [--depth N | --queue N]
  replay book --input FILE [--until HH:MM:SS] --order ID
  replay fills --input FILE [--from HH:MM:SS] [--until HH:MM:SS] [--symbol NAME]
               [--within SECONDS]
TIMING: [--mode fast|paced] [--speed X] [--wait sleep|hybrid] [--sample-every N]

generate writes synthetic quotes (csv, the default) or order messages (itch) to
stdout. N: 1..5000000. Seed defaults to 42.
convert validates quotes and saves them in a binary format that loads faster.
run replays quotes, from CSV or binary, and writes one JSON report.
book rebuilds the full order book of every stock from an unpacked Nasdaq
TotalView-ITCH 5.0 file, and writes one JSON report. --until stops after that time
of day. Instead of the report, it can show:
  --symbol NAME             that stock's best N price levels (--depth, default 10)
  --symbol NAME --queue N   the first N orders in line at its best bid and best ask
  --order ID                one order's place in line
fills estimates from the same kind of file how likely an order is to be filled, by its
place in line. Every second it imagines orders of one share at the front, middle and back
of the line at the best bid and best ask, and follows what trades within the next
SECONDS: 1..3600, default 10. It starts --from a time of day, default 09:30:00.
Every --input accepts - for stdin.

Fast is the default mode. Paced speed: 0.001..1000, up to 3 decimals, default 1.
Paced wait: sleep (default), or hybrid, which releases events closer to their time
by polling the clock for the last 200 us and so keeps a CPU core busy.
Sampling: 0 disables service timing (default); N > 0 times events 1, 1+N, ...
)"sv;

using Flags = std::map<std::string_view, std::string_view>;

Flags collect(int argc, char* argv[]) {
    Flags flags;
    for (int i = 2; i < argc; i += 2) {
        const std::string_view key(argv[i]);
        if (!key.starts_with("--") || i + 1 >= argc || std::string_view(argv[i+1]).starts_with("--"))
            throw std::invalid_argument("expected flag and value: " + std::string(key));
        if (!flags.emplace(key, argv[i+1]).second)
            throw std::invalid_argument("duplicate flag: " + std::string(key));
    }
    return flags;
}

std::string_view take(Flags& flags, std::string_view key, std::string_view fallback = {}) {
    if (auto node = flags.extract(key); !node.empty()) return node.mapped();
    if (fallback.empty()) throw std::invalid_argument("missing " + std::string(key));
    return fallback;
}

void require_empty(const Flags& flags) {
    if (!flags.empty())
        throw std::invalid_argument("unexpected flag: " + std::string(flags.begin()->first));
}

template<typename T>
T number(std::string_view text, std::string_view key) {
    T n{};
    const auto end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(text.data(), end, n);
    if (ec != std::errc{} || ptr != end)
        throw std::invalid_argument("invalid unsigned integer for " + std::string(key));
    return n;
}

std::uint32_t parse_speed(std::string_view value) {
    // Fixed-point avoids accepting NaN or rounding sub-millisecond fractions.
    const auto dot = value.find('.');
    const auto whole = number<std::uint32_t>(value.substr(0, dot), "--speed");
    if (whole > 1000) throw std::invalid_argument("speed exceeds 1000x");
    std::uint32_t fraction = 0;
    if (dot != std::string_view::npos) {
        auto digits = value.substr(dot + 1);
        if (digits.size() > 3) throw std::invalid_argument("at most 3 decimals for --speed");
        fraction = number<std::uint32_t>(digits, "--speed");
        for (auto n = digits.size(); n < 3; ++n) fraction *= 10;
    }
    const auto speed = whole * 1000 + fraction;
    replay::validate_schedule(0, speed);
    return speed;
}

void print_summary(const replay::Summary& s) {
    if (!s.samples) {
        std::cout << "null";
        return;
    }
    std::cout << R"({"samples":)" << s.samples << R"(,"p50":)" << s.p50
              << R"(,"p95":)" << s.p95 << R"(,"p99":)" << s.p99
              << R"(,"max":)" << s.max << '}';
}

struct Pace {
    replay::Options options;
    std::string_view wait = "sleep";

    replay::SteadyTimer timer() const {
        return replay::SteadyTimer(wait == "hybrid" ? replay::hybrid_spin_ns : 0);
    }
};

Pace parse_pace(Flags& flags) {
    Pace pace;
    const auto mode = take(flags, "--mode", "fast");
    if (mode != "fast" && mode != "paced") throw std::invalid_argument("mode must be fast or paced");
    pace.options.paced = mode == "paced";
    if (pace.options.paced) {
        pace.options.speed_milli = parse_speed(take(flags, "--speed", "1"));
        pace.wait = take(flags, "--wait", pace.wait);
        if (pace.wait != "sleep" && pace.wait != "hybrid")
            throw std::invalid_argument("wait must be sleep or hybrid");
    }
    pace.options.sample_every = number<std::uint32_t>(take(flags, "--sample-every", "0"), "--sample-every");
    return pace;
}

// The parts of a report that quotes and order messages share. `unit` names the events.
void print_pace(const Pace& pace) {
    const auto& options = pace.options;
    std::cout << R"({"mode":")" << (options.paced ? "paced" : "fast") << '"'
              << R"(,"speed_milli":)" << (options.paced ? options.speed_milli : 0)
              << R"(,"wait":)" << (options.paced ? '"' + std::string(pace.wait) + '"' : "null")
              << R"(,"sample_every":)" << options.sample_every;
}

void print_rate(const replay::Timing& timing, replay::ns load_ns, std::string_view unit, std::uint64_t checksum) {
    std::cout << ",\"" << unit << "\":" << timing.events << R"(,"load_ns":)" << load_ns
              << R"(,"elapsed_ns":)" << timing.elapsed_ns << ",\"" << unit << "_per_second\":";
    if (timing.elapsed_ns)
        std::cout << std::fixed << std::setprecision(2)
                  << (static_cast<double>(timing.events) * 1e9 / static_cast<double>(timing.elapsed_ns));
    else
        std::cout << "null"; // a sub-tick run cannot support a rate estimate
    std::cout << R"(,"checksum":")" << std::hex << std::setfill('0') << std::setw(16)
              << checksum << std::dec << '"';
}

void print_times(const replay::Timing& timing) {
    std::cout << R"(,"service_ns":)";
    print_summary(timing.service_ns);
    std::cout << R"(,"dispatch_lag_ns":)";
    print_summary(timing.dispatch_lag_ns);
    std::cout << "}\n";
}

void finish_output() {
    if (!std::cout.flush()) throw std::runtime_error("report output failed");
}

std::istream& open_input(std::ifstream& file, const std::string& path) {
    if (path == "-") return std::cin;
    file.open(path, std::ios::binary);
    if (!file) throw std::runtime_error("cannot open " + path);
    return file;
}

void convert(Flags& flags) {
    const std::string input(take(flags, "--input"));
    const std::string output(take(flags, "--output"));
    require_empty(flags);
    std::error_code ignored; // a missing output file is the normal case
    if (std::filesystem::equivalent(input, output, ignored))
        throw std::invalid_argument("--input and --output are the same file");

    // Open the output only after the whole input proved valid, so that a bad
    // capture never replaces a good one.
    std::ifstream file;
    const auto data = replay::load_any(open_input(file, input));
    std::ofstream out(output, std::ios::binary);
    if (!out) throw std::runtime_error("cannot write " + output);
    replay::save_binary(out, data);
}

void run(Flags& flags) {
    const std::string path(take(flags, "--input"));
    const auto pace = parse_pace(flags);
    require_empty(flags);

    std::ifstream file;
    auto& input = open_input(file, path);
    auto timer = pace.timer();
    const auto data = replay::load_any(input);
    const auto load_ns = timer.now();
    const auto result = replay::play(data, pace.options, timer);

    const auto& stats = result.stats;
    print_pace(pace);
    print_rate(result, load_ns, "events", stats.checksum);
    std::cout << R"(,"symbols":)" << stats.symbols << R"(,"bid_changes":)" << stats.bid_changes
              << R"(,"max_spread_ticks":)" << stats.max_spread_ticks
              << R"(,"final_displayed_size":)" << stats.final_displayed_size;
    print_times(result);
    finish_output();
}

replay::ItchCapture load_feed(const std::string& path, std::uint64_t until) {
    std::ifstream file;
    return replay::load_itch(open_input(file, path), until);
}

replay::BookReplay<replay::OrderBook> replay_all(const replay::ItchCapture& feed) {
    replay::BookReplay<replay::OrderBook> replay(feed.most_live_orders);
    for (const auto message : feed) replay.apply(message);
    return replay;
}

void print_title(const replay::ItchCapture& feed, std::string_view symbol) {
    std::cout << symbol << " at " << replay::clock_text(feed.last_ts) << ", after " << feed.messages << " messages\n";
}

std::uint16_t find_stock(const replay::ItchCapture& feed, const std::string& symbol) {
    const auto stock = feed.locates.find(symbol);
    if (stock == feed.locates.end()) throw std::runtime_error("no stock named " + symbol + " in this feed");
    return stock->second;
}

void show_stock(const replay::ItchCapture& feed, const std::string& symbol, std::size_t rows, bool queue) {
    const auto stock = find_stock(feed, symbol);
    const auto replay = replay_all(feed);
    const auto& book = replay.book();
    const auto bids = book.depth(stock, replay::Side::buy), asks = book.depth(stock, replay::Side::sell);
    print_title(feed, symbol);
    if (queue) {
        for (const auto side : {replay::Side::buy, replay::Side::sell}) {
            const auto& levels = side == replay::Side::buy ? bids : asks;
            const auto price = levels.empty() ? 0 : levels.front().price;
            replay::print_line(std::cout, side, book.line(stock, side, price), price, rows);
        }
    } else {
        replay::print_depth(std::cout, bids, asks, rows);
    }
    finish_output();
}

void show_order(const replay::ItchCapture& feed, std::uint64_t order) {
    const auto replay = replay_all(feed);
    const auto place = [&] {
        try {
            return replay.book().place(order);
        } catch (const replay::BookError&) {
            throw std::runtime_error("order " + std::to_string(order) + " is not in the book at "
                                     + replay::clock_text(feed.last_ts));
        }
    }();
    std::string symbol = "stock " + std::to_string(place.stock); // if the feed never named it
    for (const auto& [name, locate] : feed.locates)
        if (locate == place.stock) symbol = name;
    print_title(feed, symbol);
    replay::print_place(std::cout, order, symbol, place,
                        replay.book().line(place.stock, place.side, place.price).size());
    finish_output();
}

void fills(Flags& flags) {
    const std::string path(take(flags, "--input"));
    const auto from = replay::parse_clock(take(flags, "--from", "09:30:00"));
    auto until = replay::no_time_limit;
    if (flags.contains("--until")) until = replay::parse_clock(take(flags, "--until"));
    std::string symbol;
    if (flags.contains("--symbol")) symbol = take(flags, "--symbol");
    const auto seconds = number<std::uint32_t>(take(flags, "--within", "10"), "--within");
    if (!seconds || seconds > 3600) throw std::invalid_argument("--within must be 1 to 3600 seconds");
    require_empty(flags);

    const auto feed = load_feed(path, until);
    std::optional<std::uint16_t> stock;
    if (!symbol.empty()) stock = find_stock(feed, symbol);
    const auto within = replay::ns{seconds} * 1'000'000'000;
    const auto trials = replay::try_fills(feed, from, within, stock);
    if (trials.empty()) throw std::runtime_error("no stock had both a bid and an ask");
    std::cout << (stock ? symbol : std::to_string(feed.locates.size()) + " stocks")
              << ": chance of a fill within " << seconds << " s, joining every second from "
              << replay::clock_text(trials.front().joined) << " to " << replay::clock_text(trials.back().joined) << '\n';
    replay::print_fill_odds(std::cout, replay::fill_odds(trials, within));
    finish_output();
}

void book(Flags& flags) {
    const std::string path(take(flags, "--input"));
    auto until = replay::no_time_limit;
    if (flags.contains("--until")) until = replay::parse_clock(take(flags, "--until"));
    if (flags.contains("--symbol")) {
        const std::string symbol(take(flags, "--symbol"));
        const bool queue = flags.contains("--queue");
        const auto size = queue ? "--queue"sv : "--depth"sv;
        const auto rows = number<std::uint32_t>(take(flags, size, "10"), size);
        if (!rows) throw std::invalid_argument(std::string(size) + " must be at least 1");
        require_empty(flags);
        show_stock(load_feed(path, until), symbol, rows, queue);
        return;
    }
    if (flags.contains("--order")) {
        const auto order = number<std::uint64_t>(take(flags, "--order"), "--order");
        require_empty(flags);
        show_order(load_feed(path, until), order);
        return;
    }
    const auto engine = take(flags, "--engine", "fast");
    if (engine != "fast" && engine != "simple") throw std::invalid_argument("engine must be fast or simple");
    const auto pace = parse_pace(flags);
    require_empty(flags);

    auto timer = pace.timer();
    const auto feed = load_feed(path, until);
    const auto load_ns = timer.now();
    const auto result = engine == "fast" ? replay::play_book<replay::OrderBook>(feed, pace.options, timer)
                                         : replay::play_book<replay::SimpleBook>(feed, pace.options, timer);

    const auto& stats = result.stats;
    print_pace(pace);
    std::cout << R"(,"engine":")" << engine << '"';
    print_rate(result, load_ns, "messages", stats.checksum);
    std::cout << R"(,"stocks":)" << feed.locates.size() << R"(,"adds":)" << stats.adds
              << R"(,"executions":)" << stats.executions << R"(,"cancels":)" << stats.cancels
              << R"(,"deletes":)" << stats.deletes << R"(,"replaces":)" << stats.replaces
              << R"(,"executions_first_in_line":)" << stats.executions_first_in_line
              << R"(,"executions_at_another_price":)" << stats.executions_at_another_price
              << R"(,"executed_shares":)" << stats.executed_shares
              << R"(,"live_orders":)" << stats.live_orders
              << R"(,"peak_live_orders":)" << stats.peak_live_orders;
    print_times(result);
    finish_output();
}
} // namespace

int main(int argc, char* argv[]) {
    std::ios::sync_with_stdio(false);
    std::cin.tie(nullptr);
    try {
        if (argc < 2) throw std::invalid_argument("missing command");
        const std::string_view command(argv[1]);
        if (argc == 2 && (command == "--help" || command == "-h")) {
            std::cout << usage;
            return 0;
        }
        auto flags = collect(argc, argv);
        if (command == "generate") {
            const auto count = number<std::uint32_t>(take(flags, "--events"), "--events");
            const auto seed = number<std::uint64_t>(take(flags, "--seed", "42"), "--seed");
            const auto format = take(flags, "--format", "csv");
            if (format != "csv" && format != "itch") throw std::invalid_argument("format must be csv or itch");
            require_empty(flags);
            if (format == "itch") replay::generate_itch(std::cout, count, seed);
            else replay::generate(std::cout, count, seed);
        } else if (command == "convert") {
            convert(flags);
        } else if (command == "run") {
            run(flags);
        } else if (command == "book") {
            book(flags);
        } else if (command == "fills") {
            fills(flags);
        } else {
            throw std::invalid_argument("unknown command");
        }
    } catch (const std::exception& e) {
        std::cerr << "replay: " << e.what() << "\nTry replay --help\n";
        return 1;
    }
}
