#include "book_replay.hpp"
#include "check.hpp"
#include "fills.hpp"
#include "itch.hpp"
#include "messages.hpp"
#include "order_book.hpp"

#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace {
using namespace replay;
constexpr std::uint64_t second = 1'000'000'000;

ItchCapture read(const std::string& bytes) {
    std::istringstream in(bytes);
    return load_itch(in);
}

// Which of the watched orders each message fills, as text: one character per message.
// Watches bid 1 at 5000 behind order 20, and ask 2 at 5100 behind order 20, stock 7.
std::string fills(const std::string& before, const std::string& after) {
    BookReplay<OrderBook> replay(100);
    FillWatch watch;
    const auto first = read(before), second_part = read(after);
    for (const auto m : first) replay.apply(m);
    watch.join(1, 7, Side::buy, 5000, 20);
    watch.join(2, 7, Side::sell, 5100, 20);
    std::string seen;
    for (const auto m : second_part) {
        std::string now;
        watch.see(m, replay.book(), [&](std::size_t id) { now += std::to_string(id); });
        seen += now.empty() ? "." : now;
        replay.apply(m);
    }
    return seen;
}

void test_what_fills_an_order() {
    using namespace messages;
    const auto book = add(7, 1, 10, 'B', 100, 5000) + add(7, 1, 20, 'B', 100, 5000) + add(7, 1, 30, 'B', 100, 5000)
                      + add(7, 1, 15, 'B', 100, 4900) + add(7, 1, 11, 'S', 100, 5100) + add(7, 1, 31, 'S', 100, 5100)
                      + add(7, 1, 12, 'S', 100, 5200) + add(8, 1, 40, 'B', 100, 4000) + add(8, 1, 41, 'S', 100, 6000);
    check(fills(book, execute(7, 2, 10, 100) + execute(7, 2, 20, 50)) == "..", "orders ahead trade first");
    check(fills(book, execute(7, 2, 30, 1) + execute(7, 2, 30, 1)) == "1.", "an order behind trades, once");
    check(fills(book, execute(7, 2, 15, 1)) == "1", "a worse bid trades");
    check(fills(book, execute(7, 2, 11, 100) + execute(7, 2, 31, 1)) == ".2", "same for the ask");
    check(fills(book, execute(7, 2, 12, 1)) == "2", "a worse ask trades");
    check(fills(book, execute(8, 2, 40, 1) + execute(8, 2, 41, 1)) == "..", "another stock");
    check(fills(book, execute_at(7, 2, 30, 1, 4990)) == ".", "a trade at another price says nothing");
    check(fills(book, cancel(7, 2, 30, 5) + remove(7, 2, 10) + remove(7, 2, 20)) == "...", "leaving is not trading");

    check(fills(book, add(7, 2, 50, 'S', 1, 5001) + add(7, 2, 51, 'S', 1, 5000)) == ".1", "an ask reaches the bid");
    check(fills(book, add(7, 2, 50, 'B', 1, 5099) + add(7, 2, 51, 'B', 1, 5100)) == ".2", "a bid reaches the ask");
    check(fills(book, replace(7, 2, 12, 52, 1, 4990)) == "1", "so does a replaced ask");
    check(fills(book, replace(7, 2, 15, 52, 1, 5200)) == "2", "or a replaced bid");
    check(fills(book, replace(7, 2, 15, 52, 1, 5050)) == ".", "a better price on the same side");
    check(fills(book, add(8, 2, 50, 'S', 1, 1)) == ".", "another stock's ask");
    check(fills(book, trading(7, 2, 'H') + add(7, 2, 50, 'S', 1, 4990) + trading(7, 3, 'Q') + add(7, 3, 51, 'S', 1, 4990)
                          + trading(7, 4, 'T') + add(7, 4, 52, 'S', 1, 4990)) == ".....1", "nothing trades during a halt");
    check(fills(book, trading(8, 2, 'H') + add(7, 2, 50, 'S', 1, 4990)) == ".1", "another stock's halt");

    // Bids at two prices: an ask at the higher one reaches only that bid.
    FillWatch watch;
    watch.join(1, 7, Side::buy, 4900, 20);
    watch.join(2, 7, Side::buy, 5000, 20);
    std::string seen;
    const auto asks = read(add(7, 2, 50, 'S', 1, 5000) + add(7, 2, 51, 'S', 1, 4900));
    for (const auto m : asks) watch.see(m, OrderBook(1), [&](std::size_t id) { seen += std::to_string(id) + ' '; });
    check(seen == "2 1 ", "the better price first");

    for (std::size_t id = 3; id < 6; ++id) watch.join(id, 7, Side::buy, 5000, 20);
    watch.forget(7, Side::buy, 5);
    watch.forget(7, Side::sell, 9);
    seen.clear();
    for (const auto m : asks) watch.see(m, OrderBook(1), [&](std::size_t id) { seen += std::to_string(id) + ' '; });
    check(seen == "5 ", "older orders on that side are no longer followed");
}

// Real orders stand in for imagined ones. Trades go to the front of the line, so by the
// time an order counts as filled, the real one with its number must be gone.
void test_against_real_orders() {
    std::ostringstream out;
    generate_itch(out, 200'000, 5);
    const auto feed = read(out.str());
    BookReplay<OrderBook> replay(feed.most_live_orders);
    FillWatch watch;
    std::size_t joined = 0, filled = 0;
    std::vector<std::uint64_t> gone;
    for (const auto m : feed) {
        gone.clear();
        watch.see(m, replay.book(), [&](std::size_t id) { gone.push_back(id); });
        replay.apply(m);
        for (const auto id : gone) {
            ++filled;
            if (replay.book().find(id)) throw std::runtime_error("filled while the real order still waits");
        }
        if (m.type() != 'A' && m.type() != 'F') continue;
        const auto order = *replay.book().find(m.order());
        if (replay.book().best(order.stock, order.side).price != order.price) continue;
        watch.join(m.order(), order.stock, order.side, order.price, m.order());
        ++joined;
    }
    if (filled < 1000) throw std::runtime_error("only " + std::to_string(filled) + " of " + std::to_string(joined));
    ++checks;
}

void test_trials() {
    using namespace messages;
    const std::uint64_t t = 100 * second;
    const auto feed = read(directory(7, t - 5, "ABC") + directory(8, t - 5, "DEF") + add(7, t - 4, 1, 'B', 300, 5000)
                           + add(7, t - 4, 2, 'B', 100, 5000) + add(7, t - 4, 3, 'S', 40, 5100)
                           + replace(7, t - 3, 2, 5, 100, 5000)
                           + add(8, t - 2, 9, 'B', 10, 100)               // no ask, so nobody joins
                           + directory(9, t - 2, "GHI") + trading(9, t - 2, 'H') // halted, so nobody joins either
                           + add(9, t - 2, 21, 'B', 10, 100) + add(9, t - 2, 22, 'S', 10, 200)
                           + execute(7, t + second / 2, 1, 100)           // only the front is ahead of order 1
                           + execute(7, t + second * 5 / 4, 5, 10)        // the middle is behind 1, ahead of 5
                           + add(7, t + second * 3 / 2, 10, 'B', 5, 5000) // behind everyone who joined so far
                           + execute(7, t + second * 5 / 2, 10, 5) + remove(8, t + 4 * second, 9));
    const auto text = [&](std::uint64_t from, std::optional<std::uint16_t> stock) {
        std::string all;
        for (const auto& trial : try_fills(feed, from, 2 * second, stock)) {
            all += std::to_string((trial.joined - t) / second) + "s " + std::to_string(trial.shares_in_line) + ":";
            for (const auto& waited : trial.waited)
                all += waited ? ' ' + std::to_string(*waited / (second / 4)) : " -"; // in quarters of a second
            all += '\n';
        }
        return all;
    };
    const std::string last = "2s 295: 2 2 -\n2s 40: - - -\n";
    const auto all = "0s 400: 2 5 -\n0s 40: - - -\n1s 300: 1 1 6\n1s 40: - - -\n" + last;
    check(text(t, {}) == all, "both sides, every second: front, middle and back");
    check(text(t, 7) == all && text(t, 8).empty(), "one stock");
    check(text(t + 2 * second, {}) == last, "from a later time");
    rejects([&] { text(t + 2 * second + 1, {}); }, "feed ends too soon");

    const auto orders = directory(7, t, "ABC") + directory(8, t, "DEF") + add(7, t, 1, 'B', 10, 5000)
                        + add(7, t, 2, 'S', 10, 5100);
    for (const auto& elsewhere : {execute(8, t + second, 1, 1), execute_at(8, t + second, 1, 1, 4990),
                                  cancel(8, t + second, 1, 1), remove(8, t + second, 1),
                                  replace(8, t + second, 1, 3, 10, 5000)})
        rejects([&] { try_fills(read(orders + elsewhere), t, second); }, "message 5: order belongs to another stock");
}

void test_odds() {
    const std::vector<Trial> trials = {{0, 1, {0, second, second + 1}}, {0, 99, {second, {}, {}}},
                                       {0, 100, {second + 1, {}, {}}}, {0, 1'999, {second, second, second}},
                                       {0, 5'000'000, {}}};
    const auto odds = fill_odds(trials, second);
    check(odds == std::vector<FillOdds>{{1, 2, {2, 1, 0}}, {100, 1, {0, 0, 0}}, {500, 1, {1, 1, 1}}, {2'000, 0, {}},
                                        {10'000, 1, {0, 0, 0}}}, "counted by the length of the line and by place");
    std::ostringstream out;
    print_fill_odds(out, odds);
    check(out.str() == "  shares in line   samples     front    middle      back\n"
                       "            1-99         2    100.0%     50.0%      0.0%\n"
                       "         100-499         1      0.0%      0.0%      0.0%\n"
                       "        500-1999         1    100.0%    100.0%    100.0%\n"
                       "       2000-9999         0         -         -         -\n"
                       "          10000+         1      0.0%      0.0%      0.0%\n", "table of odds");
}

// An order is followed up to and including the last nanosecond of its time.
void test_deadline() {
    using namespace messages;
    const std::uint64_t t = 100 * second;
    for (const std::uint64_t late : {0u, 1u}) {
        const auto deadline = t + 2 * second + late;
        const auto feed = read(directory(7, t, "ABC") + add(7, t, 1, 'B', 10, 5000) + add(7, t, 2, 'S', 10, 5100)
                               + execute(7, deadline, 1, 1) + remove(7, t + 9 * second, 2));
        const auto trials = try_fills(feed, t + 1, 2 * second - 1);
        const auto expected = late ? std::optional<ns>{} : std::optional<ns>{2 * second - 1};
        check(trials.at(0).joined == t + 1 && trials[0].waited[0] == expected, "filled at the deadline or too late");
        check(fill_odds(trials, 2 * second - 1)[0].filled[0] == 2 - late, "the odds count the deadline");
    }
}
} // namespace

int main() {
    try {
        test_what_fills_an_order();
        test_against_real_orders();
        test_trials();
        test_odds();
        test_deadline();
        std::cout << checks << " fill checks passed\n";
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
}
