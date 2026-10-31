#include "Channel.hpp"

#include <format>

namespace Control {

namespace {
using Clock = std::chrono::steady_clock;
}

struct Channel::Outbox {
    struct Outgoing {
        PeerId peer;
        Bytes bytes;
        uint64_t request = 0;
        Pending pending;
        Clock::time_point deadline;
    };
    std::mutex mutex;
    std::vector<Outgoing> queue;
    uint64_t nextRequest = 1;

    void push(Outgoing outgoing) {
        std::lock_guard lock(mutex);
        queue.push_back(std::move(outgoing));
    }
};

Channel::Request::~Request() {
    if (outbox_) refuse("the request was dropped unanswered");
}

void Channel::Request::answer(bool ok, const std::function<void(Writer&)>& encode) {
    if (!outbox_) return;
    auto outbox = std::move(outbox_);
    outbox->push({peer_, message(ReplyType, [&](Writer& writer) {
                      writer.u64(id_);
                      writer.boolean(ok);
                      encode(writer);
                  })});
}

Channel::Channel(Endpoint& endpoint) : endpoint_(endpoint), outbox_(std::make_shared<Outbox>()) {}

Channel::~Channel() {
    // Requests still queued fail with their sources; a late answer goes nowhere.
    std::lock_guard lock(outbox_->mutex);
    outbox_->queue.clear();
}

void Channel::on(uint16_t type, Event event) { events_[type] = std::move(event); }

void Channel::onRequest(uint16_t kind, Handler handler) { handlers_[kind] = std::move(handler); }

void Channel::send(PeerId peer, Bytes bytes) { outbox_->push({peer, std::move(bytes)}); }

void Channel::enqueue(PeerId peer, uint16_t kind, Bytes payload, std::chrono::milliseconds timeout, Pending pending) {
    std::lock_guard lock(outbox_->mutex);
    const auto id = outbox_->nextRequest++;
    auto bytes = message(RequestType, [&](Writer& writer) {
        writer.u64(id);
        writer.u16(kind);
    });
    bytes.insert(bytes.end(), payload.begin(), payload.end());
    outbox_->queue.push_back({peer, std::move(bytes), id, std::move(pending), Clock::now() + timeout});
}

void Channel::fail(PeerId peer, const std::string& reason) {
    const auto error = std::make_exception_ptr(std::runtime_error(reason));
    for (auto it = waiting_.begin(); it != waiting_.end();)
        if (it->second.peer == peer) {
            it->second.pending.fail(error);
            it = waiting_.erase(it);
        } else
            ++it;
    std::erase_if(deadlines_, [&](const auto& entry) { return !waiting_.contains(entry.second); });
    std::vector<Outbox::Outgoing> dropped;
    {
        std::lock_guard lock(outbox_->mutex);
        std::erase_if(outbox_->queue, [&](Outbox::Outgoing& outgoing) {
            if (outgoing.peer != peer || !outgoing.request) return false;
            dropped.push_back(std::move(outgoing));
            return true;
        });
    }
    for (auto& outgoing : dropped) outgoing.pending.fail(error);
}

void Channel::dispatch(Message& message) {
    Reader reader{message.bytes};
    const auto type = reader.u16();
    if (type == RequestType) {
        const auto id = reader.u64();
        const auto kind = reader.u16();
        const auto offset = message.bytes.size() - reader.remaining();
        Request request{outbox_, message.peer, id, kind, std::move(message.bytes), offset};
        auto handler = handlers_.find(kind);
        if (handler == handlers_.end()) return request.refuse(std::format("no request {} here", kind));
        try {
            handler->second(request);
        } catch (const std::exception& failure) { request.refuse(failure.what()); }
    } else if (type == ReplyType) {
        const auto id = reader.u64();
        const bool ok = reader.boolean();
        auto found = waiting_.find(id);
        // An answer after its deadline finds nothing; another peer answers nothing of ours.
        if (found == waiting_.end() || found->second.peer != message.peer) return;
        auto waiting = std::move(found->second);
        waiting_.erase(found);
        auto [first, last] = deadlines_.equal_range(waiting.deadline);
        for (auto it = first; it != last; ++it)
            if (it->second == id) {
                deadlines_.erase(it);
                break;
            }
        if (ok)
            waiting.pending.resolve(reader);
        else
            waiting.pending.fail(std::make_exception_ptr(Refused(reader.string())));
    } else if (auto event = events_.find(type); event != events_.end())
        event->second(message.peer, reader);
}

void Channel::serve() {
    // Swapped, not copied: neither side allocates when nothing is queued.
    std::vector<Outbox::Outgoing> queue;
    {
        std::lock_guard lock(outbox_->mutex);
        queue.swap(outbox_->queue);
    }
    for (auto& outgoing : queue) {
        const bool sent = endpoint_.send(outgoing.peer, outgoing.bytes);
        if (!outgoing.request) continue;
        if (!sent) {
            outgoing.pending.fail(std::make_exception_ptr(std::runtime_error("the node is not connected")));
            continue;
        }
        waiting_.emplace(outgoing.request, Waiting{outgoing.peer, std::move(outgoing.pending), outgoing.deadline});
        deadlines_.emplace(outgoing.deadline, outgoing.request);
    }

    while (auto message = endpoint_.receive()) try {
            if (onReceive) onReceive(message->peer);
            dispatch(*message);
        } catch (const std::exception&) {
            // A corrupt message is dropped; the connection stays.
        }

    const auto now = Clock::now();
    while (!deadlines_.empty() && deadlines_.begin()->first <= now) {
        const auto id = deadlines_.begin()->second;
        deadlines_.erase(deadlines_.begin());
        if (auto found = waiting_.find(id); found != waiting_.end()) {
            auto pending = std::move(found->second.pending);
            waiting_.erase(found);
            pending.fail(std::make_exception_ptr(Timeout("no answer in time")));
        }
    }
}

}
