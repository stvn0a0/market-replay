#include "capture.hpp"
#include "feed.hpp"
#include "replay.hpp"

#include <cstring>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace replay;

// These assertions stay active in the same -DNDEBUG build used by the benchmark.
unsigned checks = 0;
void check(bool condition, const char* description) {
    if (!condition) throw std::runtime_error(description);
    ++checks;
}

template<class F>
void rejects(F f, const char* expected) {
    try {
        f();
    } catch (const std::exception& error) {
        check(std::string_view(error.what()).find(expected) != std::string_view::npos, expected);
        return;
    }
    throw std::runtime_error(std::string("expected error: ") + expected);
}

struct FakeTimer {
    ns ticks = 10;
    std::vector<ns> deadlines;
    ns now() { return ticks++; }
    ns wait_until(ns target) {
        deadlines.push_back(target);
        if (ticks < target) ticks = target + 7; // simulate sleeping past the target
        return ticks;
    }
};

void test_feed() {
    std::ostringstream generated;
    generate(generated, 5, 42);
    std::istringstream stream(generated.str());
    const auto rows = load(stream);
    check(rows.size() == 5, "generated size");
    check(rows.front() == Quote{0, 1, 22, 12202, 12205, 663, 382}, "first seed-42 row");
    check(rows.back() == Quote{364382, 5, 22, 12200, 12204, 384, 3}, "fifth seed-42 row");

    const auto read = [](const std::string& body) {
        std::istringstream in(std::string(header) + "\r\n" + body);
        return load(in);
    };
    const std::string row = "1,0,1,1,2,3,4";
    check(read(row).size() == 1, "unterminated final row");
    check(read(row + "\r\n").size() == 1, "CRLF");
    rejects([&] { read(""); }, "no events");
    rejects([&] { read(row + '\0' + "junk\n"); }, "ask_size");
    rejects([&] { read(row + ",\n"); }, "ask_size");
    rejects([&] { read(row + "\n\n"); }, "line 3");
    rejects([&] { read(std::string(200, '1')); }, "160 bytes");
    rejects([&] { read("1,18446744073709551616,0,1,2,3,4"); }, "ts_ns");
    rejects([&] { generate(generated, 0, 0); }, "count");
    rejects([&] { generate(generated, max_events + 1, 0); }, "count");
}

// Rows must not depend on where one read ends and the next begins.
void test_read_blocks() {
    std::ostringstream generated;
    generate(generated, 300, 42);
    const auto text = generated.str();
    const auto read = [&](std::size_t block) {
        std::istringstream in(text);
        return load(in, block);
    };
    const auto rows = read(text.size() + 1); // everything in a single read
    check(rows.size() == 300, "single read");
    for (std::size_t block = 0; block <= 400; ++block) {
        if (read(block) != rows) throw std::runtime_error("rows depend on block size");
    }
    ++checks;

    // Larger than the default block. Checksum recorded with the getline loader.
    std::stringstream large;
    generate(large, 50'000, 42);
    FakeTimer t;
    check(play(load(large), {}, t).stats.checksum == 0x0f483bd977e2f414, "50,000-row checksum");
}

void test_row_limits() {
    const auto read = [](const std::string& body) {
        std::istringstream in(std::string(header) + '\n' + body);
        return load(in);
    };
    // Leading zeros are valid, so they can pad a row to an exact length.
    const std::string row = "1,0,1,1,2,3,4";
    const auto padded = [&](std::size_t size) { return std::string(size - row.size(), '0') + row; };
    check(read(padded(160)) == read(row), "160-byte row, no line ending");
    check(read(padded(160) + "\r\n") == read(row), "160-byte row, CRLF");
    for (std::size_t size : {161, 162, 163, 3'000'000}) {
        rejects([&] { read(padded(size)); }, "line 2: row exceeds 160 bytes");
        rejects([&] { read(padded(size) + "\r\n"); }, "line 2: row exceeds 160 bytes");
    }

    const auto big = read("1,18446744073709551615,4095,4294967294,4294967295,4294967295,1").front();
    check(big == Quote{18446744073709551615u, 1, 4095, 4294967294, 4294967295, 4294967295, 1},
          "largest values");
    check(read("1,00000000000000000000007,1,00000000001,2,3,4").front().ts_ns == 7, "leading zeros");
    rejects([&] { read("1,0,1,1,4294967296,3,4"); }, "line 2: invalid field or separator: ask_ticks");
    rejects([&] { read("1,0,1,1,99999999999999999999999,3,4"); }, "ask_ticks");
    for (const char* bad : {"", " 1", "+1", "-1", "1 ", "0x1", "1.0", "1;"}) {
        rejects([&] { read("1,0,1," + std::string(bad) + ",2,3,4"); },
                "line 2: invalid field or separator: bid_ticks");
    }
}

// Serves some valid rows, then fails like a disk error.
struct FailingBuffer : std::streambuf {
    std::string text;
    explicit FailingBuffer(std::string rows) : text(std::move(rows)) {
        setg(text.data(), text.data(), text.data() + text.size());
    }
    int_type underflow() override { throw std::runtime_error("disk error"); }
};

void test_read_failure() {
    FailingBuffer buffer(std::string(header) + "\n1,0,1,1,2,3,4\n2,0,1,1");
    std::istream in(&buffer);
    rejects([&] { load(in); }, "input read failed");
}

void test_binary() {
    std::stringstream csv;
    generate(csv, 3, 42);
    const auto rows = load(csv);
    const auto save = [](const std::vector<Quote>& quotes) {
        std::ostringstream out;
        save_binary(out, quotes);
        return out.str();
    };
    const auto read = [](const std::string& bytes) {
        std::istringstream in(bytes);
        return load_any(in);
    };
    const auto good = save(rows);
    check(good.size() == 24 + 3 * 32, "24-byte header, 32-byte records");
    check(read(good) == rows, "binary round trip");
    check(read(csv.str()) == rows, "CSV is still recognized");

    // The stored fingerprint is the one `run` prints, so the two can be compared.
    FakeTimer t;
    std::uint64_t stored{};
    std::memcpy(&stored, good.data() + 16, sizeof stored);
    check(stored == play(rows, {}, t).stats.checksum, "stored fingerprint");

    // More records than one read block holds.
    std::stringstream large;
    generate(large, 50'000, 42);
    const auto many = load(large);
    check(read(save(many)) == many, "50,000-row round trip");

    for (std::size_t size = 1; size < good.size(); ++size)
        rejects([&] { read(good.substr(0, size)); }, "truncated");
    rejects([&] { read(""); }, "missing header");
    rejects([&] { read(good + '\0'); }, "after the last record");
    // A flipped bit often leaves a plausible quote: only the fingerprint shows it.
    for (std::size_t bit = 0; bit < good.size() * 8; ++bit) {
        auto damaged = good;
        damaged[bit / 8] = static_cast<char>(damaged[bit / 8] ^ (1 << (bit % 8)));
        rejects([&] { read(damaged); }, "");
    }
    auto plausible = good;
    plausible[24 + 24] ^= 2; // first record, bid size
    rejects([&] { read(plausible); }, "fingerprint");

    // Same rules as CSV, even when the fingerprint matches.
    auto wrong = rows;
    wrong[1].ask_ticks = wrong[1].bid_ticks;
    rejects([&] { read(save(wrong)); }, "record 2: require 0 < bid < ask");
    wrong = rows;
    wrong[2].seq = 9;
    rejects([&] { read(save(wrong)); }, "record 3: expected sequence 3");
    wrong = rows;
    wrong[0].ts_ns = rows[1].ts_ns + 1;
    rejects([&] { read(save(wrong)); }, "record 2: timestamp moved backwards");
    rejects([&] { read(save({})); }, "event count out of range");
    auto huge = good;
    huge[15] = 1; // top byte of the count
    rejects([&] { read(huge); }, "event count out of range");

    FailingBuffer failing(good.substr(0, 60));
    std::istream in(&failing);
    rejects([&] { load_any(in); }, "input read failed");
}

// Each clock read takes one tick, and every sleep ends a little late.
struct FakeClock {
    ns ticks = 0;
    ns wakes_early = 0; // first sleep only
    std::vector<ns> sleeps{};
    ns now() { return ticks++; }
    void sleep_until(ns target) {
        sleeps.push_back(target);
        ticks = sleeps.size() == 1 && wakes_early ? target - wakes_early : target + 7;
    }
};

void test_wait() {
    FakeClock plain;
    check(wait_for(plain, 100, 0) == 107, "plain sleep inherits the late wake-up");
    check(plain.sleeps == std::vector<ns>{100}, "plain sleep aims at the deadline");

    FakeClock hybrid;
    check(wait_for(hybrid, 100, 20) == 100, "polling removes the late wake-up");
    check(hybrid.sleeps == std::vector<ns>{80}, "hybrid sleep ends before the deadline");

    FakeClock close;
    check(wait_for(close, 15, 20) == 15 && close.sleeps.empty(), "no sleep inside the margin");
    FakeClock late{.ticks = 50};
    check(wait_for(late, 30, 20) == 50 && late.sleeps.empty(), "overdue events run at once");
    FakeClock early{.wakes_early = 3};
    check(wait_for(early, 100, 0) == 107 && early.sleeps.size() == 2, "sleep again if woken early");
}

void test_ranks() {
    std::vector<ns> v;
    check(summarize(v).samples == 0, "no samples");
    v = {7};
    check(summarize(v).p99 == 7, "single sample");
    v = {4, 8, 2, 3};
    check(summarize(v).p50 == 3, "lower median");
    v.clear();
    for (ns i = 101; i > 0; --i) v.push_back(i);
    auto summary = summarize(v);
    check(summary.samples == 101, "sample count");
    check(summary.p50 == 51 && summary.p95 == 96 && summary.p99 == 100 && summary.max == 101,
          "nearest ranks for 101 observations");
}

void test_replay() {
    constexpr auto base = std::numeric_limits<ns>::max() - 300;
    const std::vector<Quote> data = {
        {base,       1, 1, 100, 101, 10, 20},
        {base + 100, 2, 2, 200, 202, 30, 40},
        {base + 100, 3, 1, 101, 104, 50, 60},
        {base + 300, 4, 2, 200, 201, 70, 80},
    };
    FakeTimer t;
    auto fast = play(data, {}, t);
    check(t.ticks == 12 && t.deadlines.empty(), "only two timer calls for fast mode");
    check(fast.stats.symbols == 2 && fast.stats.bid_changes == 1, "per-symbol bid changes");
    check(fast.stats.max_spread_ticks == 3, "maximum spread");
    check(fast.stats.final_displayed_size == 260, "sizes overwritten, not accumulated");
    check(!fast.service_ns.samples && !fast.dispatch_lag_ns.samples, "timing disabled");

    t = {};
    auto paced = play(data, {.paced = true, .speed_milli = 2000}, t);
    check(t.deadlines == std::vector<ns>{10, 60, 60, 160}, "absolute 2x deadlines; no drift on ties");
    check(paced.dispatch_lag_ns.samples == 4 && paced.dispatch_lag_ns.max == 7, "late dispatch");
    check(fast.stats.checksum == paced.stats.checksum, "same checksum after pacing");
    t = {};
    auto sampled = play(data, {.paced = true, .speed_milli = 500, .sample_every = 3}, t);
    check(t.deadlines == std::vector<ns>{10, 210, 210, 610}, "half-speed deadlines");
    check(sampled.service_ns.samples == 2 && sampled.service_ns.p50 == 1, "sample rows 1 and 4");
    check(sampled.stats.checksum == fast.stats.checksum, "same checksum after sampling");

    auto changed = data;
    ++changed.front().bid_size;
    check(play(changed, {}, t).stats.checksum != fast.stats.checksum, "detect overwritten update");
    rejects([&] { play({}, {}, t); }, "no events");
    rejects([] { validate_schedule(0, 0); }, "speed");
    rejects([] { validate_schedule(std::numeric_limits<ns>::max(), 1'000'000); }, "hour");
    validate_schedule(3'600'000'000, 1);
    rejects([] { validate_schedule(3'600'000'001, 1); }, "hour");
}
} // namespace

int main() {
    try {
        test_feed();
        test_read_blocks();
        test_row_limits();
        test_read_failure();
        test_binary();
        test_wait();
        test_ranks();
        test_replay();
        std::cout << checks << " unit checks passed\n";
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
}
