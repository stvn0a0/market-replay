#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <string>
#include <string_view>
#include <vector>

namespace replay {
inline constexpr std::string_view header =
    "seq,ts_ns,symbol,bid_ticks,ask_ticks,bid_size,ask_size";
inline constexpr std::uint32_t max_events = 5'000'000;
inline constexpr std::uint32_t max_symbols = 4096;

// Also the record layout of binary captures, so keep the order and sizes of the
// fields. The row limit lets us store seq in 32 bits.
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

// Order-sensitive, non-cryptographic fingerprint. For quotes it covers every field.
inline constexpr std::uint64_t checksum_seed = 0x6a09e667f3bcc909ULL;
constexpr std::uint64_t mix(std::uint64_t checksum, std::uint64_t a, std::uint64_t b) {
    return std::rotl(checksum ^ a, 23) * 0x9e3779b185ebca87ULL + b;
}
constexpr std::uint64_t pair(std::uint32_t high, std::uint32_t low) {
    return (static_cast<std::uint64_t>(high) << 32) | low;
}
constexpr std::uint64_t mix(std::uint64_t checksum, const Quote& q) {
    const auto a = q.ts_ns ^ std::rotl(pair(q.seq, q.symbol), 13);
    const auto b = pair(q.bid_ticks, q.ask_ticks) ^ std::rotl(pair(q.bid_size, q.ask_size), 29);
    return mix(checksum, a, b);
}

// Throws "<unit> <position>: <problem>", e.g. "line 3: symbol out of range".
[[noreturn]] void reject(std::string_view unit, std::size_t position, std::string_view problem);

// The rules every event must meet, whichever format it was read from.
inline void validate(const Quote& q, std::size_t expected_seq, std::uint64_t previous_ts,
                     std::string_view unit, std::size_t position) {
    if (q.seq != expected_seq)
        reject(unit, position, "expected sequence " + std::to_string(expected_seq));
    if (q.symbol >= max_symbols) reject(unit, position, "symbol out of range");
    if (!q.bid_ticks || q.ask_ticks <= q.bid_ticks) reject(unit, position, "require 0 < bid < ask");
    if (!q.bid_size || !q.ask_size) reject(unit, position, "sizes must be positive");
    if (q.ts_ns < previous_ts) reject(unit, position, "timestamp moved backwards");
}

void generate(std::ostream& out, std::uint32_t count, std::uint64_t seed);
// Reads CSV in blocks. The block size affects speed only, never the rows.
std::vector<Quote> load(std::istream& in, std::size_t block_bytes = 1 << 20);
} // namespace replay
