#pragma once

#include <cstdio>
#include <string>

namespace replay {
// printf into a string, for table cells: at most 127 characters.
template<class... Values>
std::string format(const char* pattern, Values... values) {
    char text[128];
    std::snprintf(text, sizeof text, pattern, values...);
    return text;
}
} // namespace replay
