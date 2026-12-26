#include "fills.hpp"

#include "book_replay.hpp"
#include "format.hpp"
#include "order_book.hpp"

#include <algorithm>
#include <ostream>
#include <stdexcept>
#include <string>

namespace replay {
namespace {
constexpr std::uint64_t second = 1'000'000'000;
constexpr std::array<std::uint64_t, 5> line_lengths = {1, 100, 500, 2'000, 10'000}; // shares, at least

// The oldest orders that hold at least half of the shares end with this one.
std::uint64_t middle(std::span<const Waiting> line, std::uint64_t shares) {
    std::uint64_t ahead = 0;
    for (const auto& waiting : line)
        if ((ahead += waiting.shares) * 2 >= shares) return waiting.order;
    return 0; // only for an empty line
}
} // namespace

void FillWatch::join(std::size_t id, std::uint16_t stock, Side side, std::uint32_t price, std::uint64_t number) {
    auto& [waiting, best_price] = sides_[index(stock, side)];
    if (waiting.empty() || worse(best_price, price, side)) best_price = price;
    waiting.push_back({number, price, id});
}

void FillWatch::forget(std::uint16_t stock, Side side, std::size_t first_kept) {
    auto& waiting = sides_[index(stock, side)].waiting;
    waiting.erase(waiting.begin(), std::find_if(waiting.begin(), waiting.end(),
                                                [&](const Order& order) { return order.id >= first_kept; }));
}

std::vector<Trial> try_fills(const ItchCapture& feed, std::uint64_t from, ns within, std::optional<std::uint16_t> stock) {
    if (feed.last_ts < within || feed.last_ts - within < from)
        throw std::runtime_error("the feed ends too soon after the start to wait that long for a fill");
    const auto last_join = feed.last_ts - within;

    std::vector<std::uint16_t> stocks;
    if (stock) stocks.push_back(*stock);
    else for (const auto& [name, number] : feed.locates) stocks.push_back(number);

    BookReplay<OrderBook> replay(feed.most_live_orders);
    const auto& book = replay.book();
    std::vector<std::uint64_t> newest(65'536); // highest order number so far, by stock
    std::vector<Trial> trials;
    FillWatch watch; // the order at place p of trial i has the id 3 * i + p
    std::size_t in_time = 0; // the first trial that can still be filled within the time
    const auto join = [&](std::uint64_t now) {
        while (in_time < trials.size() && now - trials[in_time].joined > within) ++in_time;
        for (const auto number : stocks) {
            const auto bid = book.best(number, Side::buy), ask = book.best(number, Side::sell);
            if (watch.halted(number) || !bid.shares || !ask.shares || bid.price >= ask.price) continue;
            for (const auto side : {Side::buy, Side::sell}) {
                const auto& level = side == Side::buy ? bid : ask;
                const auto line = book.line(number, side, level.price);
                const auto id = 3 * trials.size();
                watch.forget(number, side, 3 * in_time);
                watch.join(id, number, side, level.price, 0);
                watch.join(id + 1, number, side, level.price, middle(line, level.shares));
                watch.join(id + 2, number, side, level.price, newest[number]);
                trials.push_back({now, level.shares, {}});
            }
        }
    };

    auto next_join = from;
    for (const auto m : feed) {
        for (; next_join < m.ts_ns() && next_join <= last_join; next_join += second) join(next_join);
        watch.see(m, book, [&](std::size_t id) {
            auto& trial = trials[id / 3];
            const auto waited = m.ts_ns() - trial.joined;
            if (waited <= within) trial.waited[id % 3] = waited;
        });
        replay.apply(m);
        if (m.type() == 'A' || m.type() == 'F') newest[m.locate()] = std::max(newest[m.locate()], m.order());
        if (m.type() == 'U') newest[m.locate()] = std::max(newest[m.locate()], m.new_order());
    }
    return trials;
}

std::vector<FillOdds> fill_odds(std::span<const Trial> trials, ns within) {
    std::vector<FillOdds> odds;
    for (const auto least : line_lengths) odds.push_back({least, 0, {}});
    for (const auto& trial : trials) {
        const auto above = std::upper_bound(line_lengths.begin(), line_lengths.end(), trial.shares_in_line);
        auto& row = odds[static_cast<std::size_t>(above - line_lengths.begin() - 1)];
        ++row.samples;
        for (std::size_t place = 0; place < row.filled.size(); ++place)
            row.filled[place] += trial.waited[place] && *trial.waited[place] <= within;
    }
    return odds;
}

void print_fill_odds(std::ostream& out, std::span<const FillOdds> odds) {
    out << "  shares in line   samples     front    middle      back\n";
    for (std::size_t i = 0; i < odds.size(); ++i) {
        const auto& row = odds[i];
        const auto range = std::to_string(row.least_shares)
                           + (i + 1 < odds.size() ? '-' + std::to_string(odds[i + 1].least_shares - 1) : "+");
        out << format("%16s%10zu", range.c_str(), row.samples);
        for (const auto filled : row.filled)
            out << (row.samples ? format("%9.1f%%", 100.0 * static_cast<double>(filled) / static_cast<double>(row.samples))
                                : format("%10s", "-"));
        out << '\n';
    }
}
} // namespace replay
