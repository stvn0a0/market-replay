#include "book_replay.hpp"
#include "book_text.hpp"
#include "check.hpp"
#include "itch.hpp"
#include "messages.hpp"
#include "order_book.hpp"
#include "simple_book.hpp"

#include <iostream>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace replay;

ItchCapture read(const std::string& bytes, std::uint64_t until = no_time_limit,
                 std::size_t max_bytes = max_itch_bytes) {
    std::istringstream in(bytes);
    return load_itch(in, until, max_bytes);
}

std::vector<Message> list(const ItchCapture& capture) {
    std::vector<Message> all;
    for (const auto message : capture) all.push_back(message);
    return all;
}

void test_decoding() {
    // Every byte of every field differs, so a wrong offset or size cannot pass.
    constexpr std::uint64_t ts = 0x010203040506, order = 0x1112131415161718, next = 0x2122232425262728;
    const auto capture = read(messages::directory(0x0a0b, ts, "NVDA")
                              + messages::add(0x0a0b, ts, order, 'B', 0x31323334, 0x41424344)
                              + messages::add(0x0a0b, ts, order, 'S', 0x31323334, 0x41424344, "FIRM")
                              + messages::execute(0x0a0b, ts, order, 0x51525354)
                              + messages::execute_at(0x0a0b, ts, order, 0x51525354, 0x41424344)
                              + messages::cancel(0x0a0b, ts, order, 0x51525354)
                              + messages::remove(0x0a0b, ts, order)
                              + messages::replace(0x0a0b, ts, order, next, 0x61626364, 0x71727374)
                              + messages::trading(0x0a0b, ts, 'P'));
    const auto all = list(capture);
    check(capture.messages == 9 && all.size() == 9, "message count");
    std::string types;
    for (const auto& m : all) {
        types += m.type();
        check(m.locate() == 0x0a0b && m.ts_ns() == ts, "common fields");
        if (m.type() != 'R' && m.type() != 'H') check(m.order() == order, "order reference");
    }
    check(types == "RAFECXDUH", "types in file order");
    check(all[0].directory_stock() == "NVDA    ", "directory stock");
    check(all[1].side() == 'B' && all[2].side() == 'S', "side");
    for (int i : {1, 2}) {
        const auto& m = all[static_cast<std::size_t>(i)];
        check(m.added_shares() == 0x31323334 && m.added_price() == 0x41424344, "added order");
    }
    for (int i : {3, 4, 5})
        check(all[static_cast<std::size_t>(i)].removed_shares() == 0x51525354, "removed shares");
    check(all[7].new_order() == next && all[7].new_shares() == 0x61626364
              && all[7].new_price() == 0x71727374, "replacement");
    check(all[8].trading_state() == 'P', "trading state");
    check(capture.locates.size() == 1 && capture.locates.at("NVDA") == 0x0a0b, "stock name, trimmed");
}

void test_loading() {
    using namespace messages;
    const auto a = add(1, 100, 1, 'B', 10, 500), b = add(1, 200, 2, 'S', 10, 600);
    const auto c = remove(1, 300, 1), d = add(1, 300, 3, 'B', 10, 500);

    const auto all = read(a + b + c + d);
    check(all.messages == 4 && all.first_ts == 100 && all.last_ts == 300, "summary");
    check(all.most_live_orders == 2, "adds minus deletes, at its highest");

    // Trades, imbalances and types invented later are kept but only need a header.
    const auto unknown = frame(start('~', 0, 150) + "anything");
    check(read(a + unknown + b).messages == 3, "unknown type");

    check(read(a + b + c, 200).messages == 2, "time limit includes its own nanosecond");
    check(read(a + b + c, 199).messages == 1, "time limit excludes later messages");
    const std::string end_marker(2, '\0');
    check(read(a + end_marker).messages == 1, "end-of-session marker");
    rejects([&] { read(a + end_marker + b); }, "after the end-of-session marker");

    // What a partly downloaded file looks like.
    for (std::size_t size = 1; size < b.size(); ++size)
        rejects([&] { read(a + b.substr(0, size)); }, "message 2: cut off after 00:00:00; use --until");
    const auto late = add(1, 34'205'000'000'000, 1, 'B', 10, 500);
    rejects([&] { read(late + "x"); }, "message 2: cut off after 09:30:05; use --until");
    check(read(a + b + c.substr(0, 5), 150).messages == 1, "a time limit before the cut");

    rejects([&] { read(""); }, "no messages");
    rejects([&] { read(b, 100); }, "no messages");
    // Likely mistakes: Nasdaq's files come compressed, and `run` takes CSV.
    rejects([&] { read("\x1f\x8b\x08" + std::string(9000, 'x')); }, "compressed; unpack it first");
    rejects([&] { read("seq,ts_ns,symbol\n1,0,1\n"); }, "not an ITCH 5.0 feed");
    rejects([&] { read(b + a); }, "message 2: timestamp moved backwards");
    rejects([&] { read(add(1, 1, 1, 'X', 10, 500)); }, "message 1: side must be B or S");
    rejects([&] { read(add(1, 1, 1, 'B', 0, 500)); }, "message 1: order has no shares");
    rejects([&] { read(a + replace(1, 200, 1, 2, 0, 500)); }, "message 2: order has no shares");
    for (const auto& nothing : {execute(1, 200, 1, 0), execute_at(1, 200, 1, 0, 500), cancel(1, 200, 1, 0)})
        rejects([&] { read(a + nothing); }, "message 2: removes no shares");
    rejects([&] { read(frame(start('S', 0, 1).substr(0, 10))); }, "message 1: wrong length");
    for (const auto& whole : {directory(1, 1, "X"), a, add(1, 1, 1, 'B', 1, 1, "FIRM"), execute(1, 1, 1, 1),
                              execute_at(1, 1, 1, 1, 1), cancel(1, 1, 1, 1), c, replace(1, 1, 1, 2, 1, 1)}) {
        const auto body = whole.substr(2);
        rejects([&] { read(frame(body.substr(0, body.size() - 1))); }, "wrong length for type");
        rejects([&] { read(frame(body + 'x')); }, "wrong length for type");
    }
    rejects([&] { read(a + b, no_time_limit, a.size() + 5); }, "use --until");
    check(read(a + b, 100, a.size() + b.size()).messages == 1, "exactly the size limit");

    // Messages that straddle the loader's read blocks.
    std::string large;
    for (std::uint64_t i = 1; i <= 100'000; ++i) large += add(1, i, i, 'B', 10, 500);
    std::uint64_t expected = 0;
    for (const auto m : read(large)) expected += m.order() == expected + 1;
    check(expected == 100'000, "messages across blocks");
}

void test_generator() {
    const auto make = [](std::uint32_t count, std::uint64_t seed) {
        std::ostringstream out;
        generate_itch(out, count, seed);
        return out.str();
    };
    const auto bytes = make(20'000, 42);
    check(bytes == make(20'000, 42), "same seed, same feed");
    check(bytes != make(20'000, 43), "other seed, other feed");
    const auto capture = read(bytes);
    check(capture.messages == 20'000 + 65, "session start, 64 stocks, then the count");
    check(capture.locates.size() == 64, "stock directory");
    std::string seen;
    for (const auto m : capture)
        if (seen.find(m.type()) == std::string::npos) seen += m.type();
    for (const char type : std::string("SRAFECXDUP"))
        check(seen.find(type) != std::string::npos, "every message type appears");
    rejects([&] { make(0, 1); }, "count");
    rejects([&] { make(5'000'001, 1); }, "count");
}

template<class Book>
BookReplay<Book> play(const std::string& bytes) {
    const auto capture = read(bytes);
    BookReplay<Book> replay(capture.most_live_orders);
    for (const auto message : capture) replay.apply(message);
    return replay;
}

using Levels = std::vector<Level>;

// The expected books are written out, not computed. Levels are {price, orders, shares},
// best first.
template<class Book>
void test_scenario() {
    using namespace messages;
    std::string feed = directory(7, 1, "NVDA") + add(7, 1, 1, 'B', 100, 5000) + add(7, 1, 2, 'B', 200, 5000)
                       + add(7, 1, 3, 'B', 50, 4900) + add(7, 1, 4, 'S', 300, 5100)
                       + add(7, 1, 5, 'S', 10, 5200, "FIRM") + add(8, 1, 6, 'B', 1, 5000);
    const auto expect = [&](std::uint16_t stock, const Levels& bids, const Levels& asks, const char* what) {
        const auto replay = play<Book>(feed);
        check(replay.book().depth(stock, Side::buy) == bids, what);
        check(replay.book().depth(stock, Side::sell) == asks, what);
    };
    const Levels asks = {{5100, 1, 300}, {5200, 1, 10}};
    expect(7, {{5000, 2, 300}, {4900, 1, 50}}, asks, "adds join their price level");
    expect(8, {{5000, 1, 1}}, {}, "stocks have separate books");
    expect(9, {}, {}, "a stock without orders is empty");

    feed += execute(7, 2, 1, 40);
    expect(7, {{5000, 2, 260}, {4900, 1, 50}}, asks, "partial execution");
    feed += execute_at(7, 3, 1, 60, 4999);
    expect(7, {{5000, 1, 200}, {4900, 1, 50}}, asks, "full execution at another price");
    feed += cancel(7, 4, 4, 100);
    expect(7, {{5000, 1, 200}, {4900, 1, 50}}, {{5100, 1, 200}, {5200, 1, 10}}, "partial cancel");
    feed += replace(7, 5, 2, 9, 75, 5050);
    expect(7, {{5050, 1, 75}, {4900, 1, 50}}, {{5100, 1, 200}, {5200, 1, 10}}, "replace moves the order");
    feed += replace(7, 5, 4, 10, 20, 5200);
    expect(7, {{5050, 1, 75}, {4900, 1, 50}}, {{5200, 2, 30}}, "replace keeps the side");
    feed += remove(7, 6, 3) + frame(start('P', 7, 6) + std::string(33, 'x'));
    expect(7, {{5050, 1, 75}}, {{5200, 2, 30}}, "delete, then a trade that is not in the book");
    feed += remove(7, 7, 9) + cancel(7, 7, 5, 10);
    expect(7, {}, {{5200, 1, 20}}, "canceling every share removes the order");

    const auto stats = play<Book>(feed).finish();
    check(stats.messages == 16 && stats.adds == 6 && stats.executions == 2 && stats.cancels == 2
              && stats.deletes == 2 && stats.replaces == 2, "counts by type");
    check(stats.executed_shares == 100, "executed shares");
    check(stats.live_orders == 2 && stats.peak_live_orders == 6, "live orders");
}

// The expected lines are written out, not computed. Lines are {order, shares}, oldest first.
template<class Book>
void test_line() {
    using namespace messages;
    using Line = std::vector<Waiting>;
    std::string feed = add(7, 1, 1, 'B', 100, 5000) + add(7, 1, 2, 'B', 200, 5000) + add(7, 1, 3, 'B', 50, 5000)
                       + add(7, 1, 4, 'B', 10, 4900) + add(7, 1, 5, 'S', 20, 5000 + 1) + add(8, 1, 6, 'B', 30, 5000);
    const auto line = [&](std::uint32_t price) { return play<Book>(feed).book().line(7, Side::buy, price); };
    check(line(5000) == Line{{1, 100}, {2, 200}, {3, 50}}, "new orders join the back");
    check(line(4900) == Line{{4, 10}} && line(4800).empty(), "each price has its own line");
    check(play<Book>(feed).book().line(7, Side::sell, 5000).empty(), "each side has its own lines");
    check(play<Book>(feed).book().place(3) == Place{7, Side::buy, 5000, 50, 2, 300}, "place in line");
    check(play<Book>(feed).book().place(5) == Place{7, Side::sell, 5001, 20, 0, 0}, "first in line");

    feed += execute(7, 2, 1, 40) + cancel(7, 2, 2, 50);
    check(line(5000) == Line{{1, 60}, {2, 150}, {3, 50}}, "losing some shares keeps the place");
    check(play<Book>(feed).book().place(3).shares_ahead == 210, "shares ahead shrink");
    feed += replace(7, 3, 1, 9, 60, 5000);
    check(line(5000) == Line{{2, 150}, {3, 50}, {9, 60}}, "a replacement goes to the back");
    feed += remove(7, 4, 3);
    check(line(5000) == Line{{2, 150}, {9, 60}}, "leaving from the middle");
    feed += replace(7, 5, 9, 10, 5, 4900);
    check(line(5000) == Line{{2, 150}} && line(4900) == Line{{4, 10}, {10, 5}}, "moving to another price");
    feed += execute(7, 6, 2, 150);
    check(line(5000).empty(), "leaving from the front, line now empty");
    feed += add(7, 7, 2, 'B', 1, 5000) + add(7, 7, 11, 'B', 2, 5000) + remove(7, 7, 11) + add(7, 7, 12, 'B', 3, 5000);
    check(line(5000) == Line{{2, 1}, {12, 3}}, "leaving from the back, then a new order");

    const auto replay = play<Book>(feed);
    check(replay.book().first_in_line(2) && !replay.book().first_in_line(12), "first in line or not");
    check(!replay.book().first_in_line(999), "no such order");
    rejects([&] { replay.book().place(999); }, "unknown order");
    check(!replay.book().find(999), "no order to find");
}

// Orders can appear after younger ones, but their number still says who came first.
template<class Book>
void test_late_arrivals() {
    using namespace messages;
    using Line = std::vector<Waiting>;
    const auto feed = add(7, 1, 20, 'S', 1, 5000) + add(7, 1, 30, 'S', 2, 5000) + add(7, 1, 10, 'S', 3, 5000)
                      + add(7, 1, 25, 'S', 4, 5000);
    const auto replay = play<Book>(feed);
    check(replay.book().line(7, Side::sell, 5000) == Line{{10, 3}, {20, 1}, {25, 4}, {30, 2}}, "in line by number");
    check(replay.book().place(25) == Place{7, Side::sell, 5000, 4, 2, 4}, "late order in the middle");
    check(replay.book().first_in_line(10) && !replay.book().first_in_line(20), "late order at the front");
}

template<class Book>
void test_executions_first_in_line() {
    using namespace messages;
    const auto orders = add(7, 1, 1, 'B', 100, 5000) + add(7, 1, 2, 'B', 100, 5000);
    const auto count = [](const std::string& feed) { return play<Book>(feed).finish().executions_first_in_line; };
    check(count(orders + execute(7, 2, 1, 10) + execute(7, 2, 1, 90) + execute(7, 2, 2, 5)) == 3, "in order");
    const auto elsewhere = play<Book>(orders + execute_at(7, 2, 1, 5, 4990) + execute(7, 2, 1, 5)).finish();
    check(elsewhere.executions == 2 && elsewhere.executions_at_another_price == 1
          && elsewhere.executions_first_in_line == 1, "trades at another price are not from this line");
    check(count(orders + execute(7, 2, 2, 10) + execute(7, 2, 1, 10)) == 1, "one out of order");
    std::ostringstream out;
    generate_itch(out, 50'000, 3);
    const auto stats = play<Book>(out.str()).finish();
    check(stats.executions_first_in_line > 1000
          && stats.executions_first_in_line + stats.executions_at_another_price == stats.executions, "generated trades");
}

template<class Book>
void test_impossible_messages() {
    using namespace messages;
    const auto a = add(1, 1, 1, 'B', 100, 5000), b = add(1, 1, 2, 'B', 100, 5000);
    for (const auto& unknown : {execute(1, 1, 3, 1), execute_at(1, 1, 3, 1, 1), cancel(1, 1, 3, 1),
                                remove(1, 1, 3), replace(1, 1, 3, 4, 1, 1)})
        rejects([&] { play<Book>(a + unknown); }, "message 2: unknown order");
    for (const auto& elsewhere : {execute(2, 1, 1, 1), execute_at(2, 1, 1, 1, 1), cancel(2, 1, 1, 1),
                                  remove(2, 1, 1), replace(2, 1, 1, 4, 1, 1)})
        rejects([&] { play<Book>(a + elsewhere); }, "message 2: order belongs to another stock");
    rejects([&] { play<Book>(a + b + a); }, "message 3: order already exists");
    rejects([&] { play<Book>(a + b + replace(1, 1, 1, 2, 1, 1)); }, "message 3: order already exists");
    rejects([&] { play<Book>(a + replace(1, 1, 1, 1, 1, 1)); }, "message 2: order already exists");
    rejects([&] { play<Book>(a + execute(1, 1, 1, 101)); }, "message 2: removes more shares");
    rejects([&] { play<Book>(a + cancel(1, 1, 1, 60) + cancel(1, 1, 1, 41)); }, "message 3: removes more shares");
    rejects([&] { play<Book>(a + execute(1, 1, 1, 100) + remove(1, 1, 1)); }, "message 3: unknown order");
    rejects([&] { play<Book>(a + replace(1, 1, 1, 2, 5, 5) + remove(1, 1, 1)); }, "message 3: unknown order");
    // An order number can be used again once its order is gone.
    check(play<Book>(a + remove(1, 1, 1) + a).book().live_orders() == 1, "reused order number");
}

template<class Book>
void test_checksum() {
    using namespace messages;
    const auto a = add(1, 1, 1, 'B', 100, 5000), b = add(1, 1, 2, 'B', 100, 4000);
    const auto sum = [](const std::string& feed) { return play<Book>(feed).finish().checksum; };
    check(sum(a + b) == sum(a + b), "repeatable");
    check(sum(a + b) != sum(a + add(1, 1, 2, 'B', 101, 4000)), "covers levels below the best");
    check(sum(a + b) != sum(b + a), "covers the best level along the way");
    check(sum(a) != sum(add(1, 1, 1, 'S', 100, 5000)), "covers the side");
    check(sum(a) != sum(add(2, 1, 1, 'B', 100, 5000)), "covers the stock");
}

// Any uncrossed book is fine, but a crossed one would mean the generator is wrong.
void test_generated_books() {
    std::ostringstream out;
    generate_itch(out, 100'000, 42);
    const auto replay = play<SimpleBook>(out.str());
    std::size_t levels = 0;
    for (std::uint16_t stock = 1; stock <= 64; ++stock) {
        const auto bids = replay.book().depth(stock, Side::buy), asks = replay.book().depth(stock, Side::sell);
        if (bids.empty() || asks.empty() || bids[0].price >= asks[0].price)
            throw std::runtime_error("generated book is empty or crossed");
        levels += bids.size() + asks.size();
    }
    check(levels > 64 * 10, "generated books have depth");
}

template<class A, class B>
void same_book(const A& a, const B& b, std::uint16_t stock, bool all_places) {
    for (const auto side : {Side::buy, Side::sell}) {
        const auto levels = a.depth(stock, side);
        if (levels != b.depth(stock, side)) throw std::runtime_error("books differ in depth");
        const auto best = levels.empty() ? Level{} : levels.front();
        if (a.best(stock, side) != best || b.best(stock, side) != best) throw std::runtime_error("wrong best level");
        for (const auto& level : levels) {
            const auto line = a.line(stock, side, level.price);
            if (line != b.line(stock, side, level.price)) throw std::runtime_error("books differ in line");
            Place expected{stock, side, level.price, 0, 0, 0};
            for (const auto& waiting : line) {
                expected.shares = waiting.shares;
                const Resting resting{stock, side, level.price, waiting.shares};
                if (a.find(waiting.order) != resting || b.find(waiting.order) != resting)
                    throw std::runtime_error("an order in line cannot be found");
                if (all_places && (a.place(waiting.order) != expected || b.place(waiting.order) != expected))
                    throw std::runtime_error("place does not match the line");
                ++expected.orders_ahead;
                expected.shares_ahead += waiting.shares;
            }
            if (expected.orders_ahead != level.orders || expected.shares_ahead != level.shares)
                throw std::runtime_error("line does not add up to its level");
        }
    }
    if (a.live_orders() != b.live_orders()) throw std::runtime_error("books differ in live orders");
}

// The whole book of the stock in question, line by line, must match after every
// single message.
void test_books_agree_on_a_feed() {
    std::ostringstream out;
    generate_itch(out, 30'000, 7);
    const auto capture = read(out.str());
    BookReplay<SimpleBook> simple(capture.most_live_orders);
    BookReplay<OrderBook> fast(capture.most_live_orders);
    for (const auto message : capture) {
        simple.apply(message);
        fast.apply(message);
        same_book(simple.book(), fast.book(), message.locate(), message.ts_ns() % 64 == 0);
    }
    check(simple.finish().checksum == fast.finish().checksum, "same checksum for both books");
}

// Random calls, many of them impossible, on an order table kept as full as it can
// get. Few distinct orders and prices, so that reuse and collisions are common.
void test_books_agree_on_random_calls() {
    std::mt19937_64 rng(1);
    constexpr std::size_t most_live = 32;
    constexpr std::uint32_t prices[] = {0, 1, 2, 5000, 5001, 0x7fffffff, 0x80000000, 0xffffffff};
    std::vector<std::uint64_t> ids = {0, 1, 2, ~std::uint64_t{0}};
    while (ids.size() < 48) ids.push_back(rng());

    SimpleBook simple(most_live);
    OrderBook fast(most_live);
    std::size_t errors = 0, fullest = 0;
    for (int call = 0; call < 200'000; ++call) {
        const auto id = ids[rng() % ids.size()], new_id = ids[rng() % ids.size()];
        const auto stock = static_cast<std::uint16_t>(rng() % 2 ? 65535 : 0);
        const auto side = rng() % 2 ? Side::buy : Side::sell;
        const auto shares = static_cast<std::uint32_t>(rng() % 50 ? 1 + rng() % 4 : 0xffffffff);
        const auto price = prices[rng() % std::size(prices)];
        auto kind = rng() % 8;
        if (kind < 5 && simple.live_orders() == most_live) kind = 5;
        const auto run = [&](auto& book) -> std::pair<Level, std::string> {
            try {
                if (kind < 5) return {book.add(id, stock, side, shares, price), ""};
                if (kind == 5) return {book.reduce(id, stock, shares), ""};
                if (kind == 6) return {book.remove(id, stock), ""};
                return {book.replace(id, stock, new_id, shares, price), ""};
            } catch (const BookError& error) {
                return {{}, error.what()};
            }
        };
        const auto expected = run(simple);
        if (run(fast) != expected) throw std::runtime_error("books differ on a random call");
        errors += !expected.second.empty();
        fullest = std::max(fullest, simple.live_orders());
        same_book(simple, fast, 0, call % 8 == 0);
        same_book(simple, fast, 65535, call % 8 == 0);
    }
    check(fullest == most_live, "the order table was filled");
    check(errors > 10'000 && errors < 190'000, "a mix of possible and impossible calls");
}

void test_text() {
    constexpr std::uint64_t second = 1'000'000'000;
    check(parse_clock("00:00:00") == 0 && parse_clock("09:30:05") == 34'205 * second
              && parse_clock("23:59:59") == 86'399 * second, "clock to nanoseconds");
    check(clock_text(34'205 * second + 999) == "09:30:05", "nanoseconds to clock");
    for (const char* bad : {"", "9:30:00", "09:30", "24:00:00", "09:60:00", "09:30:60", "09-30-00", "09:30:0x",
                            "09:30:000", "+9:30:00"})
        rejects([&] { parse_clock(bad); }, "time must be HH:MM:SS");

    check(price_text(1'770'100) == "177.01" && price_text(1'770'000) == "177.00", "cents");
    check(price_text(1'234) == "0.1234" && price_text(1'230) == "0.1230", "fractions of a cent");
    check(price_text(0) == "0.00" && price_text(0xffffffff) == "429496.7295", "extremes");

    const Levels bids = {{1'770'100, 4, 900}, {1'770'000, 9, 2150}, {1'769'900, 1, 1}};
    const Levels asks = {{1'770'300, 2, 300}};
    std::ostringstream out;
    print_depth(out, bids, asks, 2);
    check(out.str() ==
        "  orders      shares          bid | ask                shares  orders\n"
        "       4         900       177.01 | 177.03                300       2\n"
        "       9        2150       177.00 |\n", "two rows, one side shorter");
    out.str("");
    print_depth(out, {}, asks, 5);
    check(out.str() ==
        "  orders      shares          bid | ask                shares  orders\n"
        "                                  | 177.03                300       2\n", "no bids");
    out.str("");
    print_depth(out, {}, {}, 5);
    check(out.str() == "(no live orders)\n", "empty book");

    const std::vector<Waiting> line = {{123'456'789, 100}, {123'456'999, 250}, {5, 7}};
    out.str("");
    print_line(out, Side::buy, line, 1'770'100, 2);
    check(out.str() ==
        "best bid 177.01: 3 orders, 357 shares\n"
        "   place      shares  shares ahead                 order\n"
        "       1         100             0             123456789\n"
        "       2         250           100             123456999\n"
        "  and 1 more\n", "line, cut short");
    out.str("");
    print_line(out, Side::sell, {line.data(), 1}, 1'770'300, 5);
    check(out.str() ==
        "best ask 177.03: 1 order, 100 shares\n"
        "   place      shares  shares ahead                 order\n"
        "       1         100             0             123456789\n", "short line");
    out.str("");
    print_line(out, Side::sell, {}, 0, 5);
    check(out.str() == "best ask: no live orders\n", "no line");
    out.str("");
    print_place(out, 42, "NVDA", {7, Side::buy, 1'770'100, 50, 2, 300}, 9);
    check(out.str() == "order 42: bid for 50 shares of NVDA at 177.01\n"
                       "place 3 of 9 in line, 300 shares ahead\n", "place of a buy order");
    out.str("");
    print_place(out, 42, "NVDA", {7, Side::sell, 1'770'100, 1, 0, 0}, 1);
    check(out.str() == "order 42: ask for 1 share of NVDA at 177.01\n"
                       "place 1 of 1 in line, 0 shares ahead\n", "place of a sell order");
}
} // namespace

int main() {
    try {
        test_decoding();
        test_loading();
        test_generator();
        test_text();
        test_scenario<SimpleBook>();
        test_line<SimpleBook>();
        test_late_arrivals<SimpleBook>();
        test_executions_first_in_line<SimpleBook>();
        test_impossible_messages<SimpleBook>();
        test_checksum<SimpleBook>();
        test_generated_books();
        test_scenario<OrderBook>();
        test_line<OrderBook>();
        test_late_arrivals<OrderBook>();
        test_executions_first_in_line<OrderBook>();
        test_impossible_messages<OrderBook>();
        test_checksum<OrderBook>();
        test_books_agree_on_a_feed();
        test_books_agree_on_random_calls();
        std::cout << checks << " book checks passed\n";
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
}
