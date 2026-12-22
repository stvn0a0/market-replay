#pragma once

#include <cstdint>
#include <string>
#include <string_view>

// Builds ITCH messages field by field, in the order of Nasdaq's specification, so
// the tests do not share any offsets with the code they check.
namespace messages {
inline std::string big(std::uint64_t value, int size) {
    std::string bytes;
    for (int shift = 8 * (size - 1); shift >= 0; shift -= 8)
        bytes += static_cast<char>(value >> shift & 0xff);
    return bytes;
}
inline std::string padded(std::string_view stock) {
    std::string name(stock);
    name.resize(8, ' ');
    return name;
}
inline std::string frame(const std::string& body) { return big(body.size(), 2) + body; }
inline std::string start(char type, std::uint16_t locate, std::uint64_t ts) {
    return type + big(locate, 2) + big(0x7777, 2) + big(ts, 6); // type, locate, tracking, time
}

inline std::string directory(std::uint16_t locate, std::uint64_t ts, std::string_view stock) {
    return frame(start('R', locate, ts) + padded(stock) + "QN" + big(100, 4) + "NCZ PNN1N" + big(0, 4) + "N");
}
inline std::string trading(std::uint16_t locate, std::uint64_t ts, char state) {
    return frame(start('H', locate, ts) + padded("TEST") + state + " " + "LUDP");
}
inline std::string add(std::uint16_t locate, std::uint64_t ts, std::uint64_t order, char side,
                       std::uint32_t shares, std::uint32_t price, std::string_view firm = "") {
    return frame(start(firm.empty() ? 'A' : 'F', locate, ts) + big(order, 8) + side + big(shares, 4)
                 + padded("TEST") + big(price, 4) + std::string(firm));
}
inline std::string execute(std::uint16_t locate, std::uint64_t ts, std::uint64_t order, std::uint32_t shares) {
    return frame(start('E', locate, ts) + big(order, 8) + big(shares, 4) + big(0x99, 8));
}
inline std::string execute_at(std::uint16_t locate, std::uint64_t ts, std::uint64_t order,
                              std::uint32_t shares, std::uint32_t price) {
    return frame(start('C', locate, ts) + big(order, 8) + big(shares, 4) + big(0x99, 8) + 'Y' + big(price, 4));
}
inline std::string cancel(std::uint16_t locate, std::uint64_t ts, std::uint64_t order, std::uint32_t shares) {
    return frame(start('X', locate, ts) + big(order, 8) + big(shares, 4));
}
inline std::string remove(std::uint16_t locate, std::uint64_t ts, std::uint64_t order) {
    return frame(start('D', locate, ts) + big(order, 8));
}
inline std::string replace(std::uint16_t locate, std::uint64_t ts, std::uint64_t order,
                           std::uint64_t new_order, std::uint32_t shares, std::uint32_t price) {
    return frame(start('U', locate, ts) + big(order, 8) + big(new_order, 8) + big(shares, 4) + big(price, 4));
}
} // namespace messages
