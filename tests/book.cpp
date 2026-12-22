#include "check.hpp"
#include "itch.hpp"
#include "messages.hpp"

#include <iostream>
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
                              + messages::replace(0x0a0b, ts, order, next, 0x61626364, 0x71727374));
    const auto all = list(capture);
    check(capture.messages == 8 && all.size() == 8, "message count");
    std::string types;
    for (const auto& m : all) {
        types += m.type();
        check(m.locate() == 0x0a0b && m.ts_ns() == ts, "common fields");
        if (m.type() != 'R') check(m.order() == order, "order reference");
    }
    check(types == "RAFECXDU", "types in file order");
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
    rejects([&] { read(b + a); }, "message 2: timestamp moved backwards");
    rejects([&] { read(add(1, 1, 1, 'X', 10, 500)); }, "message 1: side must be B or S");
    rejects([&] { read(add(1, 1, 1, 'B', 0, 500)); }, "message 1: order has no shares");
    rejects([&] { read(a + replace(1, 200, 1, 2, 0, 500)); }, "message 2: order has no shares");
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
} // namespace

int main() {
    try {
        test_decoding();
        test_loading();
        test_generator();
        std::cout << checks << " book checks passed\n";
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
}
