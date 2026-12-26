#include "itch.hpp"

#include "book_text.hpp"
#include "feed.hpp"

#include <algorithm>
#include <istream>
#include <stdexcept>

namespace replay {
namespace {
// Length of each type this program reads, from the specification. Zero for the rest,
// which are kept and timed but not decoded.
std::size_t expected_length(char type) {
    switch (type) {
    case 'R': return 39;
    case 'H': return 25;
    case 'A': return 36;
    case 'F': return 40;
    case 'E': return 31;
    case 'C': return 36;
    case 'X': return 23;
    case 'D': return 19;
    case 'U': return 35;
    default: return 0;
    }
}
} // namespace

ItchCapture load_itch(std::istream& in, std::uint64_t until, std::size_t max_bytes) {
    constexpr std::size_t header_bytes = 11; // type, stock number, tracking number, time
    constexpr std::size_t block_bytes = 1 << 20;
    ItchCapture capture;
    auto& bytes = capture.bytes;
    std::size_t next = 0; // start of the first message not checked yet
    std::size_t live = 0;
    bool done = false, ended = false;

    // Checks one complete message. Returns false if it is later than the time limit.
    const auto accept = [&](const Message& message, std::size_t length) {
        const auto fail = [&](std::string_view problem) { reject("message", capture.messages + 1, problem); };
        if (length < header_bytes) fail("wrong length for any type");
        const char type = message.type();
        if (const auto expected = expected_length(type); expected && length != expected)
            fail(std::string("wrong length for type ") + type);
        const auto ts = message.ts_ns();
        if (ts > until) return false;
        if (ts < capture.last_ts) fail("timestamp moved backwards");

        if (type == 'A' || type == 'F') {
            if (message.side() != 'B' && message.side() != 'S') fail("side must be B or S");
            if (!message.added_shares()) fail("order has no shares");
            capture.most_live_orders = std::max(capture.most_live_orders, ++live);
        } else if (type == 'D') {
            if (live) --live;
        } else if (type == 'U') {
            if (!message.new_shares()) fail("order has no shares");
        } else if (type == 'E' || type == 'C' || type == 'X') {
            if (!message.removed_shares()) fail("removes no shares");
        } else if (type == 'R') {
            auto stock = message.directory_stock();
            stock = stock.substr(0, stock.find_last_not_of(' ') + 1);
            capture.locates.insert_or_assign(std::string(stock), message.locate());
        }
        if (!capture.messages++) capture.first_ts = ts;
        capture.last_ts = ts;
        return true;
    };

    while (!done) {
        while (bytes.size() - next >= 2) {
            const std::size_t length = static_cast<std::size_t>(bytes[next] << 8 | bytes[next + 1]);
            if (bytes.size() - next < 2 + length) break;
            ended = length == 0; // Nasdaq's end-of-session marker
            if (ended || !accept(Message(&bytes[next + 2]), length)) {
                done = true;
                break;
            }
            next += 2 + length;
        }
        if (done) break;
        const auto size = bytes.size();
        if (size > max_bytes)
            throw std::runtime_error("feed is too large to load whole; use --until to stop earlier");
        if (!in) break;
        bytes.resize(size + block_bytes);
        in.read(reinterpret_cast<char*>(&bytes[size]), block_bytes);
        bytes.resize(size + static_cast<std::size_t>(in.gcount()));
        if (in.bad()) throw std::runtime_error("input read failed");
        if (!size && bytes.size() > 2 && bytes[0] == 0x1f && bytes[1] == 0x8b)
            throw std::runtime_error("feed is compressed; unpack it first: gzip -dc FILE | replay book --input -");
    }

    if (ended && (bytes.size() > next + 2 || (in && in.peek() != std::istream::traits_type::eof())))
        throw std::runtime_error("unexpected data after the end-of-session marker");
    if (!done && next != bytes.size() && !capture.messages)
        throw std::runtime_error("not an ITCH 5.0 feed, or cut off in its first message");
    if (!done && next != bytes.size())
        reject("message", capture.messages + 1,
               "cut off after " + clock_text(capture.last_ts) + "; use --until to stop earlier");
    if (!capture.messages) throw std::runtime_error("no messages");
    bytes.resize(next);
    return capture;
}
} // namespace replay
