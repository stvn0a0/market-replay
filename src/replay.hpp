#pragma once

#include "feed.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstddef>
#include <span>
#include <stdexcept>
#include <thread>
#include <vector>

namespace replay {
using ns = std::uint64_t;

struct Summary {
    std::size_t samples{};
    ns p50{}, p95{}, p99{}, max{};
};

// Exact nearest ranks: e.g., p99 on 101 observations is sorted position 100
// (one-based). Input size is bounded by the event cap.
inline Summary summarize(std::vector<ns>& values) {
    if (values.empty()) return {};
    std::sort(values.begin(), values.end());
    const auto rank = [&](std::size_t p) { return values[(p * values.size() - 1) / 100]; };
    return {values.size(), rank(50), rank(95), rank(99), values.back()};
}

struct Options {
    bool paced = false;
    std::uint32_t speed_milli = 1'000;  // 1x
    std::uint32_t sample_every = 0;     // zero disables service instrumentation
};

struct Stats {
    std::uint64_t checksum = 0x6a09e667f3bcc909ULL;
    std::uint32_t symbols{};
    std::uint32_t bid_changes{};
    std::uint32_t max_spread_ticks{};
    std::uint64_t final_displayed_size{};
};

class QuoteCache {
    struct Top {
        std::uint32_t bid{}, ask{}, bid_size{}, ask_size{};
    };
    std::array<Top, max_symbols> book_{};
    Stats stats_{};

    static constexpr std::uint64_t pair(std::uint32_t high, std::uint32_t low) {
        return (static_cast<std::uint64_t>(high) << 32) | low;
    }

public:
    // Receives only validated Level 1 snapshots. No dynamic allocation or I/O.
    void apply(const Quote& q) {
        auto& old = book_[q.symbol];
        if (!old.bid) ++stats_.symbols;
        else if (old.bid != q.bid_ticks) ++stats_.bid_changes;
        stats_.max_spread_ticks = std::max(stats_.max_spread_ticks, q.ask_ticks - q.bid_ticks);
        old = {q.bid_ticks, q.ask_ticks, q.bid_size, q.ask_size};

        // Order-sensitive, non-cryptographic fingerprint over every row.
        auto a = q.ts_ns ^ std::rotl(pair(q.seq, q.symbol), 13);
        auto b = pair(q.bid_ticks, q.ask_ticks) ^ std::rotl(pair(q.bid_size, q.ask_size), 29);
        stats_.checksum = std::rotl(stats_.checksum ^ a, 23) * 0x9e3779b185ebca87ULL + b;
    }

    Stats finish() const {
        Stats result = stats_;
        for (const auto& top : book_) {
            result.final_displayed_size += top.bid_size;
            result.final_displayed_size += top.ask_size;
        }
        return result;
    }
};

struct Result {
    std::size_t events{};
    ns elapsed_ns{};
    Stats stats{};
    Summary service_ns{}, dispatch_lag_ns{};
};

class SteadyTimer {
    using clock = std::chrono::steady_clock;
    const clock::time_point origin_ = clock::now();

public:
    ns now() const {
        const auto elapsed = clock::now() - origin_;
        return static_cast<ns>(std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count());
    }

    ns wait_until(ns deadline) const {
        auto time = now();
        while (time < deadline) {
            const auto delay = std::chrono::ceil<clock::duration>(std::chrono::nanoseconds(deadline));
            std::this_thread::sleep_until(origin_ + delay);
            time = now();
        }
        return time;
    }
};

inline void validate_schedule(ns span_ns, std::uint32_t speed_milli) {
    constexpr ns hour_ns = 3'600'000'000'000;
    if (speed_milli < 1 || speed_milli > 1'000'000)
        throw std::invalid_argument("speed must be in [0.001, 1000]");
    // Checking before multiplying timestamp deltas by 1000 also prevents overflow.
    if (span_ns > hour_ns * speed_milli / 1000)
        throw std::invalid_argument("paced duration exceeds one hour; increase --speed");
}

// Keep the throughput path free of per-row clock calls and sample branches.
// The other instantiations use the same handler. Timer can be a fake in tests.
template<bool Paced, bool Sample, class Timer>
Result replay_loop(std::span<const Quote> data, Options options, Timer& timer) {
    QuoteCache cache;
    std::vector<ns> service, lag;
    if constexpr (Paced) lag.reserve(data.size());
    if constexpr (Sample) service.reserve(1 + (data.size() - 1) / options.sample_every);

    const auto base = data.front().ts_ns;
    std::size_t next_sample = 0;
    const auto start = timer.now();
    for (std::size_t i = 0; i < data.size(); ++i) {
        const auto& q = data[i];
        if constexpr (Paced) {
            const auto target = start + (q.ts_ns - base) * 1000 / options.speed_milli;
            const auto dispatch = timer.wait_until(target);
            lag.push_back(dispatch - target);
        }
        if constexpr (Sample) {
            if (i == next_sample) {
                const auto before = timer.now();
                std::atomic_signal_fence(std::memory_order_seq_cst);
                cache.apply(q);
                std::atomic_signal_fence(std::memory_order_seq_cst);
                service.push_back(timer.now() - before);
                next_sample += options.sample_every;
                continue;
            }
        }
        cache.apply(q);
    }
    const auto end = timer.now();
    return {data.size(), end - start, cache.finish(), summarize(service), summarize(lag)};
}

// Contract: data came from load(), i.e. bounded, ordered and fully validated.
template<class Timer>
Result play(std::span<const Quote> data, Options options, Timer& timer) {
    if (data.empty()) throw std::invalid_argument("no events");
    if (options.paced) {
        validate_schedule(data.back().ts_ns - data.front().ts_ns, options.speed_milli);
        if (options.sample_every) return replay_loop<true, true>(data, options, timer);
        return replay_loop<true, false>(data, options, timer);
    }
    if (options.sample_every) return replay_loop<false, true>(data, options, timer);
    return replay_loop<false, false>(data, options, timer);
}
} // namespace replay
