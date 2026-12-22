#include "capture.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <istream>
#include <ostream>
#include <stdexcept>
#include <type_traits>

namespace replay {
namespace {
// Records are copied to and from disk as they sit in memory.
static_assert(sizeof(Quote) == 32 && std::is_trivially_copyable_v<Quote>);
static_assert(std::endian::native == std::endian::little,
              "binary captures need byte swapping on this machine");

// Modelled on PNG: the first byte cannot start a text file, and converting line
// endings breaks the signature. The last byte is the format version.
constexpr char signature[8] = {'\x89', 'M', 'R', 'Q', '\r', '\n', '\x1a', '\x01'};

struct Header {
    char signature[8];
    std::uint64_t count;
    std::uint64_t checksum;
};
static_assert(sizeof(Header) == 24);

void read_exactly(std::istream& in, void* target, std::size_t bytes) {
    in.read(static_cast<char*>(target), static_cast<std::streamsize>(bytes));
    if (in.bad()) throw std::runtime_error("input read failed");
    if (!in) throw std::runtime_error("binary capture is truncated");
}

std::vector<Quote> load_binary(std::istream& in) {
    Header head;
    read_exactly(in, &head, sizeof head);
    if (std::memcmp(head.signature, signature, sizeof signature) != 0)
        throw std::runtime_error("damaged signature or unsupported binary capture version");
    if (!head.count || head.count > max_events)
        throw std::runtime_error("binary capture event count out of range");

    std::vector<Quote> quotes;
    quotes.reserve(head.count);
    auto checksum = checksum_seed;
    std::uint64_t previous_ts = 0;
    // One block at a time keeps the records in cache while they are checked, and
    // a false count cannot make us fill memory for records that are not there.
    constexpr std::size_t block = 32'768;
    while (quotes.size() < head.count) {
        const auto first = quotes.size();
        quotes.resize(std::min<std::size_t>(head.count, first + block));
        read_exactly(in, &quotes[first], (quotes.size() - first) * sizeof(Quote));
        for (auto i = first; i < quotes.size(); ++i) {
            validate(quotes[i], i + 1, previous_ts, "record", i + 1);
            previous_ts = quotes[i].ts_ns;
            checksum = mix(checksum, quotes[i]);
        }
    }
    if (in.peek() != std::istream::traits_type::eof())
        throw std::runtime_error("unexpected data after the last record");
    if (checksum != head.checksum)
        throw std::runtime_error("binary capture is damaged: fingerprint mismatch");
    return quotes;
}
} // namespace

std::vector<Quote> load_any(std::istream& in) {
    const auto first = in.peek();
    if (first == std::istream::traits_type::to_int_type(signature[0])) return load_binary(in);
    if (in.eof()) in.clear(); // peeking at an empty input is not a read failure
    return load(in);
}

void save_binary(std::ostream& out, std::span<const Quote> quotes) {
    Header head{{}, quotes.size(), checksum_seed};
    std::memcpy(head.signature, signature, sizeof signature);
    for (const auto& q : quotes) head.checksum = mix(head.checksum, q);
    out.write(reinterpret_cast<const char*>(&head), sizeof head);
    out.write(reinterpret_cast<const char*>(quotes.data()),
              static_cast<std::streamsize>(quotes.size_bytes()));
    if (!out.flush()) throw std::runtime_error("binary output failed");
}
} // namespace replay
