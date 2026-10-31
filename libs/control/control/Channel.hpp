#pragma once

#include <chrono>
#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include <async/Result.hpp>

#include "Endpoint.hpp"

/**
 @file Channel.hpp
 @brief Requests, answers and events between nodes over an Endpoint.

 Any thread queues a message or a request; a request resolves an Async::Result with the decoded
 answer, a refusal or a timeout. The owner thread flushes the queue, receives, dispatches by
 type and decodes answers in `serve`. A request handled here may be answered later, from any
 thread; dropped unanswered, it is refused.
*/

namespace Control {

/// Message types of the channel, after Handshake::Type = 1; users take theirs from 16.
enum ChannelType : uint16_t { RequestType = 2, ReplyType = 3 };

class Channel {
    struct Outbox;

public:
    struct Timeout : std::runtime_error { using std::runtime_error::runtime_error; };
    /// The other side refused or failed the request; `what` is its reason.
    struct Refused : std::runtime_error { using std::runtime_error::runtime_error; };

    /// A request of a peer, to answer once: now, or later from any thread.
    class Request {
    public:
        Request(Request&&) noexcept = default;
        Request& operator=(Request&&) noexcept = delete;
        Request(const Request&) = delete;
        ~Request();

        PeerId peer() const noexcept { return peer_; }
        uint16_t kind() const noexcept { return kind_; }
        Reader read() const { return Reader{std::span{message_}.subspan(offset_)}; }

        /// The answer: what `encode(Writer&)` writes.
        template<class Encode>
        void reply(Encode&& encode) {
            answer(true, [&](Writer& writer) { encode(writer); });
        }
        void refuse(std::string_view reason) {
            answer(false, [&](Writer& writer) { writer.string(reason); });
        }

    private:
        Request(std::shared_ptr<Outbox> outbox, PeerId peer, uint64_t id, uint16_t kind, Bytes message, size_t offset)
            : outbox_(std::move(outbox)), peer_(peer), id_(id), kind_(kind), message_(std::move(message)),
              offset_(offset) {}
        void answer(bool ok, const std::function<void(Writer&)>& encode);

        std::shared_ptr<Outbox> outbox_;
        PeerId peer_;
        uint64_t id_;
        uint16_t kind_;
        Bytes message_;
        size_t offset_;
        friend class Channel;
    };

    using Event = std::function<void(PeerId, Reader&)>;
    /// Answers now or moves the request out to answer later; a throw refuses it with the reason.
    using Handler = std::function<void(Request&)>;

    explicit Channel(Endpoint& endpoint);
    ~Channel();
    Channel(const Channel&) = delete;
    Channel& operator=(const Channel&) = delete;

    /// Owner thread, before `serve`: a message of `type` (reader past the type).
    void on(uint16_t type, Event event);
    /// Owner thread, before `serve`: requests of `kind`; other kinds are refused.
    void onRequest(uint16_t kind, Handler handler);
    /// Every message from a peer, before its handler: a sign of life.
    std::function<void(PeerId)> onReceive;

    /// Any thread: queued, sent at the next `serve`.
    void send(PeerId peer, Bytes bytes);

    /// Any thread: the answer decoded by `decode(Reader&)` in the owner thread; fails on
    /// refusal, on `fail` of the peer, or with Timeout.
    template<class T, class Decode>
    Async::Result<T> request(PeerId peer, uint16_t kind, Bytes payload, std::chrono::milliseconds timeout,
                             Decode decode) {
        auto source = std::make_shared<Async::ResultSource<T>>();
        auto result = source->result();
        enqueue(peer, kind, std::move(payload), timeout,
                Pending{[source, decode = std::move(decode)](Reader& reader) mutable {
                            auto work = [&]() -> T {
                                if constexpr (std::is_void_v<T>) {
                                    decode(reader);
                                    reader.finish();
                                } else {
                                    auto value = decode(reader);
                                    reader.finish();
                                    return value;
                                }
                            };
                            source->run(work);
                        },
                        [source](std::exception_ptr error) { source->fail(std::move(error)); }});
        return result;
    }

    /// Owner thread: requests to `peer` that wait fail with `reason` (it left, went silent).
    void fail(PeerId peer, const std::string& reason);

    /// Owner thread: sends what is queued, handles what arrived, expires requests. Never waits.
    void serve();

private:
    struct Pending {
        std::function<void(Reader&)> resolve;
        std::function<void(std::exception_ptr)> fail;
    };
    struct Waiting {
        PeerId peer;
        Pending pending;
        std::chrono::steady_clock::time_point deadline;
    };

    void enqueue(PeerId peer, uint16_t kind, Bytes payload, std::chrono::milliseconds timeout, Pending pending);
    void dispatch(Message& message);

    Endpoint& endpoint_;
    std::shared_ptr<Outbox> outbox_;
    std::unordered_map<uint16_t, Event> events_;
    std::unordered_map<uint16_t, Handler> handlers_;
    std::unordered_map<uint64_t, Waiting> waiting_;
    std::multimap<std::chrono::steady_clock::time_point, uint64_t> deadlines_;
};

}
