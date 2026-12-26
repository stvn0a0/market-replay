#pragma once

#include "book.hpp"

#include <cstddef>
#include <map>
#include <unordered_map>
#include <utility>
#include <vector>

namespace replay {
// The straightforward version: a hash map of orders and, for each side, a sorted map
// of prices, each with a sorted map of the orders waiting there. The tests hold
// OrderBook to its answers, and the benchmark compares their speed.
class SimpleBook {
    using Line = std::map<std::uint64_t, std::uint32_t>; // order number to shares
    struct Price {
        Level level;
        Line line;
    };
    using Prices = std::map<std::uint32_t, Price>;
    struct Order {
        std::uint16_t stock;
        Side side;
        std::uint32_t price;
    };
    using Orders = std::unordered_map<std::uint64_t, Order>;

    Orders orders_;
    std::map<std::pair<std::uint16_t, Side>, Prices> sides_;

    static Level best(const Prices& prices, Side side) {
        if (prices.empty()) return {};
        return side == Side::buy ? prices.rbegin()->second.level : prices.begin()->second.level;
    }

    auto existing(std::uint64_t order, std::uint16_t stock) {
        const auto found = orders_.find(order);
        if (found == orders_.end()) unknown_order();
        if (found->second.stock != stock) wrong_stock();
        return found;
    }

    const Line* find_line(std::uint16_t stock, Side side, std::uint32_t price) const {
        const auto prices = sides_.find({stock, side});
        if (prices == sides_.end()) return nullptr;
        const auto found = prices->second.find(price);
        return found == prices->second.end() ? nullptr : &found->second.line;
    }

    Level take(Orders::iterator found, std::uint32_t shares) {
        const auto [id, order] = *found;
        auto& prices = sides_[{order.stock, order.side}];
        auto& [level, line] = prices[order.price];
        const auto waiting = line.find(id);
        if (shares > waiting->second) too_many_shares();
        level.shares -= shares;
        waiting->second -= shares;
        if (!waiting->second) {
            line.erase(waiting);
            if (!--level.orders) prices.erase(order.price);
            orders_.erase(found);
        }
        return best(prices, order.side);
    }

public:
    explicit SimpleBook(std::size_t most_live_orders = 0) { orders_.reserve(most_live_orders); }

    Level add(std::uint64_t order, std::uint16_t stock, Side side, std::uint32_t shares, std::uint32_t price) {
        if (!orders_.try_emplace(order, Order{stock, side, price}).second) duplicate_order();
        auto& prices = sides_[{stock, side}];
        auto& [level, line] = prices[price];
        line.emplace(order, shares);
        level.price = price;
        ++level.orders;
        level.shares += shares;
        return best(prices, side);
    }

    Level reduce(std::uint64_t order, std::uint16_t stock, std::uint32_t shares) {
        return take(existing(order, stock), shares);
    }

    Level remove(std::uint64_t order, std::uint16_t stock) {
        const auto found = existing(order, stock);
        return take(found, find_line(stock, found->second.side, found->second.price)->at(order));
    }

    Level replace(std::uint64_t order, std::uint16_t stock, std::uint64_t new_order, std::uint32_t shares,
                  std::uint32_t price) {
        const auto side = existing(order, stock)->second.side;
        if (orders_.contains(new_order)) duplicate_order();
        remove(order, stock);
        return add(new_order, stock, side, shares, price);
    }

    std::vector<Level> depth(std::uint16_t stock, Side side) const {
        std::vector<Level> levels;
        if (const auto found = sides_.find({stock, side}); found != sides_.end())
            for (const auto& [price, there] : found->second) levels.push_back(there.level);
        if (side == Side::buy) return {levels.rbegin(), levels.rend()};
        return levels;
    }

    Level best(std::uint16_t stock, Side side) const {
        const auto found = sides_.find({stock, side});
        return found == sides_.end() ? Level{} : best(found->second, side);
    }

    std::optional<Resting> find(std::uint64_t id) const {
        const auto found = orders_.find(id);
        if (found == orders_.end()) return {};
        const auto& [stock, side, price] = found->second;
        return Resting{stock, side, price, find_line(stock, side, price)->at(id)};
    }

    std::vector<Waiting> line(std::uint16_t stock, Side side, std::uint32_t price) const {
        std::vector<Waiting> line;
        if (const auto* found = find_line(stock, side, price))
            for (const auto& [order, shares] : *found) line.push_back({order, shares});
        return line;
    }

    Place place(std::uint64_t id) const {
        const auto found = orders_.find(id);
        if (found == orders_.end()) unknown_order();
        const auto& order = found->second;
        Place place{order.stock, order.side, order.price, 0, 0, 0};
        for (const auto& [number, shares] : *find_line(order.stock, order.side, order.price)) {
            place.shares = shares;
            if (number == id) break;
            ++place.orders_ahead;
            place.shares_ahead += shares;
        }
        return place;
    }

    bool first_in_line(std::uint64_t id) const {
        const auto found = orders_.find(id);
        if (found == orders_.end()) return false;
        const auto& order = found->second;
        return find_line(order.stock, order.side, order.price)->begin()->first == id;
    }

    std::size_t live_orders() const { return orders_.size(); }
};
} // namespace replay
