#include "capture.hpp"
#include "feed.hpp"
#include "replay.hpp"

#include <charconv>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace std::string_view_literals;
constexpr auto usage = R"(Usage:
  replay generate --events N [--seed S] > quotes.csv
  replay convert --input FILE --output FILE
  replay run --input FILE [--mode fast|paced] [--speed X]
             [--wait sleep|hybrid] [--sample-every N]

generate writes synthetic quotes to stdout. N: 1..5000000. Seed defaults to 42.
convert validates a capture and saves it in a binary format that loads faster.
run validates and preloads a capture, then writes one JSON report.
Both read CSV or binary, and accept - for stdin.
Fast is the default. Paced speed: 0.001..1000, up to 3 decimals, default 1.
Paced wait: sleep (default), or hybrid, which releases events closer to their time
by polling the clock for the last 200 us and so keeps a CPU core busy.
Sampling: 0 disables service timing (default); N > 0 times rows 1, 1+N, ...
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

void report(const replay::Result& r, replay::Options options, std::string_view wait,
            replay::ns load_ns) {
    const auto& stats = r.stats;
    std::cout << R"({"mode":")" << (options.paced ? "paced" : "fast") << '"'
              << R"(,"speed_milli":)" << (options.paced ? options.speed_milli : 0)
              << R"(,"wait":)" << (options.paced ? '"' + std::string(wait) + '"' : "null")
              << R"(,"sample_every":)" << options.sample_every
              << R"(,"events":)" << r.events << R"(,"load_ns":)" << load_ns
              << R"(,"elapsed_ns":)" << r.elapsed_ns << R"(,"events_per_second":)";
    if (r.elapsed_ns)
        std::cout << std::fixed << std::setprecision(2)
                  << (static_cast<double>(r.events) * 1e9 / static_cast<double>(r.elapsed_ns));
    else
        std::cout << "null"; // a sub-tick run cannot support a rate estimate
    std::cout << R"(,"checksum":")" << std::hex << std::setfill('0') << std::setw(16)
              << stats.checksum << std::dec << '"'
              << R"(,"symbols":)" << stats.symbols << R"(,"bid_changes":)" << stats.bid_changes
              << R"(,"max_spread_ticks":)" << stats.max_spread_ticks
              << R"(,"final_displayed_size":)" << stats.final_displayed_size
              << R"(,"service_ns":)";
    print_summary(r.service_ns);
    std::cout << R"(,"dispatch_lag_ns":)";
    print_summary(r.dispatch_lag_ns);
    std::cout << "}\n";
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
    const auto mode = take(flags, "--mode", "fast");
    if (mode != "fast" && mode != "paced") throw std::invalid_argument("mode must be fast or paced");
    replay::Options options;
    options.paced = mode == "paced";
    std::string_view wait = "sleep";
    if (options.paced) {
        options.speed_milli = parse_speed(take(flags, "--speed", "1"));
        wait = take(flags, "--wait", wait);
        if (wait != "sleep" && wait != "hybrid")
            throw std::invalid_argument("wait must be sleep or hybrid");
    }
    options.sample_every = number<std::uint32_t>(take(flags, "--sample-every", "0"), "--sample-every");
    require_empty(flags);

    std::ifstream file;
    auto& input = open_input(file, path);
    replay::SteadyTimer timer(wait == "hybrid" ? replay::hybrid_spin_ns : 0);
    const auto data = replay::load_any(input);
    const auto load_ns = timer.now();
    const auto result = replay::play(data, options, timer);
    report(result, options, wait, load_ns);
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
            require_empty(flags);
            replay::generate(std::cout, count, seed);
        } else if (command == "convert") {
            convert(flags);
        } else if (command == "run") {
            run(flags);
        } else {
            throw std::invalid_argument("unknown command");
        }
    } catch (const std::exception& e) {
        std::cerr << "replay: " << e.what() << "\nTry replay --help\n";
        return 1;
    }
}
