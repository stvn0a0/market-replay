#pragma once

#include <cstdint>
#include <stdexcept>

// What every book provides. SimpleBook is the easy one to trust; OrderBook is fast.
//
//   Level add(order, stock, side, shares, price)
//   Level reduce(order, shares)                     execution or partial cancel
//   Level remove(order)
//   Level replace(order, new_order, shares, price)  keeps the stock and side
//   std::vector<Level> depth(stock, side) const     best price first
//   std::size_t live_orders() const
//
// Changes return the best level now on the side they touched, all zero if that side
// is empty. A change that does not fit the book throws BookError and does nothing.
// Shares must not be zero when adding or replacing.
namespace replay {
enum class Side : std::uint8_t { buy, sell };

struct Level {
    std::uint32_t price{};  // 1/10,000 dollar
    std::uint32_t orders{};
    std::uint64_t shares{};
    bool operator==(const Level&) const = default;
};

struct BookError : std::runtime_error {
    using std::runtime_error::runtime_error;
};
[[noreturn]] inline void unknown_order() { throw BookError("unknown order"); }
[[noreturn]] inline void duplicate_order() { throw BookError("order already exists"); }
[[noreturn]] inline void too_many_shares() { throw BookError("removes more shares than the order has"); }
} // namespace replay
