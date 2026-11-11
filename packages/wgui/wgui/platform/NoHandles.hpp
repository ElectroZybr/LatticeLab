#pragma once

// No channel for GPU handles on this OS yet: frames go as pixels over the WebSocket.
#include <cstdint>
#include <optional>
#include <string>

namespace Wgui::Platform {
class HandleSocket {
public:
    explicit HandleSocket(const std::string&) {}
    const std::string& address() const { return address_; }
    bool accept() { return false; }
    bool connected() const { return false; }
    void drop() {}
    std::optional<std::string> receive() { return std::nullopt; }
    bool send(const void*, size_t, int) { return false; }

private:
    std::string address_;
};
}
