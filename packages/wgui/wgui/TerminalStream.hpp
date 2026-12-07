#pragma once

#include <cstdint>
#include <string>
#include <string_view>

// Bidirectional byte stream for a panel (for example, a PTY terminal): a package declares an implementation in its
// catalog, and Wgui keeps one node per open panel under its Panel node. Host thread only.
class TerminalStreamAPI {
public:
    virtual ~TerminalStreamAPI() = default;

    // Input bytes from the page to the stream.
    virtual void write(std::string_view data) = 0;
    // Current terminal grid dimensions in cells.
    virtual void resize(uint32_t cols, uint32_t rows) = 0;
    // Drain newly produced output bytes since the previous read().
    virtual std::string read() = 0;
    // Recent output retained for reattaching views (for example, after moving a panel to another window).
    virtual std::string snapshot() const { return {}; }
    virtual bool closed() const { return false; }
    virtual int exitCode() const { return 0; }
};
