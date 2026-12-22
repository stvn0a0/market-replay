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

public:
    explicit OrderTable(std::size_t most_orders)
        : places_(std::bit_ceil(std::max<std::size_t>(2 * most_orders, 2))),
          mask_(places_.size() - 1),
          shift_(64 - std::countr_zero(places_.size())) {}

    std::size_t size() const { return size_; }

    // The order's place, or the empty place where it would go.
    Order& find(std::uint64_t id) {
        auto i = home(id);
        while (places_[i].shares && places_[i].id != id) i = (i + 1) & mask_;
        return places_[i];
    }

    void insert(Order& empty_place, const Order& order) {
        empty_place = order;
        ++size_;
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
class OrderBook {
    OrderTable orders_;
    std::vector<std::vector<Level>> sides_ = std::vector<std::vector<Level>>(2 * 65'536);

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
    static std::size_t position(const std::vector<Level>& levels, std::uint32_t price, std::uint32_t side_index) {
        const auto better = std::upper_bound(
            levels.begin(), levels.end(), rank(price, side_index),
            [&](std::uint32_t wanted, const Level& level) { return wanted < rank(level.price, side_index); });
        return static_cast<std::size_t>(better - levels.begin());
    }

    Level insert(OrderTable::Order& empty_place, const OrderTable::Order& order) {
        orders_.insert(empty_place, order);
        auto& levels = sides_[order.side_index];
        const auto i = position(levels, order.price, order.side_index);
        if (i && levels[i - 1].price == order.price) {
            ++levels[i - 1].orders;
            levels[i - 1].shares += order.shares;
        } else {
            levels.insert(levels.begin() + static_cast<std::ptrdiff_t>(i), {order.price, 1, order.shares});
        }
        return levels.back();
    }

    OrderTable::Order& existing(std::uint64_t id) {
        auto& order = orders_.find(id);
        if (!order.shares) unknown_order();
        return order;
    }

    Level take(OrderTable::Order& order, std::uint32_t shares) {
        if (shares > order.shares) too_many_shares();
        auto& levels = sides_[order.side_index];
        const auto i = position(levels, order.price, order.side_index) - 1;
        levels[i].shares -= shares;
        order.shares -= shares;
        if (!order.shares) {
            if (!--levels[i].orders) levels.erase(levels.begin() + static_cast<std::ptrdiff_t>(i));
            orders_.erase(order);
        }
        return levels.empty() ? Level{} : levels.back();
    }

public:
    // The caller promises never to hold more live orders than this at once.
    explicit OrderBook(std::size_t most_live_orders) : orders_(most_live_orders) {}

    Level add(std::uint64_t id, std::uint16_t stock, Side side, std::uint32_t shares, std::uint32_t price) {
        auto& place = orders_.find(id);
        if (place.shares) duplicate_order();
        return insert(place, {id, shares, price, index(stock, side)});
    }

    Level reduce(std::uint64_t id, std::uint32_t shares) { return take(existing(id), shares); }

    Level remove(std::uint64_t id) {
        auto& order = existing(id);
        return take(order, order.shares);
    }

    Level replace(std::uint64_t id, std::uint64_t new_id, std::uint32_t shares, std::uint32_t price) {
        auto& order = existing(id);
        if (orders_.find(new_id).shares) duplicate_order();
        const auto side_index = order.side_index;
        take(order, order.shares);
        return insert(orders_.find(new_id), {new_id, shares, price, side_index}); // the gap may have moved
    }

    std::vector<Level> depth(std::uint16_t stock, Side side) const {
        const auto& levels = sides_[index(stock, side)];
        return {levels.rbegin(), levels.rend()};
    }

    std::size_t live_orders() const { return orders_.size(); }
};
} // namespace replay
