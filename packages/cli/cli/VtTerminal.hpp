#pragma once

#include <memory>
#include <string_view>

#include "KeyBindings.hpp"
#include "Terminal.hpp"

namespace Console {

// Non-blocking byte I/O backing VtTerminal (stdin/stdout or an attached IPC stream).
class ByteChannel {
public:
    static constexpr int NoInput = -1;
    static constexpr int EndOfInput = -2;

    virtual ~ByteChannel() = default;

    virtual bool enter() = 0;
    virtual void leave() = 0;
    virtual int readByte(int timeoutMs) = 0;
    virtual void write(std::string_view text) = 0;
    virtual void flush() = 0;
};

// Interactive VT100/xterm line terminal with line editing, history, completions, menus, and OSC 52 clipboard.
class VtTerminal : public Terminal {
public:
    VtTerminal(const KeyBindings& keys, std::unique_ptr<ByteChannel> channel);
    ~VtTerminal() override;

protected:
    void onAttach() override;
    void onDetach() override;
    Input onPoll() override;
    void onWrite(std::string_view text) override;
    void onPathChanged(std::string path) override;
    bool onMenu(const Menu& menu) override;
    void onStatus(std::string status) override;
    void onCompletion(Completion completion) override;

private:
    const KeyBindings& keys_;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
