#include "Endpoint.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <deque>
#include <format>
#include <limits>
#include <optional>
#include <random>
#include <unordered_map>
#include <vector>

#include <asio.hpp>
#include <lattice-tools/Exception.hpp>

namespace Fabric {

namespace {

using Error = Lattice::Exception<Endpoint>;
using tcp = asio::ip::tcp;

// Hello: magic, version, token; the answer: magic, version. A frame: tag, size, payload.
constexpr std::array<std::byte, 4> Magic{std::byte{'L'}, std::byte{'F'}, std::byte{'A'}, std::byte{'B'}};
constexpr uint16_t Version = 1;
constexpr size_t HelloSize = 4 + 2 + 16;
constexpr size_t AckSize = 4 + 2;
constexpr size_t HeaderSize = 16;
constexpr size_t DiscardChunk = 64 << 10;

// asio's transfer_all asks the kernel for 64 KiB at a time; a message is asked for whole.
size_t whole(const asio::error_code& error, size_t) { return error ? 0 : std::numeric_limits<size_t>::max(); }

void put(std::byte* out, uint64_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) out[i] = std::byte(value >> (8 * i));
}
uint64_t take(const std::byte* in, int bytes) {
    uint64_t value = 0;
    for (int i = 0; i < bytes; ++i) value |= uint64_t(in[i]) << (8 * i);
    return value;
}
bool greets(const std::byte* in) { return std::equal(Magic.begin(), Magic.end(), in) && take(in + 4, 2) == Version; }

template<class T>
using Source = std::unique_ptr<Async::ResultSource<T>>;

template<class T>
Async::Result<T> failed(const std::string& reason) {
    Async::ResultSource<T> source;
    source.fail(std::make_exception_ptr(Error("{}", reason)));
    return source.result();
}

void deliver(std::span<const std::byte> bytes, std::span<std::byte> into, Async::ResultSource<size_t>& done) {
    if (bytes.size() > into.size()) {
        done.fail(
            std::make_exception_ptr(Error("a message of {} bytes does not fit {} bytes", bytes.size(), into.size())));
        return;
    }
    std::memcpy(into.data(), bytes.data(), bytes.size());
    done.set(bytes.size());
}

}

/// What the endpoint and its connections share; handlers run only inside `io`.
struct Context {
    Limits limits;
    asio::io_context io;
    asio::executor_work_guard<asio::io_context::executor_type> work = asio::make_work_guard(io);
    tcp::acceptor acceptor{io};
    std::unordered_map<std::string, std::weak_ptr<Peer::Connection>> expected;
    std::vector<std::weak_ptr<Peer::Connection>> connections;
    std::vector<std::weak_ptr<tcp::socket>> greeting;
};

struct Peer::Connection : std::enable_shared_from_this<Connection> {
    struct Outgoing {
        std::array<std::byte, HeaderSize> header;
        std::span<const std::byte> bytes;
        Source<void> done;
    };
    struct Posted {
        std::span<std::byte> into;
        Source<size_t> done;
    };

    std::shared_ptr<Context> context;
    tcp::socket socket{context->io};
    std::optional<tcp::resolver> resolver;
    Status status = Status::Connecting;
    std::string reason;
    std::array<std::byte, HelloSize> hello{};

    std::deque<Outgoing> outgoing;
    bool writing = false;

    std::array<std::byte, HeaderSize> header{};
    Tag tag = 0;
    uint64_t size = 0;
    bool paused = false;
    std::optional<Posted> reading;
    std::vector<std::byte> buffer;
    std::unordered_map<Tag, std::deque<Posted>> posted;
    std::unordered_map<Tag, std::deque<std::vector<std::byte>>> held;
    uint64_t heldBytes = 0;

    explicit Connection(std::shared_ptr<Context> shared) : context(std::move(shared)) {}

    void shut(const std::string& why) {
        if (status == Status::Closed) return;
        status = Status::Closed;
        reason = why;
        asio::error_code ignored;
        socket.close(ignored);
        if (resolver) resolver->cancel();
        // An operation in flight still owns its caller's buffer: its handler fails it.
        auto error = std::make_exception_ptr(Error("{}", reason));
        for (size_t i = writing ? 1 : 0; i < outgoing.size(); ++i) outgoing[i].done->fail(error);
        outgoing.erase(outgoing.begin() + (writing ? 1 : 0), outgoing.end());
        for (auto& [_, queue] : posted)
            for (auto& item : queue) item.done->fail(error);
        posted.clear();
        held.clear();
        heldBytes = 0;
    }

    std::string describe(const asio::error_code& error) const {
        if (error == asio::error::eof) return "the peer closed the connection";
        return error.message();
    }

    void ready() {
        status = Status::Ready;
        asio::error_code ignored;
        socket.set_option(tcp::no_delay(true), ignored);
        readHeader();
        write();
    }

    void write() {
        if (writing || outgoing.empty() || status != Status::Ready) return;
        writing = true;
        auto& front = outgoing.front();
        std::array<asio::const_buffer, 2> buffers{asio::buffer(front.header),
                                                  asio::buffer(front.bytes.data(), front.bytes.size())};
        asio::async_write(socket, buffers, whole, [self = shared_from_this()](asio::error_code error, size_t) {
            self->writing = false;
            auto item = std::move(self->outgoing.front());
            self->outgoing.pop_front();
            if (error) {
                self->shut(self->describe(error));
                item.done->fail(std::make_exception_ptr(Error("{}", self->reason)));
                return;
            }
            self->write();
            item.done->set();
        });
    }

    void readHeader() {
        asio::async_read(socket, asio::buffer(header), [self = shared_from_this()](asio::error_code error, size_t) {
            if (error) return self->shut(self->describe(error));
            self->tag = take(self->header.data(), 8);
            self->size = take(self->header.data() + 8, 8);
            if (self->size > self->context->limits.message)
                return self->shut(std::format("a message of {} bytes is over the limit of {}", self->size,
                                              self->context->limits.message));
            self->dispatch();
        });
    }

    // The header is read: into a posted receive, into a held buffer or, without room, later.
    void dispatch() {
        if (auto queue = posted.find(tag); queue != posted.end() && !queue->second.empty()) {
            auto item = std::move(queue->second.front());
            queue->second.pop_front();
            if (size > item.into.size()) {
                item.done->fail(std::make_exception_ptr(
                    Error("a message of {} bytes does not fit {} bytes", size, item.into.size())));
                return discard(size);
            }
            return readInto(std::move(item));
        }
        if (heldBytes > 0 && heldBytes + size > context->limits.unexpected) {
            paused = true;
            return;
        }
        readHeld();
    }

    void resume() {
        if (!paused || status == Status::Closed) return;
        paused = false;
        dispatch();
    }

    void readInto(Posted item) {
        reading.emplace(std::move(item));
        asio::async_read(socket, asio::buffer(reading->into.data(), size), whole,
                         [self = shared_from_this(), bytes = size](asio::error_code error, size_t) {
                             auto item = std::move(*self->reading);
                             self->reading.reset();
                             if (error) {
                                 self->shut(self->describe(error));
                                 item.done->fail(std::make_exception_ptr(Error("{}", self->reason)));
                                 return;
                             }
                             self->readHeader();
                             item.done->set(bytes);
                         });
    }

    void readHeld() {
        buffer.resize(size);
        asio::async_read(
            socket, asio::buffer(buffer), whole, [self = shared_from_this()](asio::error_code error, size_t) {
                if (error) return self->shut(self->describe(error));
                auto bytes = std::move(self->buffer);
                const auto tag = self->tag;
                self->buffer = {};
                self->readHeader();
                // A receive posted while the message was being read takes it at once.
                if (auto queue = self->posted.find(tag); queue != self->posted.end() && !queue->second.empty()) {
                    auto item = std::move(queue->second.front());
                    queue->second.pop_front();
                    deliver(bytes, item.into, *item.done);
                    return;
                }
                self->heldBytes += bytes.size();
                self->held[tag].push_back(std::move(bytes));
            });
    }

    void discard(uint64_t left) {
        if (left == 0) return readHeader();
        buffer.resize(std::min<uint64_t>(left, DiscardChunk));
        asio::async_read(socket, asio::buffer(buffer),
                         [self = shared_from_this(), left](asio::error_code error, size_t read) {
                             if (error) return self->shut(self->describe(error));
                             self->discard(left - read);
                         });
    }

    Async::Result<void> send(Tag messageTag, std::span<const std::byte> bytes) {
        if (status == Status::Closed) return failed<void>(reason);
        if (bytes.size() > context->limits.message)
            return failed<void>(
                std::format("a message of {} bytes is over the limit of {}", bytes.size(), context->limits.message));
        auto& item = outgoing.emplace_back(Outgoing{{}, bytes, std::make_unique<Async::ResultSource<void>>()});
        put(item.header.data(), messageTag, 8);
        put(item.header.data() + 8, bytes.size(), 8);
        auto result = item.done->result();
        write();
        return result;
    }

    Async::Result<size_t> receive(Tag messageTag, std::span<std::byte> into) {
        if (status == Status::Closed) return failed<size_t>(reason);
        if (auto queue = held.find(messageTag); queue != held.end() && !queue->second.empty()) {
            auto bytes = std::move(queue->second.front());
            queue->second.pop_front();
            heldBytes -= bytes.size();
            Async::ResultSource<size_t> source;
            deliver(bytes, into, source);
            resume();
            return source.result();
        }
        auto& item = posted[messageTag].emplace_back(Posted{into, std::make_unique<Async::ResultSource<size_t>>()});
        auto result = item.done->result();
        if (paused && tag == messageTag) resume();
        return result;
    }
};

Token Token::random() {
    std::random_device device;
    Token token;
    for (size_t i = 0; i < token.bytes.size(); i += 4) put(token.bytes.data() + i, device(), 4);
    return token;
}

Peer::Peer(std::shared_ptr<Connection> connection) : connection_(std::move(connection)) {}
Peer::Peer(Peer&&) noexcept = default;
Peer& Peer::operator=(Peer&& other) noexcept {
    if (this != &other) {
        close();
        connection_ = std::move(other.connection_);
    }
    return *this;
}
Peer::~Peer() { close(); }

Peer::Status Peer::status() const { return connection_->status; }
const std::string& Peer::reason() const { return connection_->reason; }
Async::Result<void> Peer::send(Tag tag, std::span<const std::byte> bytes) { return connection_->send(tag, bytes); }
Async::Result<size_t> Peer::receive(Tag tag, std::span<std::byte> into) { return connection_->receive(tag, into); }
void Peer::close() {
    if (connection_) connection_->shut("closed by its owner");
}

struct Endpoint::Impl {
    std::shared_ptr<Context> context = std::make_shared<Context>();

    static std::string key(const Token& token) { return {reinterpret_cast<const char*>(token.bytes.data()), 16}; }

    std::shared_ptr<Peer::Connection> track() {
        std::erase_if(context->connections, [](const auto& weak) { return weak.expired(); });
        auto connection = std::make_shared<Peer::Connection>(context);
        context->connections.push_back(connection);
        return connection;
    }

    void accept() {
        context->acceptor.async_accept([this](asio::error_code error, tcp::socket socket) {
            if (error == asio::error::operation_aborted) return;
            if (!error) greet(std::make_shared<tcp::socket>(std::move(socket)));
            accept();
        });
    }

    // An incoming connection: until it presents an expected token, it is no one's peer.
    void greet(std::shared_ptr<tcp::socket> socket) {
        std::erase_if(context->greeting, [](const auto& weak) { return weak.expired(); });
        context->greeting.push_back(socket);
        auto timer = std::make_shared<asio::steady_timer>(context->io, std::chrono::seconds{context->limits.hello});
        timer->async_wait([socket](asio::error_code error) {
            if (!error) socket->close(error);
        });
        auto hello = std::make_shared<std::array<std::byte, HelloSize>>();
        asio::async_read(*socket, asio::buffer(*hello), [this, socket, timer, hello](asio::error_code error, size_t) {
            timer->cancel();
            if (error) return;
            std::shared_ptr<Peer::Connection> connection;
            if (greets(hello->data())) {
                Token token;
                std::memcpy(token.bytes.data(), hello->data() + 6, 16);
                if (auto found = context->expected.find(key(token)); found != context->expected.end()) {
                    connection = found->second.lock();
                    context->expected.erase(found);
                }
            }
            if (!connection || connection->status != Peer::Status::Connecting) {
                socket->close(error);
                return;
            }
            connection->socket = std::move(*socket);
            std::memcpy(connection->hello.data(), Magic.data(), 4);
            put(connection->hello.data() + 4, Version, 2);
            asio::async_write(connection->socket, asio::buffer(connection->hello.data(), AckSize),
                              [connection](asio::error_code error, size_t) {
                                  if (error) return connection->shut(connection->describe(error));
                                  connection->ready();
                              });
        });
    }
};

Endpoint::Endpoint(const std::string& host, uint16_t port, Limits limits) : impl_(std::make_unique<Impl>()) {
    auto& context = *impl_->context;
    context.limits = limits;
    try {
        const tcp::endpoint at{asio::ip::make_address(host), port};
        context.acceptor.open(at.protocol());
        context.acceptor.set_option(tcp::acceptor::reuse_address(true));
        context.acceptor.bind(at);
        context.acceptor.listen();
    } catch (const std::exception& error) { throw Error("cannot listen on {}:{}: {}", host, port, error.what()); }
    impl_->accept();
}

Endpoint::~Endpoint() {
    auto& context = *impl_->context;
    asio::error_code ignored;
    context.acceptor.close(ignored);
    for (auto& weak : context.greeting)
        if (auto socket = weak.lock()) socket->close(ignored);
    for (auto& weak : context.connections)
        if (auto connection = weak.lock()) connection->shut("the endpoint is closed");
    // Every handler finishes: operations in flight release their caller's buffers.
    context.work.reset();
    context.io.restart();
    context.io.run();
}

uint16_t Endpoint::port() const { return impl_->context->acceptor.local_endpoint().port(); }

Peer Endpoint::expect(const Token& token) {
    auto& expected = impl_->context->expected;
    std::erase_if(expected, [](const auto& entry) { return entry.second.expired(); });
    if (expected.contains(Impl::key(token))) throw Error("the token is expected already");
    auto connection = impl_->track();
    expected.emplace(Impl::key(token), connection);
    return Peer{connection};
}

Peer Endpoint::connect(const std::string& host, uint16_t port, const Token& token) {
    auto connection = impl_->track();
    std::memcpy(connection->hello.data(), Magic.data(), 4);
    put(connection->hello.data() + 4, Version, 2);
    std::memcpy(connection->hello.data() + 6, token.bytes.data(), 16);
    auto& resolver = connection->resolver.emplace(impl_->context->io);
    resolver.async_resolve(
        host, std::to_string(port),
        [connection, host, port](asio::error_code error, tcp::resolver::results_type found) {
            if (connection->status == Peer::Status::Closed) return;
            if (error) return connection->shut(std::format("cannot resolve {}: {}", host, error.message()));
            asio::async_connect(
                connection->socket, found, [connection, host, port](asio::error_code error, const auto&) {
                    if (connection->status == Peer::Status::Closed) return;
                    if (error)
                        return connection->shut(
                            std::format("cannot connect to {}:{}: {}", host, port, error.message()));
                    asio::async_write(connection->socket, asio::buffer(connection->hello),
                                      [connection](asio::error_code error, size_t) {
                                          if (error) return connection->shut(connection->describe(error));
                                          asio::async_read(
                                              connection->socket, asio::buffer(connection->hello.data(), AckSize),
                                              [connection](asio::error_code error, size_t) {
                                                  if (connection->status == Peer::Status::Closed) return;
                                                  if (error == asio::error::eof)
                                                      return connection->shut(
                                                          "refused: the token is not expected there");
                                                  if (error) return connection->shut(connection->describe(error));
                                                  if (!greets(connection->hello.data()))
                                                      return connection->shut("not a fabric endpoint of protocol 1");
                                                  connection->ready();
                                              });
                                      });
                });
        });
    return Peer{connection};
}

void Endpoint::serve() { impl_->context->io.poll(); }

}
