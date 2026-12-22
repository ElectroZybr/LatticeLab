#include "Fabric.hpp"

#include <algorithm>
#include <cstring>
#include <list>

#include <lattice-tools/Exception.hpp>
#include <transfer-cpu/Storage.hpp>

namespace Transfer::Fabric {
namespace {

using Status = Completion::Status;
using Error = Lattice::Exception<Publisher>;
using Words = std::vector<std::uint64_t>;

// Above the tags of whoever else uses the connection, one block per channel.
::Fabric::Tag tag(std::uint32_t channel, std::uint32_t kind) { return (::Fabric::Tag{channel} + 1) << 32 | kind; }
constexpr std::uint32_t Announce = 0, Request = 1;
::Fabric::Tag dataTag(std::uint32_t channel, std::uint64_t request) {
    return tag(channel, std::uint32_t(2 + request * 2));
}
::Fabric::Tag statusTag(std::uint32_t channel, std::uint64_t request) {
    return tag(channel, std::uint32_t(3 + request * 2));
}

std::span<const std::byte> bytesOf(const Words& words) { return std::as_bytes(std::span{words}); }

Words wordsOf(std::span<const std::byte> bytes) {
    if (bytes.size() % sizeof(std::uint64_t)) throw Error("a message of the fabric transport is not whole words");
    Words words(bytes.size() / sizeof(std::uint64_t));
    if (!words.empty()) std::memcpy(words.data(), bytes.data(), bytes.size());
    return words;
}

void put(Words& words, std::span<const ByteRange> ranges) {
    words.push_back(ranges.size());
    for (const auto range : ranges) {
        words.push_back(range.offset);
        words.push_back(range.size);
    }
}

std::vector<ByteRange> take(const Words& words, std::size_t at) {
    if (at >= words.size() || words[at] > (words.size() - at - 1) / 2)
        throw Error("a message of the fabric transport is cut short");
    std::vector<ByteRange> ranges(words[at]);
    for (std::size_t i = 0; i != ranges.size(); ++i) ranges[i] = {words[at + 1 + i * 2], words[at + 2 + i * 2]};
    return ranges;
}

// Only a name of what lies at the owner: no bytes here.
struct RemoteStorage final : StorageAPI {
    RemoteStorage(DomainId domain, Layout layout, std::uint64_t revision)
        : StorageAPI(domain, layout), revision(revision) {}
    std::uint64_t allocationBytes() const override { return 0; }
    std::uint64_t revision;
};

bool pending(const auto& result) { return result.status() == Status::Pending; }

}

Publisher::Publisher(SourceAPI& source, ::Fabric::Peer& peer, std::uint32_t channel, std::size_t kept)
    : source_(source), peer_(peer), channel_(channel), kept_(std::max<std::size_t>(kept, 1)) {}

void Publisher::announce() {
    const auto latest = source_.latest();
    if (!latest || latest->produced().status() != Status::Ready) return;
    if (!versions_.empty() && versions_.back().snapshot.stamp() == latest->stamp()) return;
    Words words{++revision_, latest->layout().bytes, latest->layout().alignment, latest->layout().schema};
    const auto plan = versions_.empty() ? ChangePlan{true, RangeSet{latest->layout().bytes, {}}}
                                        : source_.changesSince(versions_.back().snapshot.stamp(), *latest);
    words.push_back(plan.full ? 1 : 0);
    words.push_back(versions_.empty() ? 0 : versions_.back().revision);
    put(words, plan.ranges.ranges());
    versions_.push_back({revision_, *latest});
    if (versions_.size() > kept_) versions_.pop_front();
    auto& reply = replies_.emplace_back(Reply{std::move(words), {}, {}});
    reply.sends.push_back(peer_.send(tag(channel_, Announce), bytesOf(reply.words)));
}

void Publisher::answer(std::span<const std::byte> message) {
    const auto words = wordsOf(message);
    if (words.size() < 3) throw Error("a request of the fabric transport is cut short");
    const auto id = words[0];
    const auto ranges = take(words, 2);
    const auto found = std::ranges::find(versions_, words[1], &Kept::revision);
    auto& reply = replies_.emplace_back();
    reply.words.push_back(0);
    if (found != versions_.end()) try {
            auto lease = found->snapshot.read();
            const auto bytes = Cpu::map(lease);
            const bool inside = std::ranges::all_of(ranges, [&](ByteRange range) {
                return range.offset <= bytes.size() && range.size <= bytes.size() - range.offset;
            });
            if (inside) {
                reply.words[0] = 1;
                for (const auto range : ranges)
                    reply.sends.push_back(peer_.send(dataTag(channel_, id), bytes.subspan(range.offset, range.size)));
                reply.lease = std::move(lease);
            }
        } catch (const Lattice::ExceptionBase&) { reply.words[0] = 0; }
    reply.sends.push_back(peer_.send(statusTag(channel_, id), bytesOf(reply.words)));
}

void Publisher::reap() {
    std::erase_if(replies_,
                  [](const Reply& reply) { return std::ranges::none_of(reply.sends, pending<Async::Result<void>>); });
}

void Publisher::serve() {
    if (closed_) return;
    announce();
    if (!request_) request_ = peer_.receive(tag(channel_, Request));
    while (request_ && !pending(*request_)) {
        if (request_->status() == Status::Failed) {
            request_.reset();
            closed_ = true;
            break;
        }
        const auto message = request_->get();
        request_ = peer_.receive(tag(channel_, Request));
        answer(message);
    }
    reap();
}

void Publisher::close() { closed_ = true; }

class Receiver::Pull final : public TransportAPI {
public:
    Pull(::Fabric::Peer& peer, std::uint32_t channel) : peer_(peer), channel_(channel) {}

    TransportSupport inspect(const TransferIntent& intent) const override {
        if (closed_ || intent.requirements || !dynamic_cast<const RemoteStorage*>(&intent.source.storage()) ||
            !dynamic_cast<const Cpu::Provider*>(&intent.destination))
            return {.rejection = "Unsupported resources for the fabric transport, or closed"};
        return {.full = true, .delta = true, .alias = false, .rejection = {}};
    }

    Operation start(TransferJob job) override {
        if (closed_) throw Error("Fabric transport closed");
        auto* remote = dynamic_cast<const RemoteStorage*>(&job.source().storage());
        if (!remote || !dynamic_cast<Cpu::Storage*>(&job.destination().storage()))
            throw Error("The fabric transport takes a remote version into CPU memory");
        auto& flight = active_.emplace_back(std::move(job));
        auto operation = flight.work.operation();
        auto& transfer = flight.work.job();
        try {
            auto to = Cpu::map(transfer.destination());
            if (transfer.base()) {
                auto base = transfer.base()->read();
                std::ranges::copy(Cpu::map(base), to.begin());
                flight.prepared = to.size();
            }
            const auto id = next_++;
            flight.id = id;
            flight.words = {id, remote->revision};
            put(flight.words, transfer.ranges().ranges());
            flight.status.resize(1);
            for (const auto range : transfer.ranges().ranges())
                flight.data.push_back(
                    peer_.receive(dataTag(channel_, id), to.subspan(transfer.place(range), range.size)));
            flight.answer = peer_.receive(statusTag(channel_, id), std::as_writable_bytes(std::span{flight.status}));
            flight.request = peer_.send(tag(channel_, Request), bytesOf(flight.words));
        } catch (...) {
            flight.work.fail(std::current_exception());
            active_.pop_back();
        }
        return operation;
    }

    void serve() {
        for (auto it = active_.begin(); it != active_.end();) {
            auto& flight = *it;
            if (flight.answer && !pending(*flight.answer) && !flight.cancelled && !succeeded(flight)) {
                peer_.cancel(dataTag(channel_, flight.id));
                flight.cancelled = true;
            }
            const bool waiting = !flight.request || pending(*flight.request) || !flight.answer ||
                                 pending(*flight.answer) ||
                                 std::ranges::any_of(flight.data, pending<Async::Result<size_t>>);
            if (waiting) {
                ++it;
                continue;
            }
            // A list: starting the next transfer from a completion leaves this place valid.
            finish(flight);
            it = active_.erase(it);
        }
        if (closed_ && active_.empty()) drained_.succeed();
    }

    void close() override {
        closed_ = true;
        if (active_.empty()) drained_.succeed();
    }

    Completion drain() const override {
        if (!closed_) throw Error("Close the fabric transport before drain");
        return drained_.completion();
    }

private:
    struct Flight {
        explicit Flight(TransferJob job) : work(std::move(job)) {}
        OperationSource work;
        std::uint64_t id{}, prepared{};
        Words words, status;
        bool cancelled{};
        std::optional<Async::Result<void>> request;
        std::optional<Async::Result<size_t>> answer;
        std::vector<Async::Result<size_t>> data;
    };

    static bool succeeded(const Flight& flight) {
        return flight.answer->status() == Status::Ready && flight.status[0] == 1;
    }

    void finish(Flight& flight) {
        try {
            flight.request->get();
            flight.answer->get();
            if (flight.status[0] != 1) throw Error("The owner no longer keeps this version");
            const auto ranges = flight.work.job().ranges().ranges();
            for (std::size_t i = 0; i != ranges.size(); ++i)
                if (flight.data[i].get() != ranges[i].size) throw Error("A range came of the wrong size");
            if (flight.work.cancelRequested()) throw Error("Cancelled after the bytes arrived");
            const auto copied = flight.work.job().ranges().bytes();
            flight.work.succeed({copied, copied, flight.prepared});
        } catch (...) { flight.work.fail(std::current_exception()); }
    }

    ::Fabric::Peer& peer_;
    std::uint32_t channel_;
    bool closed_{};
    std::uint64_t next_{};
    std::list<Flight> active_;
    CompletionSource drained_;
};

Receiver::Receiver(DatasetId dataset, DomainId remote, ::Fabric::Peer& peer, std::uint32_t channel)
    : source_(dataset), remote_(remote), peer_(peer), channel_(channel), pull_(std::make_unique<Pull>(peer, channel)) {}

Receiver::~Receiver() = default;

TransportAPI& Receiver::transport() noexcept { return *pull_; }

void Receiver::told(std::span<const std::byte> message) {
    const auto words = wordsOf(message);
    if (words.size() < 7) throw Error("an announcement of the fabric transport is cut short");
    const auto ranges = take(words, 6);
    const Layout layout{words[1], words[2], words[3]};
    const bool delta = !words[4] && last_ && words[5] == lastRevision_;
    const auto version = source_.publish(WriteLease{std::make_unique<RemoteStorage>(remote_, layout, words[0])},
                                         delta ? Changes::since(*last_, ranges) : Changes::full());
    last_ = version.stamp();
    lastRevision_ = words[0];
}

void Receiver::serve() {
    pull_->serve();
    if (closed_) return;
    if (!announce_) announce_ = peer_.receive(tag(channel_, Announce));
    while (announce_ && !pending(*announce_)) {
        if (announce_->status() == Status::Failed) {
            announce_.reset();
            closed_ = true;
            source_.close();
            break;
        }
        const auto message = announce_->get();
        announce_ = peer_.receive(tag(channel_, Announce));
        told(message);
    }
}

void Receiver::close() {
    closed_ = true;
    source_.close();
    pull_->close();
}

}
