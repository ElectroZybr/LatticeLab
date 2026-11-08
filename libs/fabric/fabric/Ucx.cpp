#include "Backend.hpp"

// The UCX backend: Linux with a system UCX (InfiniBand, RoCE, shared memory, TCP). Messages are
// UCX active messages bound to their endpoint: a rendezvous message is read straight into the
// receive's buffer and waits at the sender until a receive takes it.

namespace Fabric {

#ifndef FABRIC_UCX

std::unique_ptr<Backend> ucxBackend(const std::string& listen, const Limits&) {
    throw Error(Error::Code::Unsupported, std::format("'{}': this build carries no UCX", listen));
}

#else
}

#include <arpa/inet.h>
#include <array>
#include <chrono>
#include <deque>
#include <map>
#include <netdb.h>
#include <thread>
#include <unordered_map>
#include <variant>

#include <ucp/api/ucp.h>

namespace Fabric {

namespace {

using namespace Detail;
using Status = Peer::Status;
using Clock = std::chrono::steady_clock;

// Active message ids. Hello and its answer: magic, version, token (the answer — without it);
// data: the tag and the sequence number of the message in its connection.
constexpr unsigned HelloId = 1, AckId = 2, DataId = 3;
constexpr std::array<std::byte, 4> Magic{std::byte{'L'}, std::byte{'F'}, std::byte{'U'}, std::byte{'X'}};
constexpr uint16_t Version = 1;
constexpr size_t HelloSize = 4 + 2 + 16;
constexpr size_t DataHeaderSize = 16;

bool greets(const std::byte* in, size_t size) {
    return size >= 6 && std::equal(Magic.begin(), Magic.end(), in) && take(in + 4, 2) == Version;
}

std::string describe(ucs_status_t status) { return ucs_status_string(status); }

struct UcxBackend;

/// A message announced by its header: eager data in memory, or a rendezvous descriptor.
struct Arrival {
    Tag tag = 0;
    void* data = nullptr;
    size_t length = 0;
    bool rndv = false;
};

struct UcxConnection : Peer::Connection, std::enable_shared_from_this<UcxConnection> {
    struct Queued {
        Tag tag;
        std::span<const std::byte> bytes;
        Source<void> done;
    };

    UcxBackend& backend;
    ucp_ep_h ep = nullptr;
    std::deque<Queued> queued;
    uint64_t nextSeq = 0;
    uint64_t expectedSeq = 0;
    std::map<uint64_t, Arrival> early;
    std::unordered_map<Tag, std::deque<Posted>> waiting;
    std::unordered_map<Tag, std::deque<Arrival>> held_;
    uint64_t heldBytes = 0;

    explicit UcxConnection(UcxBackend& owner) : backend(owner) {}

    uint64_t held() const override { return heldBytes; }
    void shut(const std::string& why) override;
    Async::Result<void> send(Tag tag, std::span<const std::byte> bytes) override;
    Async::Result<size_t> receive(Tag tag, std::span<std::byte> into) override;
    Async::Result<std::vector<std::byte>> receive(Tag tag) override;
    void cancel(Tag tag) override;

    void ready();
    void issue(Queued item);
    void arrive(uint64_t seq, Arrival arrival);
    void accept(Arrival arrival);
    void start(Arrival arrival, Posted item);
    void post(Tag tag, Posted item);
};

/// What a request carries to its completion.
struct Sending {
    std::shared_ptr<UcxConnection> connection;
    Source<void> done;
    size_t size = 0;
    void* request = nullptr;
};
struct Receiving {
    std::shared_ptr<UcxConnection> connection;
    Posted item;
    std::vector<std::byte> storage;
    size_t size = 0;
    void* request = nullptr;
};

// UCX callbacks only record what happened; it is handled after the worker's progress.
struct HelloEvent {
    ucp_ep_h ep;
    std::vector<std::byte> header;
};
struct AckEvent {
    ucp_ep_h ep;
    std::vector<std::byte> header;
};
struct DataEvent {
    ucp_ep_h ep;
    Tag tag;
    uint64_t seq;
    Arrival arrival;
};
struct EpErrorEvent {
    ucp_ep_h ep;
    ucs_status_t status;
};
struct SendEvent {
    Sending* state;
    ucs_status_t status;
};
struct ReceiveEvent {
    Receiving* state;
    ucs_status_t status;
};
using Event = std::variant<HelloEvent, AckEvent, DataEvent, EpErrorEvent, SendEvent, ReceiveEvent>;

struct UcxBackend : Backend {
    Limits limits;
    ucp_context_h context = nullptr;
    ucp_worker_h worker = nullptr;
    ucp_listener_h listener = nullptr;
    std::deque<Event> events;
    std::unordered_map<std::string, std::weak_ptr<UcxConnection>> expected;
    std::vector<std::weak_ptr<UcxConnection>> connections;
    std::unordered_map<ucp_ep_h, std::weak_ptr<UcxConnection>> byEp;
    /// Incoming endpoints that have not presented a token yet.
    std::unordered_map<ucp_ep_h, Clock::time_point> greeting;
    std::vector<void*> closing;
    size_t inFlight = 0;

    static std::string key(const Token& token) { return {reinterpret_cast<const char*>(token.bytes.data()), 16}; }

    UcxBackend(const std::string& listen, const Limits& given) : limits(given) {
        const auto at = parse(listen, "ucx");
        ucp_params_t params{};
        params.field_mask = UCP_PARAM_FIELD_FEATURES;
        // No UCP_FEATURE_WAKEUP: it leaves out transports without events — shared memory among them.
        params.features = UCP_FEATURE_AM;
        require(ucp_init(&params, nullptr, &context), "UCX init");
        ucp_worker_params_t workerParams{};
        workerParams.field_mask = UCP_WORKER_PARAM_FIELD_THREAD_MODE;
        workerParams.thread_mode = UCS_THREAD_MODE_SINGLE;
        require(ucp_worker_create(context, &workerParams, &worker), "UCX worker");
        handle(HelloId, onHello, 0);
        handle(AckId, onAck, 0);
        handle(DataId, onData, UCP_AM_FLAG_PERSISTENT_DATA);

        sockaddr_storage address{};
        socklen_t length = 0;
        resolve(at, address, length, listen);
        ucp_listener_params_t listenerParams{};
        listenerParams.field_mask = UCP_LISTENER_PARAM_FIELD_SOCK_ADDR | UCP_LISTENER_PARAM_FIELD_CONN_HANDLER;
        listenerParams.sockaddr = {reinterpret_cast<const sockaddr*>(&address), length};
        listenerParams.conn_handler = {onConnection, this};
        if (const auto status = ucp_listener_create(worker, &listenerParams, &listener); status != UCS_OK) {
            destroy();
            throw Error(Code::Address, std::format("cannot listen on {}: {}", listen, describe(status)));
        }
    }

    ~UcxBackend() override {
        for (auto& weak : connections)
            if (auto connection = weak.lock()) connection->shut("the endpoint is closed");
        for (auto& [ep, _] : greeting) close(ep);
        greeting.clear();
        // Every request finishes: operations in flight release their caller's buffers.
        const auto until = Clock::now() + std::chrono::seconds{5};
        while ((inFlight > 0 || !closing.empty()) && Clock::now() < until) progress();
        destroy();
    }

    void destroy() {
        if (listener) ucp_listener_destroy(listener);
        if (worker) ucp_worker_destroy(worker);
        if (context) ucp_cleanup(context);
        listener = nullptr;
        worker = nullptr;
        context = nullptr;
    }

    void require(ucs_status_t status, const char* what) {
        if (status == UCS_OK) return;
        destroy();
        throw Error(Code::Unsupported, std::format("{}: {}", what, describe(status)));
    }

    void handle(unsigned id, ucp_am_recv_callback_t callback, uint32_t flags) {
        ucp_am_handler_param_t handler{};
        handler.field_mask = UCP_AM_HANDLER_PARAM_FIELD_ID | UCP_AM_HANDLER_PARAM_FIELD_CB |
                             UCP_AM_HANDLER_PARAM_FIELD_ARG | UCP_AM_HANDLER_PARAM_FIELD_FLAGS;
        handler.id = id;
        handler.cb = callback;
        handler.arg = this;
        handler.flags = flags;
        require(ucp_worker_set_am_recv_handler(worker, &handler), "UCX active messages");
    }

    static void resolve(const Address& at, sockaddr_storage& address, socklen_t& length, const std::string& text) {
        addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_flags = AI_NUMERICSERV;
        addrinfo* found = nullptr;
        const auto port = std::to_string(at.port);
        if (const auto failure = getaddrinfo(at.host.c_str(), port.c_str(), &hints, &found); failure != 0)
            throw Error(Code::Address, std::format("cannot resolve {}: {}", text, gai_strerror(failure)));
        std::memcpy(&address, found->ai_addr, found->ai_addrlen);
        length = found->ai_addrlen;
        freeaddrinfo(found);
    }

    static ucp_ep_h* epOf(const ucp_am_recv_param_t* param) {
        return (param->recv_attr & UCP_AM_RECV_ATTR_FIELD_REPLY_EP) ? const_cast<ucp_ep_h*>(&param->reply_ep) : nullptr;
    }

    static ucs_status_t onHello(void* arg, const void* header, size_t size, void*, size_t,
                                const ucp_am_recv_param_t* param) {
        if (auto* ep = epOf(param)) {
            const auto* bytes = static_cast<const std::byte*>(header);
            static_cast<UcxBackend*>(arg)->events.push_back(HelloEvent{*ep, {bytes, bytes + size}});
        }
        return UCS_OK;
    }

    static ucs_status_t onAck(void* arg, const void* header, size_t size, void*, size_t,
                              const ucp_am_recv_param_t* param) {
        if (auto* ep = epOf(param)) {
            const auto* bytes = static_cast<const std::byte*>(header);
            static_cast<UcxBackend*>(arg)->events.push_back(AckEvent{*ep, {bytes, bytes + size}});
        }
        return UCS_OK;
    }

    static ucs_status_t onData(void* arg, const void* header, size_t size, void* data, size_t length,
                               const ucp_am_recv_param_t* param) {
        auto* ep = epOf(param);
        if (!ep || size != DataHeaderSize) return UCS_OK;
        const auto* bytes = static_cast<const std::byte*>(header);
        const bool rndv = param->recv_attr & UCP_AM_RECV_ATTR_FLAG_RNDV;
        static_cast<UcxBackend*>(arg)->events.push_back(
            DataEvent{*ep, take(bytes, 8), take(bytes + 8, 8), Arrival{take(bytes, 8), data, length, rndv}});
        // Kept: eager data persists, a rendezvous descriptor waits for a receive.
        return UCS_INPROGRESS;
    }

    static void onConnection(ucp_conn_request_h request, void* arg) {
        auto& self = *static_cast<UcxBackend*>(arg);
        ucp_ep_params_t params{};
        params.field_mask =
            UCP_EP_PARAM_FIELD_CONN_REQUEST | UCP_EP_PARAM_FIELD_ERR_HANDLER | UCP_EP_PARAM_FIELD_ERR_HANDLING_MODE;
        params.conn_request = request;
        // PEER: a lost peer fails what waits. This UCX gives shared memory no such guarantee and takes TCP
        // between two processes of one machine; InfiniBand and RoCE keep it.
        params.err_mode = UCP_ERR_HANDLING_MODE_PEER;
        params.err_handler = {onEpError, &self};
        ucp_ep_h ep = nullptr;
        if (ucp_ep_create(self.worker, &params, &ep) == UCS_OK)
            self.greeting.emplace(ep, Clock::now() + std::chrono::seconds{self.limits.hello});
    }

    static void onEpError(void* arg, ucp_ep_h ep, ucs_status_t status) {
        static_cast<UcxBackend*>(arg)->events.push_back(EpErrorEvent{ep, status});
    }

    static void onSent(void*, ucs_status_t status, void* user) {
        auto* state = static_cast<Sending*>(user);
        state->connection->backend.events.push_back(SendEvent{state, status});
    }

    static void onReceived(void*, ucs_status_t status, size_t, void* user) {
        auto* state = static_cast<Receiving*>(user);
        state->connection->backend.events.push_back(ReceiveEvent{state, status});
    }

    void close(ucp_ep_h ep) {
        ucp_request_param_t params{};
        params.op_attr_mask = UCP_OP_ATTR_FIELD_FLAGS;
        params.flags = UCP_EP_CLOSE_FLAG_FORCE;
        auto* request = ucp_ep_close_nbx(ep, &params);
        if (request && !UCS_PTR_IS_ERR(request)) closing.push_back(request);
    }

    std::shared_ptr<UcxConnection> connectionOf(ucp_ep_h ep) {
        const auto found = byEp.find(ep);
        return found == byEp.end() ? nullptr : found->second.lock();
    }

    std::shared_ptr<UcxConnection> track() {
        std::erase_if(connections, [](const auto& weak) { return weak.expired(); });
        auto connection = std::make_shared<UcxConnection>(*this);
        connections.push_back(connection);
        return connection;
    }

    /// True when anything happened.
    bool progress() {
        bool happened = false;
        while (ucp_worker_progress(worker) != 0) happened = true;
        std::erase_if(closing, [](void* request) {
            if (ucp_request_check_status(request) == UCS_INPROGRESS) return false;
            ucp_request_free(request);
            return true;
        });
        happened |= !events.empty();
        while (!events.empty()) {
            auto event = std::move(events.front());
            events.pop_front();
            std::visit([this](auto& happened) { on(happened); }, event);
        }
        const auto now = Clock::now();
        for (auto it = greeting.begin(); it != greeting.end();)
            if (now > it->second) {
                close(it->first);
                it = greeting.erase(it);
            } else
                ++it;
        return happened;
    }

    // An incoming endpoint presents its token: it becomes the expected connection, or it closes.
    void on(HelloEvent& hello) {
        const auto pending = greeting.find(hello.ep);
        if (pending == greeting.end()) return;
        greeting.erase(pending);
        std::shared_ptr<UcxConnection> connection;
        if (hello.header.size() == HelloSize && greets(hello.header.data(), hello.header.size())) {
            Token token;
            std::memcpy(token.bytes.data(), hello.header.data() + 6, 16);
            if (auto found = expected.find(key(token)); found != expected.end()) {
                connection = found->second.lock();
                expected.erase(found);
            }
        }
        if (!connection || connection->status != Status::Connecting) return close(hello.ep);
        connection->ep = hello.ep;
        byEp[hello.ep] = connection;
        std::array<std::byte, 6> answer{};
        std::memcpy(answer.data(), Magic.data(), 4);
        put(answer.data() + 4, Version, 2);
        sendControl(hello.ep, AckId, answer);
        connection->ready();
    }

    void on(AckEvent& ack) {
        auto connection = connectionOf(ack.ep);
        if (!connection || connection->status != Status::Connecting) return;
        if (!greets(ack.header.data(), ack.header.size()))
            return connection->shut("not a fabric endpoint of ucx protocol 1");
        connection->ready();
    }

    void on(DataEvent& data) {
        auto connection = connectionOf(data.ep);
        if (!connection || connection->status != Status::Ready) return ucp_am_data_release(worker, data.arrival.data);
        connection->arrive(data.seq, data.arrival);
    }

    void on(EpErrorEvent& failure) {
        if (greeting.erase(failure.ep)) return close(failure.ep);
        if (auto connection = connectionOf(failure.ep))
            connection->shut(connection->status == Status::Connecting ? "refused: " + describe(failure.status)
                                                                      : describe(failure.status));
    }

    void on(SendEvent& sent) {
        std::unique_ptr<Sending> state{sent.state};
        --inFlight;
        ucp_request_free(state->request);
        auto& connection = *state->connection;
        if (sent.status != UCS_OK) {
            connection.shut(describe(sent.status));
            return void(state->done->fail(error(Code::Closed, connection.reason)));
        }
        connection.stats.bytesSent += state->size;
        ++connection.stats.messagesSent;
        state->done->set();
    }

    void on(ReceiveEvent& received) {
        std::unique_ptr<Receiving> state{received.state};
        --inFlight;
        ucp_request_free(state->request);
        finish(*state, received.status);
    }

    void finish(Receiving& state, ucs_status_t status) {
        auto& connection = *state.connection;
        if (status != UCS_OK) {
            connection.shut(describe(status));
            return state.item.fail(error(Code::Closed, connection.reason));
        }
        connection.stats.bytesReceived += state.size;
        ++connection.stats.messagesReceived;
        if (state.item.owned) return void(state.item.owned->set(std::move(state.storage)));
        state.item.done->set(state.size);
    }

    void sendControl(ucp_ep_h ep, unsigned id, std::span<const std::byte> header) {
        ucp_request_param_t params{};
        params.op_attr_mask = UCP_OP_ATTR_FIELD_FLAGS;
        params.flags = UCP_AM_SEND_FLAG_REPLY | UCP_AM_SEND_FLAG_COPY_HEADER;
        auto* request = ucp_am_send_nbx(ep, id, header.data(), header.size(), nullptr, 0, &params);
        // Freed now, released by UCX once sent: the header is copied, there is no data.
        if (request && !UCS_PTR_IS_ERR(request)) ucp_request_free(request);
    }

    std::string address() const override {
        ucp_listener_attr_t attr{};
        attr.field_mask = UCP_LISTENER_ATTR_FIELD_SOCKADDR;
        ucp_listener_query(listener, &attr);
        char host[INET6_ADDRSTRLEN]{};
        uint16_t port = 0;
        if (attr.sockaddr.ss_family == AF_INET6) {
            const auto& at = reinterpret_cast<const sockaddr_in6&>(attr.sockaddr);
            inet_ntop(AF_INET6, &at.sin6_addr, host, sizeof host);
            port = ntohs(at.sin6_port);
        } else {
            const auto& at = reinterpret_cast<const sockaddr_in&>(attr.sockaddr);
            inet_ntop(AF_INET, &at.sin_addr, host, sizeof host);
            port = ntohs(at.sin_port);
        }
        return addressOf("ucx", host, port);
    }

    std::shared_ptr<Peer::Connection> expect(const Token& token) override {
        std::erase_if(expected, [](const auto& entry) { return entry.second.expired(); });
        if (expected.contains(key(token))) throw Error(Code::Refused, "the token is expected already");
        auto connection = track();
        expected.emplace(key(token), connection);
        return connection;
    }

    std::shared_ptr<Peer::Connection> connect(const std::string& text, const Token& token) override {
        const auto at = parse(text, "ucx");
        sockaddr_storage address{};
        socklen_t length = 0;
        resolve(at, address, length, text);
        auto connection = track();
        ucp_ep_params_t params{};
        params.field_mask = UCP_EP_PARAM_FIELD_FLAGS | UCP_EP_PARAM_FIELD_SOCK_ADDR | UCP_EP_PARAM_FIELD_ERR_HANDLER |
                            UCP_EP_PARAM_FIELD_ERR_HANDLING_MODE;
        params.flags = UCP_EP_PARAMS_FLAGS_CLIENT_SERVER;
        params.sockaddr = {reinterpret_cast<const sockaddr*>(&address), length};
        params.err_mode = UCP_ERR_HANDLING_MODE_PEER;
        params.err_handler = {onEpError, this};
        if (const auto status = ucp_ep_create(worker, &params, &connection->ep); status != UCS_OK) {
            connection->ep = nullptr;
            connection->shut(std::format("cannot connect to {}: {}", text, describe(status)));
            return connection;
        }
        byEp[connection->ep] = connection;
        std::array<std::byte, HelloSize> hello{};
        std::memcpy(hello.data(), Magic.data(), 4);
        put(hello.data() + 4, Version, 2);
        std::memcpy(hello.data() + 6, token.bytes.data(), 16);
        sendControl(connection->ep, HelloId, hello);
        return connection;
    }

    void serve() override { progress(); }

    // Shared memory has no event to wait on: the worker is polled in short pauses.
    void serve(std::chrono::microseconds wait) override {
        const auto until = Clock::now() + wait;
        while (!progress() && Clock::now() < until)
            std::this_thread::sleep_for(std::min<Clock::duration>(until - Clock::now(), std::chrono::microseconds{50}));
    }
};

void UcxConnection::shut(const std::string& why) {
    if (status == Status::Closed) return;
    const auto code = status == Status::Connecting ? Code::Refused : Code::Closed;
    status = Status::Closed;
    reason = why;
    const auto failure = error(code, reason);
    for (auto& item : queued) item.done->fail(failure);
    queued.clear();
    for (auto& [_, items] : waiting)
        for (auto& item : items) item.fail(failure);
    waiting.clear();
    // Requests in flight end on their own, cancelled by the closed endpoint.
    if (backend.worker) {
        for (auto& [_, arrivals] : held_)
            for (auto& arrival : arrivals) ucp_am_data_release(backend.worker, arrival.data);
        for (auto& [_, arrival] : early) ucp_am_data_release(backend.worker, arrival.data);
    }
    held_.clear();
    early.clear();
    heldBytes = 0;
    if (ep && backend.worker) {
        backend.byEp.erase(ep);
        backend.close(ep);
    }
    ep = nullptr;
}

void UcxConnection::ready() {
    status = Status::Ready;
    while (!queued.empty() && status == Status::Ready) {
        auto item = std::move(queued.front());
        queued.pop_front();
        issue(std::move(item));
    }
}

void UcxConnection::issue(Queued item) {
    std::array<std::byte, DataHeaderSize> header{};
    put(header.data(), item.tag, 8);
    put(header.data() + 8, nextSeq++, 8);
    auto state = std::make_unique<Sending>(Sending{shared_from_this(), std::move(item.done), item.bytes.size()});
    ucp_request_param_t params{};
    params.op_attr_mask = UCP_OP_ATTR_FIELD_FLAGS | UCP_OP_ATTR_FIELD_CALLBACK | UCP_OP_ATTR_FIELD_USER_DATA;
    params.flags = UCP_AM_SEND_FLAG_REPLY | UCP_AM_SEND_FLAG_COPY_HEADER;
    params.cb.send = UcxBackend::onSent;
    params.user_data = state.get();
    auto* request =
        ucp_am_send_nbx(ep, DataId, header.data(), header.size(), item.bytes.data(), item.bytes.size(), &params);
    if (request == nullptr) {
        stats.bytesSent += state->size;
        ++stats.messagesSent;
        return void(state->done->set());
    }
    if (UCS_PTR_IS_ERR(request)) {
        auto done = std::move(state->done);
        shut(describe(UCS_PTR_STATUS(request)));
        return void(done->fail(error(Code::Closed, reason)));
    }
    state->request = request;
    ++backend.inFlight;
    state.release();
}

Async::Result<void> UcxConnection::send(Tag tag, std::span<const std::byte> bytes) {
    if (status == Status::Closed) return failed<void>(Code::Closed, reason);
    if (bytes.size() > backend.limits.message)
        return failed<void>(Code::TooLarge, overLimit(bytes.size(), backend.limits.message));
    Queued item{tag, bytes, std::make_unique<Async::ResultSource<void>>()};
    auto result = item.done->result();
    if (status == Status::Ready && queued.empty())
        issue(std::move(item));
    else
        queued.push_back(std::move(item));
    return result;
}

// Messages are taken in the order they were sent, whatever order their headers came in.
void UcxConnection::arrive(uint64_t seq, Arrival arrival) {
    if (arrival.length > backend.limits.message) {
        ucp_am_data_release(backend.worker, arrival.data);
        return shut(overLimit(arrival.length, backend.limits.message));
    }
    if (seq != expectedSeq) return void(early.emplace(seq, arrival));
    accept(arrival);
    ++expectedSeq;
    for (auto next = early.find(expectedSeq); next != early.end(); next = early.find(expectedSeq)) {
        auto waitingArrival = next->second;
        early.erase(next);
        accept(waitingArrival);
        ++expectedSeq;
    }
}

void UcxConnection::accept(Arrival arrival) {
    if (auto queue = waiting.find(arrival.tag); queue != waiting.end() && !queue->second.empty()) {
        auto item = std::move(queue->second.front());
        queue->second.pop_front();
        return start(arrival, std::move(item));
    }
    if (!arrival.rndv) heldBytes += arrival.length;
    held_[arrival.tag].push_back(arrival);
}

void UcxConnection::start(Arrival arrival, Posted item) {
    auto& worker = backend.worker;
    if (!item.owned && arrival.length > item.into.size()) {
        ucp_am_data_release(worker, arrival.data);
        return void(item.done->fail(error(Code::DoesNotFit, doesNotFit(arrival.length, item.into.size()))));
    }
    auto state = std::make_unique<Receiving>(Receiving{shared_from_this(), std::move(item), {}, arrival.length});
    std::span<std::byte> target = state->item.into;
    if (state->item.owned) {
        state->storage.resize(arrival.length);
        target = state->storage;
    }
    if (!arrival.rndv) {
        std::memcpy(target.data(), arrival.data, arrival.length);
        ucp_am_data_release(worker, arrival.data);
        return backend.finish(*state, UCS_OK);
    }
    ucp_request_param_t params{};
    params.op_attr_mask = UCP_OP_ATTR_FIELD_CALLBACK | UCP_OP_ATTR_FIELD_USER_DATA;
    params.cb.recv_am = UcxBackend::onReceived;
    params.user_data = state.get();
    auto* request = ucp_am_recv_data_nbx(worker, arrival.data, target.data(), arrival.length, &params);
    if (request == nullptr) return backend.finish(*state, UCS_OK);
    if (UCS_PTR_IS_ERR(request)) return backend.finish(*state, UCS_PTR_STATUS(request));
    state->request = request;
    ++backend.inFlight;
    state.release();
}

void UcxConnection::post(Tag tag, Posted item) {
    if (auto queue = held_.find(tag); queue != held_.end() && !queue->second.empty()) {
        auto arrival = queue->second.front();
        queue->second.pop_front();
        if (!arrival.rndv) heldBytes -= arrival.length;
        return start(arrival, std::move(item));
    }
    waiting[tag].push_back(std::move(item));
}

Async::Result<size_t> UcxConnection::receive(Tag tag, std::span<std::byte> into) {
    if (status == Status::Closed) return failed<size_t>(Code::Closed, reason);
    auto item = posted(into);
    auto result = item.done->result();
    post(tag, std::move(item));
    return result;
}

Async::Result<std::vector<std::byte>> UcxConnection::receive(Tag tag) {
    if (status == Status::Closed) return failed<std::vector<std::byte>>(Code::Closed, reason);
    auto item = posted();
    auto result = item.owned->result();
    post(tag, std::move(item));
    return result;
}

void UcxConnection::cancel(Tag tag) {
    auto queue = waiting.find(tag);
    if (queue == waiting.end()) return;
    auto items = std::move(queue->second);
    waiting.erase(queue);
    const auto failure = error(Code::Cancelled, "cancelled");
    for (auto& item : items) item.fail(failure);
}

}

std::unique_ptr<Backend> ucxBackend(const std::string& listen, const Limits& limits) {
    return std::make_unique<UcxBackend>(listen, limits);
}

#endif

}
