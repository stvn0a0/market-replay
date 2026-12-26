#pragma once

#include "book.hpp"
#include "feed.hpp"
#include "itch.hpp"
#include "replay.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace replay {
inline ns timestamp(const Message& m) { return m.ts_ns(); }

struct BookStats {
    std::uint64_t checksum = checksum_seed;
    std::size_t messages{}, adds{}, executions{}, cancels{}, deletes{}, replaces{};
    std::uint64_t executed_shares{};
    std::size_t executions_first_in_line{}, executions_at_another_price{};
    std::size_t live_orders{}, peak_live_orders{};
};

// Applies a feed to a book, one message at a time.
template<class Book>
class BookReplay {
    Book book_;
    BookStats stats_;

    Level change(const Message& m) {
        switch (m.type()) {
        case 'A':
        case 'F':
            ++stats_.adds;
            return book_.add(m.order(), m.locate(), m.side() == 'B' ? Side::buy : Side::sell,
                             m.added_shares(), m.added_price());
        case 'E':
        case 'C': // executed away from its displayed price, but it leaves the same level
            ++stats_.executions;
            if (m.type() == 'E') stats_.executions_first_in_line += book_.first_in_line(m.order());
            else ++stats_.executions_at_another_price;
            stats_.executed_shares += m.removed_shares();
            return book_.reduce(m.order(), m.locate(), m.removed_shares());
        case 'X':
            ++stats_.cancels;
            return book_.reduce(m.order(), m.locate(), m.removed_shares());
        case 'D':
            ++stats_.deletes;
            return book_.remove(m.order(), m.locate());
        default: // 'U'
            ++stats_.replaces;
            return book_.replace(m.order(), m.locate(), m.new_order(), m.new_shares(), m.new_price());
        }
    }

    static bool changes_book(char type) {
        switch (type) {
        case 'A': case 'F': case 'E': case 'C': case 'X': case 'D': case 'U': return true;
        default: return false; // trades against hidden orders, auctions, status messages
        }
    }

    void fingerprint(const Level& level) {
        stats_.checksum = mix(stats_.checksum, pair(level.price, level.orders), level.shares);
    }

public:
    explicit BookReplay(std::size_t most_live_orders) : book_(most_live_orders) {}

    void apply(const Message& m) {
        ++stats_.messages;
        if (!changes_book(m.type())) return;
        try {
            fingerprint(change(m));
        } catch (const BookError& error) {
            reject("message", stats_.messages, error.what());
        }
        stats_.peak_live_orders = std::max(stats_.peak_live_orders, book_.live_orders());
    }

    const Book& book() const { return book_; }

    // The checksum so far covers the best level after every change. This adds every
    // level that is left, with its stock and side, and the orders in line there, so two
    // books agree only if they match completely.
    BookStats finish() {
        for (std::uint32_t number = 0; number <= 0xffff; ++number) {
            const auto stock = static_cast<std::uint16_t>(number);
            for (const auto side : {Side::buy, Side::sell}) {
                const auto levels = book_.depth(stock, side);
                if (levels.empty()) continue;
                stats_.checksum = mix(stats_.checksum, stock, side == Side::sell);
                for (const auto& level : levels) {
                    fingerprint(level);
                    for (const auto& waiting : book_.line(stock, side, level.price))
                        stats_.checksum = mix(stats_.checksum, waiting.order, waiting.shares);
                }
            }
        }
        stats_.live_orders = book_.live_orders();
        return stats_;
    }
};

struct BookResult : Timing {
    BookStats stats{};
};

template<class Book, class Timer>
BookResult play_book(const ItchCapture& capture, Options options, Timer& timer) {
    BookReplay<Book> replay(capture.most_live_orders);
    const auto timing = replay_events(capture, capture.messages, capture.first_ts, capture.last_ts,
                                      replay, options, timer);
    return {timing, replay.finish()};
}
} // namespace replay
