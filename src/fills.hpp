#pragma once

#include "book.hpp"
#include "itch.hpp"
#include "replay.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <limits>
#include <optional>
#include <span>
#include <vector>

namespace replay {
// Follows imagined orders of one share through a real feed. They are not in the book,
// so an order counts as filled at the first event that could only happen after it had
// traded:
//   - an execution, on its side, of an order behind it: a higher order number at the
//     same price, or any order at a worse price;
//   - an order that arrives on the other side at its price or better, unless the stock
//     is halted: orders may cross then without trading.
class FillWatch {
    struct Order {
        std::uint64_t number;
        std::uint32_t price;
        std::size_t id;
    };
    struct Orders {
        std::vector<Order> waiting;
        std::uint32_t best_price; // no waiting order has a better one
    };
    std::vector<Orders> sides_ = std::vector<Orders>(2 * 65'536);
    std::vector<bool> halted_ = std::vector<bool>(65'536);

    static std::size_t index(std::uint16_t stock, Side side) { return 2u * stock + (side == Side::sell); }

    static bool worse(std::uint32_t price, std::uint32_t than, Side side) {
        return side == Side::buy ? price < than : price > than;
    }

    // Something traded at this price. Fills the orders with a better price, and those
    // with the same price if they were ahead of this order number.
    template<class Filled>
    void trade(std::uint16_t stock, Side side, std::uint32_t price, std::uint64_t number, Filled filled) {
        auto& [waiting, best_price] = sides_[index(stock, side)];
        if (waiting.empty() || worse(best_price, price, side)) return; // nearly always
        std::erase_if(waiting, [&](const Order& order) {
            if (order.price == price ? order.number >= number : worse(order.price, price, side)) return false;
            filled(order.id);
            return true;
        });
    }

    // An order arrived on the other side. It would have traded with every imagined order
    // that is willing to pay its price, wherever that one is in line.
    template<class Filled>
    void arrive(std::uint16_t stock, Side side, std::uint32_t price, Filled filled) {
        if (halted_[stock]) return;
        trade(stock, side == Side::buy ? Side::sell : Side::buy, price, std::numeric_limits<std::uint64_t>::max(), filled);
    }

public:
    // The imagined order waits behind every order up to this number.
    void join(std::size_t id, std::uint16_t stock, Side side, std::uint32_t price, std::uint64_t number);

    // Stops following the orders on this side with a lower id than this. Only for ids that
    // rise from one join to the next.
    void forget(std::uint16_t stock, Side side, std::size_t first_kept);

    bool halted(std::uint16_t stock) const { return halted_[stock]; }

    // Calls filled(id) for every imagined order that this message fills. Needs the book
    // as it was before the message.
    template<class Book, class Filled>
    void see(const Message& m, const Book& book, Filled filled) {
        switch (m.type()) {
        case 'H':
            halted_[m.locate()] = m.trading_state() != 'T';
            break;
        case 'A':
        case 'F':
            arrive(m.locate(), m.side() == 'B' ? Side::buy : Side::sell, m.added_price(), filled);
            break;
        case 'U':
            if (const auto old = book.find(m.order())) arrive(old->stock, old->side, m.new_price(), filled);
            break;
        case 'E': // not C: a trade at another price says nothing about this line
            if (const auto order = book.find(m.order()))
                trade(order->stock, order->side, order->price, m.order(), filled);
            break;
        default:
            break;
        }
    }
};

// Three imagined orders that differ only in their place in one line: at the front, in
// the middle (behind the oldest orders that hold half of the shares) and at the back.
struct Trial {
    std::uint64_t joined{}, shares_in_line{};
    std::array<std::optional<ns>, 3> waited{}; // empty if not filled in the time given
};

// Joins the best bid and the best ask of every stock, or only of this one, once per
// second, except during halts. Stops `within` before the feed ends, so that every order has that long.
// Orders are not followed any longer than that, which keeps the work per message from growing with the feed.
std::vector<Trial> try_fills(const ItchCapture& feed, std::uint64_t from, ns within,
                             std::optional<std::uint16_t> stock = {});

struct FillOdds {
    std::uint64_t least_shares{}; // in line
    std::size_t samples{};
    std::array<std::size_t, 3> filled{}; // front, middle, back
    bool operator==(const FillOdds&) const = default;
};
std::vector<FillOdds> fill_odds(std::span<const Trial> trials, ns within);
void print_fill_odds(std::ostream& out, std::span<const FillOdds> odds);
} // namespace replay
