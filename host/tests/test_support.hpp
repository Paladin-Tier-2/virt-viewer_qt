#pragma once

#include <sstream>
#include <stdexcept>

namespace test_support {

inline void check(bool condition, const char *expression, const char *file, int line) {
    if (condition) {
        return;
    }

    std::ostringstream message;
    message << file << ':' << line << ": check failed: " << expression;
    throw std::runtime_error(message.str());
}

} // namespace test_support

#define CHECK(...)                                                                                 \
    ::test_support::check(static_cast<bool>((__VA_ARGS__)), #__VA_ARGS__, __FILE__, __LINE__)
