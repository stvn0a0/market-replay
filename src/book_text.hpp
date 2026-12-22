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
} // namespace replay
