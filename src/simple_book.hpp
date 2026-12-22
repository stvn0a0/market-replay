#pragma once

#include "book.hpp"

#include <cstddef>
#include <iterator>
#include <map>
#include <unordered_map>
#include <utility>
#include <vector>

namespace replay {
// The straightforward version: a hash map of orders and a sorted map of prices for
// each side. The tests hold OrderBook to its answers, and the benchmark compares
// their speed.
class SimpleBook {
    struct Order {
        std::uint16_t stock;
        Side side;
        std::uint32_t shares, price;
    };
    using Prices = std::map<std::uint32_t, Level>;

    std::unordered_map<std::uint64_t, Order> orders_;
    std::map<std::pair<std::uint16_t, Side>, Prices> sides_;

    static Level best(const Prices& prices, Side side) {
        if (prices.empty()) return {};
        return side == Side::buy ? prices.rbegin()->second : prices.begin()->second;
    }

    auto find(std::uint64_t order) {
        const auto found = orders_.find(order);
        if (found == orders_.end()) unknown_order();
        return found;
    }

    Level take(std::unordered_map<std::uint64_t, Order>::iterator found, std::uint32_t shares) {
        auto& order = found->second;
        if (shares > order.shares) too_many_shares();
        const auto side = order.side;
        auto& prices = sides_[{order.stock, side}];
        auto& level = prices[order.price];
        level.shares -= shares;
        order.shares -= shares;
        if (!order.shares) {
            if (!--level.orders) prices.erase(order.price);
            orders_.erase(found);
        }
        return best(prices, side);
    }

public:
    explicit SimpleBook(std::size_t most_live_orders = 0) { orders_.reserve(most_live_orders); }

    Level add(std::uint64_t order, std::uint16_t stock, Side side, std::uint32_t shares, std::uint32_t price) {
        if (!orders_.try_emplace(order, Order{stock, side, shares, price}).second) duplicate_order();
        auto& prices = sides_[{stock, side}];
        auto& level = prices[price];
        level.price = price;
        ++level.orders;
        level.shares += shares;
        return best(prices, side);
    }

    Level reduce(std::uint64_t order, std::uint32_t shares) { return take(find(order), shares); }

    Level remove(std::uint64_t order) {
        const auto found = find(order);
        return take(found, found->second.shares);
    }

    Level replace(std::uint64_t order, std::uint64_t new_order, std::uint32_t shares, std::uint32_t price) {
        const auto old = find(order)->second;
        if (orders_.contains(new_order)) duplicate_order();
        remove(order);
        return add(new_order, old.stock, old.side, shares, price);
    }

    std::vector<Level> depth(std::uint16_t stock, Side side) const {
        std::vector<Level> levels;
        if (const auto found = sides_.find({stock, side}); found != sides_.end())
            for (const auto& [price, level] : found->second) levels.push_back(level);
        if (side == Side::buy) return {levels.rbegin(), levels.rend()};
        return levels;
    }

    std::size_t live_orders() const { return orders_.size(); }
};
} // namespace replay
