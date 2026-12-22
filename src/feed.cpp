#include "feed.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstring>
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

constexpr std::size_t max_row_bytes = 160; // excluding CR and LF

// Splits a stream into rows without a library call per row. When a row straddles
// two blocks, its first part moves to the front of the buffer and the next read
// completes it.
class RowReader {
    std::istream& in_;
    std::vector<char> buffer_;
    std::size_t begin_ = 0, end_ = 0;

public:
    RowReader(std::istream& in, std::size_t block_bytes)
        : in_(in), buffer_(std::max(block_bytes, max_row_bytes + 2)) {}

    // Yields a row without its LF; it stays valid until the next call. An overlong
    // row may come back cut short, but always long enough for load() to reject it.
    bool next(std::string_view& row) {
        std::size_t searched = 0;
        while (true) {
            const char* const first = buffer_.data() + begin_;
            const std::size_t size = end_ - begin_;
            if (const auto* lf = static_cast<const char*>(
                    std::memchr(first + searched, '\n', size - searched))) {
                row = {first, static_cast<std::size_t>(lf - first)};
                begin_ += row.size() + 1;
                return true;
            }
            if (in_.bad()) return false; // do not mistake a partial row for a real one
            if (size > max_row_bytes + 1 || (!in_ && size)) {
                row = {first, size};
                begin_ = end_;
                return true;
            }
            if (!in_) return false;
            searched = size;
            std::memmove(buffer_.data(), first, size);
            in_.read(buffer_.data() + size, static_cast<std::streamsize>(buffer_.size() - size));
            begin_ = 0;
            end_ = size + static_cast<std::size_t>(in_.gcount());
        }
    }
};

// One limited, unquoted numeric dialect. Reject partially parsed fields, overflows,
// and missing/extra commas instead of silently accepting a damaged capture.
Quote parse(std::string_view row, std::size_t line) {
    const char* next = row.data();
    const char* const end = next + row.size();
    const auto field = [&](auto& number, std::string_view name, bool last = false) {
        const auto [ptr, ec] = std::from_chars(next, end, number);
        if (ec != std::errc{} || (last ? ptr != end : (ptr == end || *ptr != ',')))
            row_error(line, "invalid field or separator: " + std::string(name));
        next = last ? ptr : ptr + 1;
    };
    Quote q;
    field(q.seq, "seq");
    field(q.ts_ns, "ts_ns");
    field(q.symbol, "symbol");
    field(q.bid_ticks, "bid_ticks");
    field(q.ask_ticks, "ask_ticks");
    field(q.bid_size, "bid_size");
    field(q.ask_size, "ask_size", true);
    if (q.seq != line - 1) row_error(line, "expected sequence " + std::to_string(line - 1));
    if (q.symbol >= max_symbols) row_error(line, "symbol out of range");
    if (!q.bid_ticks || q.ask_ticks <= q.bid_ticks) row_error(line, "require 0 < bid < ask");
    if (!q.bid_size || !q.ask_size) row_error(line, "sizes must be positive");
    return q;
}

// A file's size bounds its row count, so one reservation avoids copying every row
// each time the array grows. Reserved pages that are never written use no memory.
// Pipes have no size; their array grows as needed.
std::size_t most_rows(std::istream& in) {
    const auto begin = in.tellg();
    if (begin == std::istream::pos_type(-1)) return 0;
    in.seekg(0, std::ios::end);
    const auto bytes = in.tellg() - begin;
    in.clear();
    in.seekg(begin);
    constexpr std::string_view shortest_row = "1,0,0,1,2,1,1\n";
    return std::min<std::size_t>(max_events, static_cast<std::size_t>(std::max<std::streamoff>(bytes, 0))
                                                 / shortest_row.size());
}
} // namespace

std::vector<Quote> load(std::istream& in, std::size_t block_bytes) {
    std::vector<Quote> quotes;
    quotes.reserve(most_rows(in));
    RowReader rows(in, block_bytes);
    std::string_view row;
    std::size_t line = 0;
    while (rows.next(row)) {
        ++line;
        if (row.ends_with('\r')) row.remove_suffix(1);
        if (row.size() > max_row_bytes) row_error(line, "row exceeds 160 bytes");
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
