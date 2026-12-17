#include "feed.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <istream>
#include <ostream>
#include <random>
#include <stdexcept>
#include <string>

namespace replay {
namespace {
[[noreturn]] void row_error(std::size_t line, std::string_view problem) {
    throw std::runtime_error("line " + std::to_string(line) + ": " + std::string(problem));
}

// One limited, unquoted numeric dialect. Reject partially parsed fields, overflows,
// and missing/extra commas instead of silently accepting a damaged capture.
template<typename T>
T field(std::string_view& rest, std::size_t line, std::string_view name, bool last = false) {
    T number{};
    const auto end = rest.data() + rest.size();
    const auto [ptr, ec] = std::from_chars(rest.data(), end, number);
    if (ec != std::errc{} || (last ? ptr != end : (ptr == end || *ptr != ','))) {
        row_error(line, "invalid field or separator: " + std::string(name));
    }
    if (!last) rest.remove_prefix(static_cast<std::size_t>(ptr - rest.data()) + 1);
    return number;
}

Quote parse(std::string_view row, std::size_t line) {
    Quote q{};
    q.seq = field<std::uint32_t>(row, line, "seq");
    q.ts_ns = field<std::uint64_t>(row, line, "ts_ns");
    q.symbol = field<std::uint32_t>(row, line, "symbol");
    q.bid_ticks = field<std::uint32_t>(row, line, "bid_ticks");
    q.ask_ticks = field<std::uint32_t>(row, line, "ask_ticks");
    q.bid_size = field<std::uint32_t>(row, line, "bid_size");
    q.ask_size = field<std::uint32_t>(row, line, "ask_size", true);
    if (q.seq != line - 1) row_error(line, "expected sequence " + std::to_string(line - 1));
    if (q.symbol >= max_symbols) row_error(line, "symbol out of range");
    if (!q.bid_ticks || q.ask_ticks <= q.bid_ticks) row_error(line, "require 0 < bid < ask");
    if (!q.bid_size || !q.ask_size) row_error(line, "sizes must be positive");
    return q;
}
} // namespace

std::vector<Quote> load(std::istream& in) {
    std::vector<Quote> quotes;
    char buffer[162]; // at most 160 data bytes, optional CR and terminator
    std::size_t line = 0;
    while (in.getline(buffer, sizeof buffer)) {
        ++line;
        // gcount includes a consumed LF, but not the null terminator.
        const auto size = static_cast<std::size_t>(in.gcount() - (in.eof() ? 0 : 1));
        std::string_view row(buffer, size);
        if (row.ends_with('\r')) row.remove_suffix(1);
        if (row.size() > 160) row_error(line, "row exceeds 160 bytes");
        if (line == 1) {
            if (row != header) row_error(line, "unexpected header");
            continue;
        }
        if (quotes.size() == max_events) row_error(line, "event limit exceeded");
        auto q = parse(row, line);
        if (!quotes.empty() && q.ts_ns < quotes.back().ts_ns) {
            row_error(line, "timestamp moved backwards");
        }
        quotes.push_back(q);
    }
    if (in.bad()) throw std::runtime_error("input read failed");
    if (!in.eof()) row_error(line + 1, "input failure or row exceeds 160 bytes");
    if (!line) row_error(1, "missing header");
    if (quotes.empty()) row_error(2, "no events");
    return quotes;
}

void generate(std::ostream& out, std::uint32_t count, std::uint64_t seed) {
    if (!count || count > max_events) throw std::invalid_argument("event count out of range");
    // Use the engine directly: distribution implementations can differ across
    // libraries. A tiny modulo bias is fine for this artificial load generator.
    std::mt19937_64 rng(seed);
    std::array<int, 64> bids{};
    for (int i = 0; i < 64; ++i) bids[static_cast<std::size_t>(i)] = 10'000 + i * 100;
    out << header << '\n';
    std::uint64_t time = 0;
    for (std::uint32_t seq = 1; seq <= count; ++seq) {
        if (seq > 1 && rng() % 10 != 0) time += 50'000 + rng() % 100'001;
        const auto symbol = rng() % bids.size();
        auto& bid = bids[symbol];
        bid = std::max(1, bid + static_cast<int>(rng() % 5) - 2);
        const auto ask = bid + 1 + static_cast<int>(rng() % 4);
        const auto bid_size = 1 + rng() % 1'000;
        const auto ask_size = 1 + rng() % 1'000;
        out << seq << ',' << time << ',' << symbol << ',' << bid << ',' << ask
            << ',' << bid_size << ',' << ask_size << '\n';
    }
    if (!out.flush()) throw std::runtime_error("CSV output failed");
}
} // namespace replay
