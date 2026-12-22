#pragma once

#include "feed.hpp"

#include <iosfwd>
#include <span>
#include <vector>

namespace replay {
// Binary captures skip text parsing but not validation. All integers are
// little-endian. A 24-byte header holds an 8-byte signature, a 64-bit event count
// and the 64-bit checksum that `run` reports. One 32-byte record per event follows,
// with the fields in the order of Quote.
void save_binary(std::ostream& out, std::span<const Quote> quotes);

// Reads CSV or binary. The first byte tells them apart.
std::vector<Quote> load_any(std::istream& in);
} // namespace replay
