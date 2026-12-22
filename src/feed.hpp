#pragma once

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <string_view>
#include <vector>

namespace replay {
inline constexpr std::string_view header =
    "seq,ts_ns,symbol,bid_ticks,ask_ticks,bid_size,ask_size";
inline constexpr std::uint32_t max_events = 5'000'000;
inline constexpr std::uint32_t max_symbols = 4096;

// In-memory fields, not a wire struct. The row limit lets us store seq in 32 bits.
struct Quote {
    std::uint64_t ts_ns;
    std::uint32_t seq;
    std::uint32_t symbol;
    std::uint32_t bid_ticks;
    std::uint32_t ask_ticks;
    std::uint32_t bid_size;
    std::uint32_t ask_size;
    bool operator==(const Quote&) const = default;
};

void generate(std::ostream& out, std::uint32_t count, std::uint64_t seed);
// Reads CSV in blocks. The block size affects speed only, never the rows.
std::vector<Quote> load(std::istream& in, std::size_t block_bytes = 1 << 20);
} // namespace replay
