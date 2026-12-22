#include "itch.hpp"

#include "feed.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <functional>
#include <ostream>
#include <random>
#include <stdexcept>

namespace replay {
namespace {
constexpr std::uint32_t tick = 100; // one cent, in 1/10,000 dollar

struct LiveOrder {
    std::uint64_t id;
    std::uint32_t shares;
};
// Oldest order first at each price; best price first on each side.
template<class Order> using Side = std::map<std::uint32_t, std::vector<LiveOrder>, Order>;

struct Stock {
    std::uint32_t fair_price;
    Side<std::greater<>> bids;
    Side<std::less<>> asks;
    std::size_t live = 0;
};

class Writer {
    std::ostream& out_;
    std::string body_;

public:
    explicit Writer(std::ostream& out) : out_(out) {}

    Writer& start(char type, std::size_t locate, std::uint64_t ts) {
        body_.assign(1, type);
        return number(locate, 2).number(0, 2).number(ts, 6);
    }
    Writer& number(std::uint64_t value, int size) {
        for (int shift = 8 * (size - 1); shift >= 0; shift -= 8)
            body_ += static_cast<char>(value >> shift & 0xff);
        return *this;
    }
    Writer& text(std::string_view value) {
        body_ += value;
        return *this;
    }
    void finish() {
        const auto size = body_.size();
        out_.put(static_cast<char>(size >> 8)).put(static_cast<char>(size & 0xff)) << body_;
    }
};
} // namespace

// A load generator, not a market model: more adds and deletes than trades, activity
// near the best prices, a slowly drifting price and about 300 live orders per stock.
void generate_itch(std::ostream& out, std::uint32_t count, std::uint64_t seed) {
    if (!count || count > max_events) throw std::invalid_argument("event count out of range");
    std::mt19937_64 rng(seed);
    const auto below = [&](std::uint64_t n) { return static_cast<std::uint32_t>(rng() % n); };
    Writer writer(out);
    std::uint64_t ts = 34'200'000'000'000; // 09:30
    std::uint64_t last_order = 0, last_match = 0;

    std::array<Stock, 64> stocks;
    std::array<char[9], 64> names;
    writer.start('S', 0, ts).text("O").finish();
    for (std::uint32_t i = 0; i < stocks.size(); ++i) {
        stocks[i].fair_price = 500'000 + i * 10'000;
        std::snprintf(names[i], sizeof names[i], "SYM%02u   ", i);
        writer.start('R', i + 1, ts).text(names[i]).text("QN").number(100, 4).text("NCZ PNN1N")
            .number(0, 4).text("N").finish();
    }

    for (std::uint32_t event = 0; event < count; ++event) {
        if (below(10) != 0) ts += 50'000 + below(100'001);
        const auto index = below(stocks.size());
        const std::size_t locate = index + 1;
        auto& stock = stocks[index];
        stock.fair_price += (below(3) - 1) * tick; // unsigned wrap-around makes -1 work
        stock.fair_price = std::clamp(stock.fair_price, 100 * tick, 1'000'000u);
        const bool buy = below(2) == 0;

        const auto act = [&](auto& side, const auto& other, auto safe_price) {
            const auto new_shares = [&] { return below(4) ? 100 * (1 + below(10)) : 1 + below(99); };
            // A price up to 20 cents from fair value that does not cross the other side.
            const auto new_price = [&] {
                const auto distance = (1 + below(20)) * tick;
                const auto price = buy ? stock.fair_price - distance : stock.fair_price + distance;
                return other.empty() ? price : safe_price(price, other.begin()->first);
            };

            const auto roll = below(100);
            if (roll == 0) { // a trade against a hidden order; the visible book is unchanged
                writer.start('P', locate, ts).number(0, 8).text(buy ? "B" : "S").number(100, 4)
                    .text(names[index]).number(stock.fair_price, 4).number(++last_match, 8).finish();
                return;
            }
            if (side.empty() || roll < (stock.live < 300 ? 56u : 40u)) {
                const LiveOrder order{++last_order, new_shares()};
                const auto price = new_price();
                const bool named = below(20) == 0;
                writer.start(named ? 'F' : 'A', locate, ts).number(order.id, 8).text(buy ? "B" : "S")
                    .number(order.shares, 4).text(names[index]).number(price, 4)
                    .text(named ? "FIRM" : "").finish();
                side[price].push_back(order);
                ++stock.live;
                return;
            }

            const auto pick = below(100);
            const bool trade = pick < 10; // trades take the oldest order at the best price
            auto level = side.begin();
            if (!trade) std::advance(level, below(std::min<std::size_t>(side.size(), 12)));
            auto& orders = level->second;
            const auto place = orders.begin() + (trade ? 0 : below(orders.size()));
            const auto drop = [&] {
                orders.erase(place);
                if (orders.empty()) side.erase(level);
                --stock.live;
            };
            if (trade) {
                const auto shares = below(2) ? place->shares : 1 + below(place->shares);
                const bool other_price = below(10) == 0;
                writer.start(other_price ? 'C' : 'E', locate, ts).number(place->id, 8).number(shares, 4)
                    .number(++last_match, 8);
                if (other_price) writer.text("Y").number(level->first, 4);
                writer.finish();
                if (!(place->shares -= shares)) drop();
            } else if (pick < 15 && place->shares > 1) {
                const auto shares = 1 + below(place->shares - 1);
                writer.start('X', locate, ts).number(place->id, 8).number(shares, 4).finish();
                place->shares -= shares;
            } else if (pick < 30) {
                const auto old_id = place->id;
                drop();
                const LiveOrder order{++last_order, new_shares()};
                const auto price = new_price();
                writer.start('U', locate, ts).number(old_id, 8).number(order.id, 8)
                    .number(order.shares, 4).number(price, 4).finish();
                side[price].push_back(order);
                ++stock.live;
            } else {
                writer.start('D', locate, ts).number(place->id, 8).finish();
                drop();
            }
        };
        if (buy)
            act(stock.bids, stock.asks, [](auto price, auto ask) { return std::min(price, ask - tick); });
        else
            act(stock.asks, stock.bids, [](auto price, auto bid) { return std::max(price, bid + tick); });
    }
    if (!out.flush()) throw std::runtime_error("ITCH output failed");
}
} // namespace replay
