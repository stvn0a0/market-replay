#pragma once

#include "book.hpp"

#include <cstdint>
#include <iosfwd>
#include <span>
#include <string>
#include <string_view>

namespace replay {
// "09:30:00" to nanoseconds since midnight, and back.
std::uint64_t parse_clock(std::string_view text);
std::string clock_text(std::uint64_t ts_ns);

// 1/10,000 dollars to "177.01"; keeps four decimals only when they are needed.
std::string price_text(std::uint32_t price);

// Both sides next to each other, best price first, at most `rows` levels each.
void print_depth(std::ostream& out, std::span<const Level> bids, std::span<const Level> asks, std::size_t rows);

// The first `rows` orders in line at one price, or a note that the side is empty.
void print_line(std::ostream& out, Side side, std::span<const Waiting> line, std::uint32_t price, std::size_t rows);

// Where one order waits. `orders` is the length of its line.
void print_place(std::ostream& out, std::uint64_t order, std::string_view stock, const Place& place, std::size_t orders);
} // namespace replay
