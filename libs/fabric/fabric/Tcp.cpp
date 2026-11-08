#include <array>
#include <algorithm>
#include <chrono>
#include <deque>
#include <limits>
#include <optional>
#include <unordered_map>

#include <asio.hpp>

#include "Backend.hpp"

// The TCP backend: every OS, through standalone asio.

namespace Fabric {

namespace {

using namespace Detail;
using tcp = asio::ip::tcp;
using Status = Peer::Status;

// Hello: magic, version, token; the answer: magic, version. A frame: tag, size of its message,
// its own size, payload. A message goes in frames; frames of different tags take turns.
constexpr std::array<std::byte, 4> Magic{std::byte{'L'}, std::byte{'F'}, std::byte{'A'}, std::byte{'B'}};
constexpr uint16_t Version = 2;
constexpr size_t HelloSize = 4 + 2 + 16;
constexpr size_t AckSize = 4 + 2;
constexpr size_t HeaderSize = 8 + 8 + 4;
constexpr uint64_t FrameSize = 1 << 20;

// asio's transfer_all asks the kernel for 64 KiB at a time; a frame is asked for whole.
size_t whole(const asio::error_code& error, size_t) { return error ? 0 : std::numeric_limits<size_t>::max(); }

bool greets(const std::byte* in) { return std::equal(Magic.begin(), Magic.end(), in) && take(in + 4, 2) == Version; }

/// What the endpoint and its connections share; handlers run only inside `io`.
struct Context {
    Limits limits;
    asio::io_context io;
    asio::executor_work_guard<asio::io_context::executor_type> work = asio::make_work_guard(io);
    tcp::acceptor acceptor{io};
    std::unordered_map<std::string, std::weak_ptr<struct TcpConnection>> expected;
    std::vector<std::weak_ptr<TcpConnection>> connections;
    std::vector<std::weak_ptr<tcp::socket>> greeting;
};

struct TcpConnection : Peer::Connection, std::enable_shared_from_this<TcpConnection> {
    struct Outgoing {
        std::span<const std::byte> bytes;
        uint64_t sent = 0;
        Source<void> done;
    };
    /// A message whose frames are arriving; `storage` — for an owned receive or a held message.
    struct Assembly {
        uint64_t total = 0;
        uint64_t received = 0;
        std::span<std::byte> target;
        std::vector<std::byte> storage;
        Source<size_t> done;
        Source<std::vector<std::byte>> owned;
        bool held = false;
        bool discard = false;

        void fail(const std::exception_ptr& failure) {
            if (done) done->fail(failure);
            if (owned) owned->fail(failure);
        }
    };

    std::shared_ptr<Context> context;
    tcp::socket socket{context->io};
    std::optional<tcp::resolver> resolver;
    std::array<std::byte, HelloSize> hello{};

    std::unordered_map<Tag, std::deque<Outgoing>> sending;
    std::deque<Tag> turns;
    bool writing = false;
    Tag writingTag = 0;
    std::array<std::byte, HeaderSize> outHeader{};

    std::array<std::byte, HeaderSize> inHeader{};
    Tag tag = 0;
    uint64_t total = 0;
    uint64_t frame = 0;
    bool reading = false;
    bool paused = false;
    std::vector<std::byte> scratch;
    std::unordered_map<Tag, std::deque<Posted>> waiting;
    std::unordered_map<Tag, Assembly> assembling;
    std::unordered_map<Tag, std::deque<std::vector<std::byte>>> held_;
    uint64_t heldBytes = 0;

    explicit TcpConnection(std::shared_ptr<Context> shared) : context(std::move(shared)) {}

    uint64_t held() const override { return heldBytes; }

    void shut(const std::string& why) override {
        if (status == Status::Closed) return;
        const auto code = status == Status::Connecting ? Code::Refused : Code::Closed;
        status = Status::Closed;
        reason = why;
        asio::error_code ignored;
        socket.close(ignored);
        if (resolver) resolver->cancel();
        // An operation in flight still owns its caller's buffer: its handler fails it.
        const auto failure = error(code, reason);
        for (auto& [queueTag, queue] : sending) {
            const size_t keep = writing && queueTag == writingTag ? 1 : 0;
            for (size_t i = keep; i < queue.size(); ++i) queue[i].done->fail(failure);
            queue.erase(queue.begin() + keep, queue.end());
        }
        turns.clear();
        for (auto& [_, queue] : waiting)
            for (auto& item : queue) item.fail(failure);
        waiting.clear();
        for (auto it = assembling.begin(); it != assembling.end();)
            if (reading && it->first == tag)
                ++it;
            else {
                it->second.fail(failure);
                it = assembling.erase(it);
            }
        held_.clear();
        heldBytes = 0;
    }

    std::exception_ptr closed() const { return error(Code::Closed, reason); }

    std::string describe(const asio::error_code& failure) const {
        if (failure == asio::error::eof) return "the peer closed the connection";
        return failure.message();
    }

    void ready() {
        status = Status::Ready;
        asio::error_code ignored;
        socket.set_option(tcp::no_delay(true), ignored);
        readHeader();
        write();
    }

    // The next frame of the tag whose turn it is.
    void write() {
        if (writing || turns.empty() || status != Status::Ready) return;
        writingTag = turns.front();
        turns.pop_front();
        auto& item = sending.at(writingTag).front();
        const auto size = std::min(FrameSize, item.bytes.size() - item.sent);
        put(outHeader.data(), writingTag, 8);
        put(outHeader.data() + 8, item.bytes.size(), 8);
        put(outHeader.data() + 16, size, 4);
        writing = true;
        std::array<asio::const_buffer, 2> buffers{asio::buffer(outHeader),
                                                  asio::buffer(item.bytes.data() + item.sent, size)};
        asio::async_write(socket, buffers, whole, [self = shared_from_this(), size](asio::error_code failure, size_t) {
            self->writing = false;
            auto& queue = self->sending.at(self->writingTag);
            auto& item = queue.front();
            // Closed meanwhile: the frame may have gone, the message has not.
            if (failure || self->status == Status::Closed) {
                auto done = std::move(item.done);
                queue.pop_front();
                self->shut(self->describe(failure));
                done->fail(self->closed());
                return;
            }
            item.sent += size;
            self->stats.bytesSent += size;
            Source<void> finished;
            if (item.sent == item.bytes.size()) {
                finished = std::move(item.done);
                queue.pop_front();
                ++self->stats.messagesSent;
            }
            if (!queue.empty())
                self->turns.push_back(self->writingTag);
            else
                self->sending.erase(self->writingTag);
            self->write();
            if (finished) finished->set();
        });
    }

    void readHeader() {
        asio::async_read(socket, asio::buffer(inHeader), [self = shared_from_this()](asio::error_code failure, size_t) {
            if (failure) return self->shut(self->describe(failure));
            self->tag = take(self->inHeader.data(), 8);
            self->total = take(self->inHeader.data() + 8, 8);
            self->frame = take(self->inHeader.data() + 16, 4);
            if (self->total > self->context->limits.message)
                return self->shut(overLimit(self->total, self->context->limits.message));
            self->onHeader();
        });
    }

    void onHeader() {
        auto found = assembling.find(tag);
        const uint64_t received = found == assembling.end() ? 0 : found->second.received;
        if (frame > FrameSize || (found != assembling.end() && found->second.total != total) ||
            received + frame > total)
            return shut("a malformed frame");
        if (found == assembling.end()) {
            if (!begin()) {
                paused = true;
                return;
            }
            found = assembling.find(tag);
        }
        readFrame(found->second);
    }

    // The first frame of a message: into a posted receive, held, or — without room — later.
    bool begin() {
        Assembly assembly{.total = total};
        if (auto queue = waiting.find(tag); queue != waiting.end() && !queue->second.empty()) {
            auto item = std::move(queue->second.front());
            queue->second.pop_front();
            if (item.owned) {
                assembly.storage.resize(total);
                assembly.owned = std::move(item.owned);
            } else if (total > item.into.size()) {
                item.done->fail(error(Code::DoesNotFit, doesNotFit(total, item.into.size())));
                assembly.discard = true;
            } else {
                assembly.target = item.into.first(total);
                assembly.done = std::move(item.done);
            }
        } else {
            if (heldBytes > 0 && heldBytes + total > context->limits.unexpected) return false;
            assembly.held = true;
            assembly.storage.resize(total);
            heldBytes += total;
        }
        if (!assembly.storage.empty()) assembly.target = assembly.storage;
        assembling.emplace(tag, std::move(assembly));
        return true;
    }

    void resume() {
        if (!paused || status == Status::Closed) return;
        paused = false;
        onHeader();
    }

    void readFrame(Assembly& assembly) {
        std::span<std::byte> into;
        if (assembly.discard) {
            scratch.resize(frame);
            into = scratch;
        } else
            into = assembly.target.subspan(assembly.received, frame);
        reading = true;
        asio::async_read(socket, asio::buffer(into.data(), into.size()), whole,
                         [self = shared_from_this()](asio::error_code failure, size_t) {
                             self->reading = false;
                             if (failure || self->status == Status::Closed) {
                                 self->shut(self->describe(failure));
                                 if (auto found = self->assembling.find(self->tag); found != self->assembling.end()) {
                                     found->second.fail(self->closed());
                                     self->assembling.erase(found);
                                 }
                                 return;
                             }
                             auto& assembly = self->assembling.at(self->tag);
                             assembly.received += self->frame;
                             self->stats.bytesReceived += self->frame;
                             const bool complete = assembly.received == assembly.total;
                             auto finished = complete ? std::optional{std::move(assembly)} : std::nullopt;
                             if (complete) self->assembling.erase(self->tag);
                             const auto finishedTag = self->tag;
                             self->readHeader();
                             if (finished) self->complete(finishedTag, std::move(*finished));
                         });
    }

    void complete(Tag messageTag, Assembly assembly) {
        ++stats.messagesReceived;
        if (assembly.discard) return;
        if (assembly.done) return void(assembly.done->set(assembly.total));
        if (assembly.owned) return void(assembly.owned->set(std::move(assembly.storage)));
        // Held: a receive posted while the message arrived takes it at once.
        if (auto queue = waiting.find(messageTag); queue != waiting.end() && !queue->second.empty()) {
            auto item = std::move(queue->second.front());
            queue->second.pop_front();
            heldBytes -= assembly.total;
            item.deliver(std::move(assembly.storage));
            return resume();
        }
        held_[messageTag].push_back(std::move(assembly.storage));
    }

    Async::Result<void> send(Tag messageTag, std::span<const std::byte> bytes) override {
        if (status == Status::Closed) return failed<void>(Code::Closed, reason);
        if (bytes.size() > context->limits.message)
            return failed<void>(Code::TooLarge, overLimit(bytes.size(), context->limits.message));
        auto& queue = sending[messageTag];
        if (queue.empty()) turns.push_back(messageTag);
        auto& item = queue.emplace_back(Outgoing{bytes, 0, std::make_unique<Async::ResultSource<void>>()});
        auto result = item.done->result();
        write();
        return result;
    }

    void post(Tag messageTag, Posted item) {
        if (auto queue = held_.find(messageTag); queue != held_.end() && !queue->second.empty()) {
            auto bytes = std::move(queue->second.front());
            queue->second.pop_front();
            heldBytes -= bytes.size();
            item.deliver(std::move(bytes));
            return resume();
        }
        waiting[messageTag].push_back(std::move(item));
        if (paused && tag == messageTag) resume();
    }

    Async::Result<size_t> receive(Tag messageTag, std::span<std::byte> into) override {
        if (status == Status::Closed) return failed<size_t>(Code::Closed, reason);
        auto item = Detail::posted(into);
        auto result = item.done->result();
        post(messageTag, std::move(item));
        return result;
    }

    Async::Result<std::vector<std::byte>> receive(Tag messageTag) override {
        if (status == Status::Closed) return failed<std::vector<std::byte>>(Code::Closed, reason);
        auto item = Detail::posted();
        auto result = item.owned->result();
        post(messageTag, std::move(item));
        return result;
    }

    void cancel(Tag messageTag) override {
        auto queue = waiting.find(messageTag);
        if (queue == waiting.end()) return;
        auto items = std::move(queue->second);
        waiting.erase(queue);
        const auto failure = error(Code::Cancelled, "cancelled");
        for (auto& item : items) item.fail(failure);
    }
};

struct TcpBackend : Backend {
    std::shared_ptr<Context> context = std::make_shared<Context>();

    static std::string key(const Token& token) { return {reinterpret_cast<const char*>(token.bytes.data()), 16}; }

    TcpBackend(const std::string& listen, const Limits& limits) {
        context->limits = limits;
        const auto at = parse(listen, "tcp");
        try {
            const tcp::endpoint endpoint{asio::ip::make_address(at.host), at.port};
            context->acceptor.open(endpoint.protocol());
            context->acceptor.set_option(tcp::acceptor::reuse_address(true));
            context->acceptor.bind(endpoint);
            context->acceptor.listen();
        } catch (const std::exception& failure) {
            throw Error(Code::Address, std::format("cannot listen on {}: {}", listen, failure.what()));
        }
        accept();
    }

    ~TcpBackend() override {
        asio::error_code ignored;
        context->acceptor.close(ignored);
        for (auto& weak : context->greeting)
            if (auto socket = weak.lock()) socket->close(ignored);
        for (auto& weak : context->connections)
            if (auto connection = weak.lock()) connection->shut("the endpoint is closed");
        // Every handler finishes: operations in flight release their caller's buffers.
        context->work.reset();
        context->io.restart();
        context->io.run();
    }

    std::shared_ptr<TcpConnection> track() {
        std::erase_if(context->connections, [](const auto& weak) { return weak.expired(); });
        auto connection = std::make_shared<TcpConnection>(context);
        context->connections.push_back(connection);
        return connection;
    }

    void accept() {
        context->acceptor.async_accept([this](asio::error_code failure, tcp::socket socket) {
            if (failure == asio::error::operation_aborted) return;
            if (!failure) greet(std::make_shared<tcp::socket>(std::move(socket)));
            accept();
        });
    }

    // An incoming connection: until it presents an expected token, it is no one's peer.
    void greet(std::shared_ptr<tcp::socket> socket) {
        std::erase_if(context->greeting, [](const auto& weak) { return weak.expired(); });
        context->greeting.push_back(socket);
        auto timer = std::make_shared<asio::steady_timer>(context->io, std::chrono::seconds{context->limits.hello});
        timer->async_wait([socket](asio::error_code failure) {
            if (!failure) socket->close(failure);
        });
        auto hello = std::make_shared<std::array<std::byte, HelloSize>>();
        asio::async_read(*socket, asio::buffer(*hello), [this, socket, timer, hello](asio::error_code failure, size_t) {
            timer->cancel();
            if (failure) return;
            std::shared_ptr<TcpConnection> connection;
            if (greets(hello->data())) {
                Token token;
                std::memcpy(token.bytes.data(), hello->data() + 6, 16);
                if (auto found = context->expected.find(key(token)); found != context->expected.end()) {
                    connection = found->second.lock();
                    context->expected.erase(found);
                }
            }
            if (!connection || connection->status != Status::Connecting) {
                socket->close(failure);
                return;
            }
            connection->socket = std::move(*socket);
            std::memcpy(connection->hello.data(), Magic.data(), 4);
            put(connection->hello.data() + 4, Version, 2);
            asio::async_write(connection->socket, asio::buffer(connection->hello.data(), AckSize),
                              [connection](asio::error_code failure, size_t) {
                                  if (failure) return connection->shut(connection->describe(failure));
                                  connection->ready();
                              });
        });
    }

    std::string address() const override {
        const auto endpoint = context->acceptor.local_endpoint();
        return addressOf("tcp", endpoint.address().to_string(), endpoint.port());
    }

    std::shared_ptr<Peer::Connection> expect(const Token& token) override {
        auto& expected = context->expected;
        std::erase_if(expected, [](const auto& entry) { return entry.second.expired(); });
        if (expected.contains(key(token))) throw Error(Code::Refused, "the token is expected already");
        auto connection = track();
        expected.emplace(key(token), connection);
        return connection;
    }

    std::shared_ptr<Peer::Connection> connect(const std::string& address, const Token& token) override {
        const auto at = parse(address, "tcp");
        auto connection = track();
        std::memcpy(connection->hello.data(), Magic.data(), 4);
        put(connection->hello.data() + 4, Version, 2);
        std::memcpy(connection->hello.data() + 6, token.bytes.data(), 16);
        auto& resolver = connection->resolver.emplace(context->io);
        resolver.async_resolve(
            at.host, std::to_string(at.port),
            [connection, address](asio::error_code failure, tcp::resolver::results_type found) {
                if (connection->status == Status::Closed) return;
                if (failure) return connection->shut(std::format("cannot resolve {}: {}", address, failure.message()));
                asio::async_connect(
                    connection->socket, found, [connection, address](asio::error_code failure, const auto&) {
                        if (connection->status == Status::Closed) return;
                        if (failure)
                            return connection->shut(
                                std::format("cannot connect to {}: {}", address, failure.message()));
                        asio::async_write(
                            connection->socket, asio::buffer(connection->hello),
                            [connection](asio::error_code failure, size_t) {
                                if (failure) return connection->shut(connection->describe(failure));
                                asio::async_read(connection->socket, asio::buffer(connection->hello.data(), AckSize),
                                                 [connection](asio::error_code failure, size_t) {
                                                     if (connection->status == Status::Closed) return;
                                                     if (failure == asio::error::eof)
                                                         return connection->shut(
                                                             "refused: the token is not expected there");
                                                     if (failure)
                                                         return connection->shut(connection->describe(failure));
                                                     if (!greets(connection->hello.data()))
                                                         return connection->shut("not a fabric endpoint of protocol 2");
                                                     connection->ready();
                                                 });
                            });
                    });
            });
        return connection;
    }

    void serve() override { context->io.poll(); }

    void serve(std::chrono::microseconds wait) override {
        context->io.run_one_for(wait);
        context->io.poll();
    }
};

}

std::unique_ptr<Backend> tcpBackend(const std::string& listen, const Limits& limits) {
    return std::make_unique<TcpBackend>(listen, limits);
}

}
