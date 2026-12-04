#pragma once

#include <atomic>
#include <chrono>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "AttachProtocol.hpp"
#include "KeyBindings.hpp"
#include "VtTerminal.hpp"

namespace Console {

namespace Platform {
class AttachConnection;
class AttachListener;
}

// Attached remote/local client session backed by an IPC byte stream.
class StreamTerminal;

// Local IPC listener accepting attached `lcli` clients and publishing LATTICE_CLI in the environment.
class AttachServer final {
public:
    struct PendingSession {
        std::unique_ptr<Platform::AttachConnection> connection;
        Attach::AttachHello hello;

        PendingSession(std::unique_ptr<Platform::AttachConnection> connection, Attach::AttachHello hello);
        PendingSession(PendingSession&&) noexcept;
        PendingSession& operator=(PendingSession&&) noexcept;
        ~PendingSession();
    };

    explicit AttachServer(std::string address = {}, bool publishEnv = true);
    ~AttachServer();

    AttachServer(const AttachServer&) = delete;
    AttachServer& operator=(const AttachServer&) = delete;

    const std::string& address() const noexcept { return address_; }
    bool listening() const noexcept;

    // Non-blocking poll on host: accepts connections and finishes pending handshakes.
    void poll();
    std::optional<PendingSession> takePending();

private:
    struct Handshaking {
        std::unique_ptr<Platform::AttachConnection> connection;
        std::string buffer;
        std::chrono::steady_clock::time_point deadline;
    };

    std::unique_ptr<Platform::AttachListener> listener_;
    std::string address_;
    bool publishEnv_ = false;
    std::vector<Handshaking> handshaking_;
    std::deque<PendingSession> ready_;
};

class StreamTerminal final : public VtTerminal {
public:
    StreamTerminal(const KeyBindings& keys, std::optional<AttachServer::PendingSession> session);
    ~StreamTerminal() override;

    std::string initialPath() const override { return initialPath_; }
    bool detachable() const override { return true; }
    bool done() const noexcept { return finished_.load(); }

protected:
    void onAttach() override;
    void onDetach() override;

private:
    std::string initialPath_;
    std::atomic<bool> finished_{false};
};

}
