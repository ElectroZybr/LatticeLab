#pragma once

#include <cstdint>
#include <lattice-tools/Value.hpp>
#include <string>
#include <string_view>

#include <wgui/TerminalStream.hpp>

#include "platform/Platform.hpp"

namespace TerminalWgui {

// PTY-backed terminal session exposed as a Wgui TerminalStreamAPI node under its Panel.
class PtySession final : public TerminalStreamAPI {
public:
    PtySession();
    ~PtySession() override;

    PtySession(const PtySession&) = delete;
    PtySession& operator=(const PtySession&) = delete;

    void write(std::string_view data) override;
    void resize(uint32_t cols, uint32_t rows) override;
    std::string read() override;
    std::string snapshot() const override { return snapshot_; }
    bool closed() const override;
    int exitCode() const override { return pty_.exitCode(); }

    void restart();

    std::string shell;
    std::string command;
    Lattice::Array args;
    std::string cwd;
    std::string title;
    int64_t cols = 80;
    int64_t rows = 24;
    bool running = false;

private:
    void ensureStarted();
    void appendSnapshot(std::string_view chunk);

    mutable Platform::Pty pty_;
    std::string snapshot_;
    bool started_ = false;
};

}
