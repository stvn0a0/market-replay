#pragma once

#include <cstdint>
#include <optional>
#include <stdexcept>

// What every book provides. SimpleBook is the easy one to trust; OrderBook is fast.
//
//   Level add(order, stock, side, shares, price)
//   Level reduce(order, stock, shares)              execution or partial cancel
//   Level remove(order, stock)
//   Level replace(order, stock, new_order, shares, price)   keeps the side
//   std::vector<Level> depth(stock, side) const     best price first
//   Level best(stock, side) const                   zero if the side is empty
//   std::optional<Resting> find(order) const
//   std::vector<Waiting> line(stock, side, price) const   oldest order first
//   Place place(order) const                        where it waits; may walk the line
//   bool first_in_line(order) const                 false if there is no such order
//   std::size_t live_orders() const
//
// Orders at one price wait in line, oldest first, and are filled in that order. Age goes
// by order number, which Nasdaq assigns when it receives an order, and not by when the
// order shows up: from 9:30 on, orders appear that were received earlier. A partial
// cancel keeps the place. A replacement gets a new number, and so a new place.
//
// Changes return the best level now on the side they touched, all zero if that side
// is empty. A change that does not fit the book, or names another stock than the order
// has, throws BookError and does nothing.
// Shares must not be zero when adding or replacing.
namespace replay {
enum class Side : std::uint8_t { buy, sell };

struct Level {
    std::uint32_t price{};  // 1/10,000 dollar
    std::uint32_t orders{};
    std::uint64_t shares{};
    bool operator==(const Level&) const = default;
};

struct Resting {
    std::uint16_t stock{};
    Side side{};
    std::uint32_t price{}, shares{};
    bool operator==(const Resting&) const = default;
};

struct Waiting {
    std::uint64_t order{};
    std::uint32_t shares{};
    bool operator==(const Waiting&) const = default;
};

struct Place {
    std::uint16_t stock{};
    Side side{};
    std::uint32_t price{}, shares{};
    std::uint32_t orders_ahead{};
    std::uint64_t shares_ahead{};
    bool operator==(const Place&) const = default;
};

struct BookError : std::runtime_error {
    using std::runtime_error::runtime_error;
};
[[noreturn]] inline void unknown_order() { throw BookError("unknown order"); }
[[noreturn]] inline void wrong_stock() { throw BookError("order belongs to another stock"); }
[[noreturn]] inline void duplicate_order() { throw BookError("order already exists"); }
[[noreturn]] inline void too_many_shares() { throw BookError("removes more shares than the order has"); }
} // namespace replay
