#include "book_text.hpp"

#include <algorithm>
#include <cstdio>
#include <ostream>
#include <stdexcept>

namespace replay {
namespace {
template<class... Values>
std::string format(const char* pattern, Values... values) {
    char text[128];
    std::snprintf(text, sizeof text, pattern, values...);
    return text;
}

const char* name(Side side) { return side == Side::buy ? "bid" : "ask"; }

std::string count(std::uint64_t n, const char* unit) {
    return std::to_string(n) + ' ' + unit + (n == 1 ? "" : "s");
}
} // namespace

std::uint64_t parse_clock(std::string_view text) {
    const auto fail = [] { throw std::invalid_argument("time must be HH:MM:SS, for example 09:30:00"); };
    if (text.size() != 8 || text[2] != ':' || text[5] != ':') fail();
    const auto two_digits = [&](std::size_t at, unsigned limit) {
        const auto high = static_cast<unsigned>(text[at] - '0'), low = static_cast<unsigned>(text[at + 1] - '0');
        if (high > 9 || low > 9 || high * 10 + low >= limit) fail();
        return high * 10 + low;
    };
    const auto seconds = two_digits(0, 24) * 3600 + two_digits(3, 60) * 60 + two_digits(6, 60);
    return std::uint64_t{seconds} * 1'000'000'000;
}

std::string clock_text(std::uint64_t ts_ns) {
    const auto seconds = static_cast<unsigned long long>(ts_ns / 1'000'000'000);
    return format("%02llu:%02llu:%02llu", seconds / 3600, seconds / 60 % 60, seconds % 60);
}

std::string price_text(std::uint32_t price) {
    const unsigned dollars = price / 10'000, rest = price % 10'000;
    return rest % 100 ? format("%u.%04u", dollars, rest) : format("%u.%02u", dollars, rest / 100);
}

void print_depth(std::ostream& out, std::span<const Level> bids, std::span<const Level> asks, std::size_t rows) {
    if (bids.empty() && asks.empty()) {
        out << "(no live orders)\n";
        return;
    }
    out << "  orders      shares          bid | ask                shares  orders\n";
    for (std::size_t i = 0; i < std::min(rows, std::max(bids.size(), asks.size())); ++i) {
        out << (i < bids.size() ? format("%8u%12llu%13s", bids[i].orders,
                                         static_cast<unsigned long long>(bids[i].shares),
                                         price_text(bids[i].price).c_str())
                                : std::string(33, ' '))
            << " |";
        if (i < asks.size())
            out << format(" %-13s%12llu%8u", price_text(asks[i].price).c_str(),
                          static_cast<unsigned long long>(asks[i].shares), asks[i].orders);
        out << '\n';
    }
}

void print_line(std::ostream& out, Side side, std::span<const Waiting> line, std::uint32_t price, std::size_t rows) {
    out << "best " << name(side) << (line.empty() ? ": no live orders\n" : ' ' + price_text(price) + ": ");
    if (line.empty()) return;
    std::uint64_t shares = 0;
    for (const auto& waiting : line) shares += waiting.shares;
    out << count(line.size(), "order") << ", " << count(shares, "share") << '\n'
        << "   place      shares  shares ahead                 order\n";
    std::uint64_t ahead = 0;
    for (std::size_t i = 0; i < std::min(rows, line.size()); ++i) {
        out << format("%8zu%12u%14llu%22llu\n", i + 1, line[i].shares, static_cast<unsigned long long>(ahead),
                      static_cast<unsigned long long>(line[i].order));
        ahead += line[i].shares;
    }
    if (rows < line.size()) out << "  and " << line.size() - rows << " more\n";
}

void print_place(std::ostream& out, std::uint64_t order, std::string_view stock, const Place& place, std::size_t orders) {
    out << "order " << order << ": " << name(place.side) << " for " << count(place.shares, "share") << " of " << stock
        << " at " << price_text(place.price) << "\nplace " << place.orders_ahead + 1 << " of " << orders
        << " in line, " << count(place.shares_ahead, "share") << " ahead\n";
}
} // namespace replay
