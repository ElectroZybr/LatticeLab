#pragma once

#include <cstdint>
#include <string_view>

namespace Async {

/// How far work has gone, built on request from the state the work already keeps.
struct Progress {
    std::string_view phase;
    uint64_t done = 0;
    uint64_t total = 0; // 0 — unknown
    std::string_view unit;
};

struct ProgressAPI {
    virtual ~ProgressAPI() = default;
    /// Any thread, without waiting for the work.
    virtual Progress progress() const = 0;
};
}
