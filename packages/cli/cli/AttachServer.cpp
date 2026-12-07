#include "AttachServer.hpp"

#include <algorithm>
#include <array>
#include <deque>
#include <utility>

#include "platform/Attach.hpp"

namespace Console {
namespace {

constexpr auto HandshakeTimeout = std::chrono::seconds(2);

class AttachChannel final : public ByteChannel {
public:
    AttachChannel(std::unique_ptr<Platform::AttachConnection> connection, std::atomic<bool>& finished)
        : connection_(std::move(connection)), finished_(finished) {
        if (!connection_ || !connection_->valid()) finished_.store(true);
    }

    bool enter() override { return connection_ && connection_->valid(); }

    void leave() override {
        if (connection_ && connection_->valid()) {
            flush();
            connection_->writeAll(Attach::encodeFrame(Attach::FrameType::Close, {}));
            connection_->flush();
            connection_->close();
        }
        finished_.store(true);
    }

    int readByte(int timeoutMs) override {
        if (input_.empty()) drain(timeoutMs);
        if (!input_.empty()) {
            const unsigned char ch = static_cast<unsigned char>(input_.front());
            input_.pop_front();
            return ch;
        }
        if (closed_ || !connection_ || connection_->closed()) {
            finished_.store(true);
            return EndOfInput;
        }
        return NoInput;
    }

    void write(std::string_view text) override { txBuffer_.append(text); }

    void flush() override {
        if (!connection_ || !connection_->valid() || txBuffer_.empty()) {
            if (!connection_ || connection_->closed()) {
                closed_ = true;
                finished_.store(true);
            }
            return;
        }
        size_t offset = 0;
        while (offset < txBuffer_.size()) {
            const size_t chunk = std::min(txBuffer_.size() - offset, Attach::MaxFramePayload);
            if (!connection_->writeAll(
                    Attach::encodeFrame(Attach::FrameType::Data, std::string_view(txBuffer_).substr(offset, chunk)))) {
                closed_ = true;
                finished_.store(true);
                break;
            }
            offset += chunk;
        }
        txBuffer_.clear();
        if (!connection_->flush()) {
            closed_ = true;
            finished_.store(true);
        }
    }

private:
    void drain(int timeoutMs) {
        if (!connection_ || connection_->closed()) {
            closed_ = true;
            return;
        }
        std::array<char, 4096> chunk{};
        bool readAny = false;
        while (true) {
            const int n = connection_->read(chunk.data(), chunk.size());
            if (n > 0) {
                rxBuffer_.append(chunk.data(), static_cast<size_t>(n));
                readAny = true;
                continue;
            }
            if (n < 0) closed_ = true;
            break;
        }
        if (!readAny && !closed_ && timeoutMs > 0 && connection_->waitReadable(timeoutMs)) {
            const int n = connection_->read(chunk.data(), chunk.size());
            if (n > 0)
                rxBuffer_.append(chunk.data(), static_cast<size_t>(n));
            else if (n < 0)
                closed_ = true;
        }

        Attach::FrameType type{};
        std::string payload;
        while (true) {
            const auto status = Attach::tryDecodeFrame(rxBuffer_, type, payload);
            if (status == Attach::DecodeStatus::Incomplete) break;
            if (status == Attach::DecodeStatus::Invalid) {
                closed_ = true;
                connection_->close();
                break;
            }
            if (type == Attach::FrameType::Data) {
                input_.insert(input_.end(), payload.begin(), payload.end());
            } else if (type == Attach::FrameType::Close) {
                closed_ = true;
                connection_->close();
                break;
            }
        }
    }

    std::unique_ptr<Platform::AttachConnection> connection_;
    std::atomic<bool>& finished_;
    bool closed_ = false;
    std::deque<char> input_;
    std::string rxBuffer_;
    std::string txBuffer_;
};

}

StreamTerminal::StreamTerminal(const KeyBindings& keys, std::optional<AttachServer::PendingSession> session)
    : VtTerminal(keys, std::make_unique<AttachChannel>(session ? std::move(session->connection) : nullptr, finished_)),
      initialPath_(session ? std::move(session->hello.path) : std::string{}) {
    setReceiveLogs(session ? session->hello.logs : true);
}

StreamTerminal::~StreamTerminal() { detach(); }

void StreamTerminal::onAttach() { VtTerminal::onAttach(); }

void StreamTerminal::onDetach() {
    VtTerminal::onDetach();
    finished_.store(true);
}

AttachServer::PendingSession::PendingSession(std::unique_ptr<Platform::AttachConnection> connection,
                                             Attach::AttachHello hello)
    : connection(std::move(connection)), hello(std::move(hello)) {}
AttachServer::PendingSession::PendingSession(PendingSession&&) noexcept = default;
AttachServer::PendingSession& AttachServer::PendingSession::operator=(PendingSession&&) noexcept = default;
AttachServer::PendingSession::~PendingSession() = default;

AttachServer::AttachServer(std::string address, bool publishEnv)
    : listener_(std::make_unique<Platform::AttachListener>(std::move(address))), address_(listener_->address()),
      publishEnv_(publishEnv && listener_->listening()) {
    if (publishEnv_) Platform::setEnv("LATTICE_CLI", address_);
}

AttachServer::~AttachServer() {
    if (publishEnv_) Platform::unsetEnvIf("LATTICE_CLI", address_);
    handshaking_.clear();
    ready_.clear();
    listener_.reset();
}

bool AttachServer::listening() const noexcept { return listener_ && listener_->listening(); }

void AttachServer::poll() {
    if (!listener_ || !listener_->listening()) return;
    const auto now = std::chrono::steady_clock::now();
    while (auto conn = listener_->accept()) {
        handshaking_.push_back(Handshaking{std::move(conn), {}, now + HandshakeTimeout});
    }

    std::array<char, 4096> chunk{};
    std::erase_if(handshaking_, [&](Handshaking& pending) {
        if (!pending.connection || pending.connection->closed()) return true;
        while (true) {
            const int n = pending.connection->read(chunk.data(), chunk.size());
            if (n > 0) {
                pending.buffer.append(chunk.data(), static_cast<size_t>(n));
                continue;
            }
            if (n < 0) return true;
            break;
        }
        Attach::FrameType type{};
        std::string payload;
        const auto status = Attach::tryDecodeFrame(pending.buffer, type, payload);
        if (status == Attach::DecodeStatus::Invalid) return true;
        if (status == Attach::DecodeStatus::Ok) {
            if (type != Attach::FrameType::Hello) return true;
            auto hello = Attach::decodeHello(payload);
            if (!hello) return true;
            ready_.emplace_back(std::move(pending.connection), std::move(*hello));
            return true;
        }
        return now >= pending.deadline;
    });
}

std::optional<AttachServer::PendingSession> AttachServer::takePending() {
    if (ready_.empty()) return std::nullopt;
    auto session = std::move(ready_.front());
    ready_.pop_front();
    return session;
}

}
