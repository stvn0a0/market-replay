#pragma once

#include <stdexcept>
#include <string>
#include <string_view>

// These assertions stay active in the same -DNDEBUG build used by the benchmark.
inline unsigned checks = 0;
inline void check(bool condition, const char* description) {
    if (!condition) throw std::runtime_error(description);
    ++checks;
}

template<class F>
void rejects(F f, const char* expected) {
    try {
        f();
    } catch (const std::exception& error) {
        if (std::string_view(error.what()).find(expected) == std::string_view::npos)
            throw std::runtime_error(std::string("expected error: ") + expected
                                     + "\n      got error: " + error.what());
        ++checks;
        return;
    }
    throw std::runtime_error(std::string("expected error: ") + expected);
}
