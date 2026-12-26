#pragma once

#include "book.hpp"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <vector>

namespace replay {
// Live orders by order number, in one flat array: open addressing with linear
// probing. Its size is fixed when it is built, at least twice the most orders it will
// ever hold, so lookups stay short and there is no pause to grow in mid-replay.
class OrderTable {
public:
    struct Order {
        std::uint64_t id;
        std::uint32_t shares; // zero marks an empty place
        std::uint32_t price;
        std::uint32_t side_index;
        // Whether the numbers rose all the way from the first order at this price to this
        // one when it was added. Removing orders cannot make that untrue.
        bool in_order;
        // The orders before and after it at this price, in the order they were added. By
        // number, because orders move within the table. The ends are in OrderBook::Line.
        std::uint64_t previous, next;
    };

private:
    std::vector<Order> places_;
    std::size_t mask_;
    int shift_;
    std::size_t size_ = 0;

    // Order numbers are nearly consecutive. Multiplying by 2^64 / golden ratio and
    // keeping the top bits spreads them over the table.
    std::size_t home(std::uint64_t id) const {
        return static_cast<std::size_t>(id * 0x9e3779b97f4a7c15ULL >> shift_);
    }

    std::size_t search(std::uint64_t id) const {
        auto i = home(id);
        while (places_[i].shares && places_[i].id != id) i = (i + 1) & mask_;
        return i;
    }

public:
    explicit OrderTable(std::size_t most_orders)
        : places_(std::bit_ceil(std::max<std::size_t>(2 * most_orders, 2))),
          mask_(places_.size() - 1),
          shift_(64 - std::countr_zero(places_.size())) {}

    std::size_t size() const { return size_; }

    // The order's place, or the empty place where it would go.
    Order& find(std::uint64_t id) { return places_[search(id)]; }
    const Order& find(std::uint64_t id) const { return places_[search(id)]; }

    Order& insert(Order& empty_place, const Order& order) {
        ++size_;
        return empty_place = order;
    }

    // Closes the gap by moving later orders back, so that no search stops too early.
    // Markers for deleted orders would pile up: almost every order gets deleted.
    void erase(Order& order) {
        auto gap = static_cast<std::size_t>(&order - places_.data());
        for (auto i = (gap + 1) & mask_; places_[i].shares; i = (i + 1) & mask_) {
            // An order may move back to the gap only if its search starts at or before it.
            if (((i - home(places_[i].id)) & mask_) < ((i - gap) & mask_)) continue;
            places_[gap] = places_[i];
            gap = i;
        }
        places_[gap].shares = 0;
        --size_;
    }
};

// The fast version. Each side of each stock is one sorted array of price levels with
// the best price last: most changes happen near the best price, so inserting and
// removing levels moves little.
//
// The orders at a price form a linked list in the order they were added, so adding and
// removing one takes the same few steps however many there are. A place in line goes by
// order number and is worked out when somebody asks for it. Keeping the lists sorted
// instead slowed down every message, because just after 9:30 over a million orders
// belong somewhere in the middle.
class OrderBook {
    struct Line : Level {
        std::uint64_t first, last; // order numbers
    };
    using Lines = std::vector<Line>;

    OrderTable orders_;
    std::vector<Lines> sides_ = std::vector<Lines>(2 * 65'536);

    static std::uint32_t index(std::uint16_t stock, Side side) {
        return 2u * stock + (side == Side::sell);
    }
    // Flipping every bit of a sell price reverses its order, so that a higher rank
    // is a better price on both sides.
    static std::uint32_t rank(std::uint32_t price, std::uint32_t side_index) {
        return side_index & 1 ? ~price : price;
    }

    // One past the last level that is no better than this price. A scan from the best
    // price is as fast in a quiet market, but loses once orders arrive far from it.
    static std::size_t position(const Lines& lines, std::uint32_t price, std::uint32_t side_index) {
        const auto better = std::upper_bound(
            lines.begin(), lines.end(), rank(price, side_index),
            [&](std::uint32_t wanted, const Level& level) { return wanted < rank(level.price, side_index); });
        return static_cast<std::size_t>(better - lines.begin());
    }

    // Links an order that was just put in the table to the others at its price.
    Level join(OrderTable::Order& order) {
        auto& lines = sides_[order.side_index];
        const auto i = position(lines, order.price, order.side_index);
        if (i && lines[i - 1].price == order.price) {
            auto& line = lines[i - 1];
            ++line.orders;
            line.shares += order.shares;
            auto& last = orders_.find(line.last);
            last.next = order.id;
            order.previous = line.last;
            order.in_order = last.in_order && last.id < order.id;
            line.last = order.id;
        } else {
            lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(i),
                         {{order.price, 1, order.shares}, order.id, order.id});
        }
        return lines.back();
    }

    OrderTable::Order& existing(std::uint64_t id, std::uint16_t stock) {
        auto& order = orders_.find(id);
        if (!order.shares) unknown_order();
        if (order.side_index / 2 != stock) wrong_stock();
        return order;
    }

    Level take(OrderTable::Order& order, std::uint32_t shares) {
        if (shares > order.shares) too_many_shares();
        auto& lines = sides_[order.side_index];
        const auto i = position(lines, order.price, order.side_index) - 1;
        lines[i].shares -= shares;
        if (shares < order.shares) {
            order.shares -= shares;
        } else {
            if (--lines[i].orders) leave(lines[i], order);
            else lines.erase(lines.begin() + static_cast<std::ptrdiff_t>(i));
            orders_.erase(order);
        }
        return lines.empty() ? Level{} : lines.back();
    }

    // Joins the neighbours of an order. It must still be in the table with its shares:
    // an empty place there could end the search for a neighbour too early.
    void leave(Line& line, const OrderTable::Order& order) {
        if (line.first == order.id) line.first = order.next;
        else orders_.find(order.previous).next = order.next;
        if (line.last == order.id) line.last = order.previous;
        else orders_.find(order.next).previous = order.previous;
    }

    const Line* find_line(std::uint32_t price, std::uint32_t side_index) const {
        const auto& lines = sides_[side_index];
        const auto i = position(lines, price, side_index);
        return i && lines[i - 1].price == price ? &lines[i - 1] : nullptr;
    }

    // Calls see(order) for the orders at one price until it returns false. True if it never did.
    template<class See>
    bool visit(const Line& line, See see) const {
        auto id = line.first;
        for (auto left = line.orders; left; --left) {
            const auto& order = orders_.find(id);
            if (!see(order)) return false;
            id = order.next;
        }
        return true;
    }

public:
    // The caller promises never to hold more live orders than this at once.
    explicit OrderBook(std::size_t most_live_orders) : orders_(most_live_orders) {}

    Level add(std::uint64_t id, std::uint16_t stock, Side side, std::uint32_t shares, std::uint32_t price) {
        auto& place = orders_.find(id);
        if (place.shares) duplicate_order();
        return join(orders_.insert(place, {id, shares, price, index(stock, side), true, 0, 0}));
    }

    Level reduce(std::uint64_t id, std::uint16_t stock, std::uint32_t shares) {
        return take(existing(id, stock), shares);
    }

    Level remove(std::uint64_t id, std::uint16_t stock) {
        auto& order = existing(id, stock);
        return take(order, order.shares);
    }

    Level replace(std::uint64_t id, std::uint16_t stock, std::uint64_t new_id, std::uint32_t shares,
                  std::uint32_t price) {
        auto& order = existing(id, stock);
        if (orders_.find(new_id).shares) duplicate_order();
        const auto side_index = order.side_index;
        take(order, order.shares);
        auto& place = orders_.find(new_id); // searched again, because the gap may have moved
        return join(orders_.insert(place, {new_id, shares, price, side_index, true, 0, 0}));
    }

    std::vector<Level> depth(std::uint16_t stock, Side side) const {
        const auto& lines = sides_[index(stock, side)];
        return {lines.rbegin(), lines.rend()};
    }

    Level best(std::uint16_t stock, Side side) const {
        const auto& lines = sides_[index(stock, side)];
        if (lines.empty()) return {};
        return lines.back();
    }

    std::optional<Resting> find(std::uint64_t id) const {
        const auto& order = orders_.find(id);
        if (!order.shares) return {};
        return Resting{static_cast<std::uint16_t>(order.side_index / 2),
                       order.side_index & 1 ? Side::sell : Side::buy, order.price, order.shares};
    }

    std::vector<Waiting> line(std::uint16_t stock, Side side, std::uint32_t price) const {
        std::vector<Waiting> line;
        if (const auto* found = find_line(price, index(stock, side)))
            visit(*found, [&](const auto& order) { line.push_back({order.id, order.shares}); return true; });
        std::sort(line.begin(), line.end(), [](const auto& a, const auto& b) { return a.order < b.order; });
        return line;
    }

    Place place(std::uint64_t id) const {
        const auto order = find(id);
        if (!order) unknown_order();
        Place place{order->stock, order->side, order->price, order->shares, 0, 0};
        visit(*find_line(order->price, index(order->stock, order->side)), [&](const auto& other) {
            if (other.id < id) {
                ++place.orders_ahead;
                place.shares_ahead += other.shares;
            }
            return true;
        });
        return place;
    }

    bool first_in_line(std::uint64_t id) const {
        const auto& order = orders_.find(id);
        if (!order.shares) return false;
        const auto& line = *find_line(order.price, order.side_index);
        if (orders_.find(line.last).in_order) return line.first == id;
        return visit(line, [&](const auto& other) { return other.id >= id; });
    }

    std::size_t live_orders() const { return orders_.size(); }
};
} // namespace replay
