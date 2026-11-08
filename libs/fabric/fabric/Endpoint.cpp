#include "Endpoint.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstring>
#include <deque>
#include <format>
#include <limits>
#include <optional>
#include <random>
#include <unordered_map>

#include <asio.hpp>

namespace Fabric {

namespace {

using tcp = asio::ip::tcp;
using Code = Error::Code;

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

void put(std::byte* out, uint64_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) out[i] = std::byte(value >> (8 * i));
}
uint64_t take(const std::byte* in, int bytes) {
    uint64_t value = 0;
    for (int i = 0; i < bytes; ++i) value |= uint64_t(in[i]) << (8 * i);
    return value;
}
bool greets(const std::byte* in) { return std::equal(Magic.begin(), Magic.end(), in) && take(in + 4, 2) == Version; }

std::exception_ptr error(Code code, std::string message) {
    return std::make_exception_ptr(Error(code, std::move(message)));
}

template<class T>
using Source = std::unique_ptr<Async::ResultSource<T>>;

template<class T>
Async::Result<T> failed(Code code, std::string message) {
    Async::ResultSource<T> source;
    source.fail(error(code, std::move(message)));
    return source.result();
}

std::string doesNotFit(uint64_t size, size_t room) {
    return std::format("a message of {} bytes does not fit {} bytes", size, room);
}

struct Address {
    std::string host;
    uint16_t port = 0;
};

Address parse(std::string_view address) {
    constexpr std::string_view Scheme = "tcp://";
    if (!address.starts_with(Scheme)) {
        if (address.find("://") != std::string_view::npos)
            throw Error(Code::Unsupported, std::format("'{}': only tcp:// is supported", address));
        throw Error(Code::Address, std::format("'{}' is not an address: tcp://host:port", address));
    }
    const auto rest = address.substr(Scheme.size());
    const auto colon = rest.rfind(':');
    Address result;
    auto host = colon == std::string_view::npos ? std::string_view{} : rest.substr(0, colon);
    if (host.size() > 1 && host.front() == '[' && host.back() == ']') host = host.substr(1, host.size() - 2);
    const auto port = colon == std::string_view::npos ? std::string_view{} : rest.substr(colon + 1);
    const auto [end, failure] = std::from_chars(port.data(), port.data() + port.size(), result.port);
    if (host.empty() || port.empty() || failure != std::errc{} || end != port.data() + port.size())
        throw Error(Code::Address, std::format("'{}' is not an address: tcp://host:port", address));
    result.host = host;
    return result;
}

std::string format(const asio::ip::address& host, uint16_t port) {
    return host.is_v6() ? std::format("tcp://[{}]:{}", host.to_string(), port)
                        : std::format("tcp://{}:{}", host.to_string(), port);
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
        std::span<const std::byte> bytes;
        uint64_t sent = 0;
        Source<void> done;
    };
    /// A receive waiting for its message: into the caller's buffer, or `owned` — into its own.
    struct Posted {
        std::span<std::byte> into;
        Source<size_t> done;
        Source<std::vector<std::byte>> owned;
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
    };

    std::shared_ptr<Context> context;
    tcp::socket socket{context->io};
    std::optional<tcp::resolver> resolver;
    Status status = Status::Connecting;
    std::string reason;
    std::array<std::byte, HelloSize> hello{};
    Stats stats;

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
    std::unordered_map<Tag, std::deque<Posted>> posted;
    std::unordered_map<Tag, Assembly> assembling;
    std::unordered_map<Tag, std::deque<std::vector<std::byte>>> held;
    uint64_t heldBytes = 0;

    explicit Connection(std::shared_ptr<Context> shared) : context(std::move(shared)) {}

    void shut(const std::string& why) {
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
        for (auto& [_, queue] : posted)
            for (auto& item : queue) fail(item, failure);
        posted.clear();
        for (auto it = assembling.begin(); it != assembling.end();)
            if (reading && it->first == tag)
                ++it;
            else {
                fail(it->second, failure);
                it = assembling.erase(it);
            }
        held.clear();
        heldBytes = 0;
    }

    static void fail(auto& item, const std::exception_ptr& failure) {
        if (item.done) item.done->fail(failure);
        if (item.owned) item.owned->fail(failure);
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
                return self->shut(std::format("a message of {} bytes is over the limit of {}", self->total,
                                              self->context->limits.message));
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
        if (auto queue = posted.find(tag); queue != posted.end() && !queue->second.empty()) {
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
                                     fail(found->second, self->closed());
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
        if (auto queue = posted.find(messageTag); queue != posted.end() && !queue->second.empty()) {
            auto item = std::move(queue->second.front());
            queue->second.pop_front();
            heldBytes -= assembly.total;
            deliver(std::move(assembly.storage), item);
            return resume();
        }
        held[messageTag].push_back(std::move(assembly.storage));
    }

    static void deliver(std::vector<std::byte> bytes, Posted& item) {
        if (item.owned) return void(item.owned->set(std::move(bytes)));
        if (bytes.size() > item.into.size())
            return void(item.done->fail(error(Code::DoesNotFit, doesNotFit(bytes.size(), item.into.size()))));
        std::memcpy(item.into.data(), bytes.data(), bytes.size());
        item.done->set(bytes.size());
    }

    Async::Result<void> send(Tag messageTag, std::span<const std::byte> bytes) {
        if (status == Status::Closed) return failed<void>(Code::Closed, reason);
        if (bytes.size() > context->limits.message)
            return failed<void>(Code::TooLarge, std::format("a message of {} bytes is over the limit of {}",
                                                            bytes.size(), context->limits.message));
        auto& queue = sending[messageTag];
        if (queue.empty()) turns.push_back(messageTag);
        auto& item = queue.emplace_back(Outgoing{bytes, 0, std::make_unique<Async::ResultSource<void>>()});
        auto result = item.done->result();
        write();
        return result;
    }

    void post(Tag messageTag, Posted item) {
        if (auto queue = held.find(messageTag); queue != held.end() && !queue->second.empty()) {
            auto bytes = std::move(queue->second.front());
            queue->second.pop_front();
            heldBytes -= bytes.size();
            deliver(std::move(bytes), item);
            return resume();
        }
        posted[messageTag].push_back(std::move(item));
        if (paused && tag == messageTag) resume();
    }

    Async::Result<size_t> receive(Tag messageTag, std::span<std::byte> into) {
        if (status == Status::Closed) return failed<size_t>(Code::Closed, reason);
        Posted item{into, std::make_unique<Async::ResultSource<size_t>>(), nullptr};
        auto result = item.done->result();
        post(messageTag, std::move(item));
        return result;
    }

    Async::Result<std::vector<std::byte>> receive(Tag messageTag) {
        if (status == Status::Closed) return failed<std::vector<std::byte>>(Code::Closed, reason);
        Posted item{{}, nullptr, std::make_unique<Async::ResultSource<std::vector<std::byte>>>()};
        auto result = item.owned->result();
        post(messageTag, std::move(item));
        return result;
    }

    void cancel(Tag messageTag) {
        auto queue = posted.find(messageTag);
        if (queue == posted.end()) return;
        auto items = std::move(queue->second);
        posted.erase(queue);
        const auto failure = error(Code::Cancelled, "cancelled");
        for (auto& item : items) fail(item, failure);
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
Peer::Stats Peer::stats() const {
    auto stats = connection_->stats;
    stats.held = connection_->heldBytes;
    return stats;
}
Async::Result<void> Peer::send(Tag tag, std::span<const std::byte> bytes) { return connection_->send(tag, bytes); }
Async::Result<size_t> Peer::receive(Tag tag, std::span<std::byte> into) { return connection_->receive(tag, into); }
Async::Result<std::vector<std::byte>> Peer::receive(Tag tag) { return connection_->receive(tag); }
void Peer::cancel(Tag tag) { connection_->cancel(tag); }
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
};

Endpoint::Endpoint(const std::string& listen, Limits limits) : impl_(std::make_unique<Impl>()) {
    auto& context = *impl_->context;
    context.limits = limits;
    const auto at = parse(listen);
    try {
        const tcp::endpoint endpoint{asio::ip::make_address(at.host), at.port};
        context.acceptor.open(endpoint.protocol());
        context.acceptor.set_option(tcp::acceptor::reuse_address(true));
        context.acceptor.bind(endpoint);
        context.acceptor.listen();
    } catch (const std::exception& failure) {
        throw Error(Code::Address, std::format("cannot listen on {}: {}", listen, failure.what()));
    }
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

std::string Endpoint::address() const {
    const auto endpoint = impl_->context->acceptor.local_endpoint();
    return format(endpoint.address(), endpoint.port());
}

Peer Endpoint::expect(const Token& token) {
    auto& expected = impl_->context->expected;
    std::erase_if(expected, [](const auto& entry) { return entry.second.expired(); });
    if (expected.contains(Impl::key(token))) throw Error(Code::Refused, "the token is expected already");
    auto connection = impl_->track();
    expected.emplace(Impl::key(token), connection);
    return Peer{connection};
}

Peer Endpoint::connect(const std::string& address, const Token& token) {
    const auto at = parse(address);
    auto connection = impl_->track();
    std::memcpy(connection->hello.data(), Magic.data(), 4);
    put(connection->hello.data() + 4, Version, 2);
    std::memcpy(connection->hello.data() + 6, token.bytes.data(), 16);
    auto& resolver = connection->resolver.emplace(impl_->context->io);
    resolver.async_resolve(
        at.host, std::to_string(at.port),
        [connection, address](asio::error_code failure, tcp::resolver::results_type found) {
            if (connection->status == Peer::Status::Closed) return;
            if (failure) return connection->shut(std::format("cannot resolve {}: {}", address, failure.message()));
            asio::async_connect(
                connection->socket, found, [connection, address](asio::error_code failure, const auto&) {
                    if (connection->status == Peer::Status::Closed) return;
                    if (failure)
                        return connection->shut(std::format("cannot connect to {}: {}", address, failure.message()));
                    asio::async_write(connection->socket, asio::buffer(connection->hello),
                                      [connection](asio::error_code failure, size_t) {
                                          if (failure) return connection->shut(connection->describe(failure));
                                          asio::async_read(
                                              connection->socket, asio::buffer(connection->hello.data(), AckSize),
                                              [connection](asio::error_code failure, size_t) {
                                                  if (connection->status == Peer::Status::Closed) return;
                                                  if (failure == asio::error::eof)
                                                      return connection->shut(
                                                          "refused: the token is not expected there");
                                                  if (failure) return connection->shut(connection->describe(failure));
                                                  if (!greets(connection->hello.data()))
                                                      return connection->shut("not a fabric endpoint of protocol 2");
                                                  connection->ready();
                                              });
                                      });
                });
        });
    return Peer{connection};
}

void Endpoint::serve() { impl_->context->io.poll(); }

void Endpoint::serve(std::chrono::microseconds wait) {
    impl_->context->io.run_one_for(wait);
    impl_->context->io.poll();
}

}
