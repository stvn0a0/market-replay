#pragma once

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <limits>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace replay {
// One message of a Nasdaq TotalView-ITCH 5.0 feed, read in place. Integers are
// big-endian. The offsets come from Nasdaq's specification:
// https://www.nasdaqtrader.com/content/technicalsupport/specifications/dataproducts/NQTVITCHspecification.pdf
// Which fields exist depends on the type. load_itch() checks the lengths.
class Message {
    const unsigned char* bytes_;

    template<int Size>
    std::uint64_t number(int offset) const {
        std::uint64_t value = 0;
        for (int i = 0; i < Size; ++i) value = value << 8 | bytes_[offset + i];
        return value;
    }
    std::uint32_t number32(int offset) const { return static_cast<std::uint32_t>(number<4>(offset)); }

public:
    explicit Message(const unsigned char* bytes) : bytes_(bytes) {}

    // Every message
    char type() const { return static_cast<char>(bytes_[0]); }
    std::uint16_t locate() const { return static_cast<std::uint16_t>(number<2>(1)); } // stock number
    std::uint64_t ts_ns() const { return number<6>(5); } // since midnight, New York

    // R: names the stock behind a locate number
    std::string_view directory_stock() const { return {reinterpret_cast<const char*>(bytes_ + 11), 8}; }

    // H: T while the stock trades; H, P or Q while it is halted, paused or quote-only
    char trading_state() const { return static_cast<char>(bytes_[19]); }

    // Every order message: A, F (add), E, C (execute), X (cancel), D (delete), U (replace)
    std::uint64_t order() const { return number<8>(11); }

    // A, F
    char side() const { return static_cast<char>(bytes_[19]); } // B or S
    std::uint32_t added_shares() const { return number32(20); }
    std::uint32_t added_price() const { return number32(32); } // 1/10,000 dollar

    // E, C, X
    std::uint32_t removed_shares() const { return number32(19); }

    // U
    std::uint64_t new_order() const { return number<8>(19); }
    std::uint32_t new_shares() const { return number32(27); }
    std::uint32_t new_price() const { return number32(31); }
};

// A loaded feed: messages end to end, each after its 2-byte length.
struct ItchCapture {
    std::vector<unsigned char> bytes;
    std::size_t messages{};
    std::uint64_t first_ts{}, last_ts{};
    // Adds minus deletes, at its highest. Executions and cancels can only lower the
    // real number, so a table with this many places never has to grow.
    std::size_t most_live_orders{};
    std::map<std::string, std::uint16_t, std::less<>> locates; // stock name to number

    class Iterator {
        const unsigned char* frame_;

    public:
        explicit Iterator(const unsigned char* frame) : frame_(frame) {}
        Message operator*() const { return Message(frame_ + 2); }
        Iterator& operator++() {
            frame_ += 2 + (frame_[0] << 8 | frame_[1]);
            return *this;
        }
        bool operator==(const Iterator&) const = default;
    };
    Iterator begin() const { return Iterator(bytes.data()); }
    Iterator end() const { return Iterator(bytes.data() + bytes.size()); }
};

// Loads messages up to and including the time `until`, in nanoseconds since midnight.
// Checks everything that does not depend on earlier orders: lengths, time order,
// sides and sizes.
inline constexpr std::uint64_t no_time_limit = std::numeric_limits<std::uint64_t>::max();
inline constexpr std::size_t max_itch_bytes = std::size_t{4} << 30;
ItchCapture load_itch(std::istream& in, std::uint64_t until = no_time_limit,
                      std::size_t max_bytes = max_itch_bytes);

// Writes a stock directory, then `count` messages that keep every book uncrossed.
void generate_itch(std::ostream& out, std::uint32_t count, std::uint64_t seed);
} // namespace replay
