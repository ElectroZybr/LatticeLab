#include "Transport.hpp"
#include "Storage.hpp"
#include <lattice-tools/Exception.hpp>
#include <algorithm>

namespace Transfer::Cpu {
using Error = Lattice::Exception<Transport>;
// Above glibc's non-temporal threshold (~3/4 of L3): smaller chunks copy through the cache
// and cost ~50% (TransferProgress bench). Doubtful for CPU: a whole copy is shorter than a frame.
constexpr std::uint64_t WatchedChunk = std::uint64_t{64} << 20;
TransportSupport Transport::inspect(const TransferIntent& intent) const {
    if (closed_ || intent.requirements || !dynamic_cast<const Storage*>(&intent.source.storage()) ||
        !dynamic_cast<const Provider*>(&intent.destination))
        return {.rejection = "Unsupported CPU resources/requirements or closed transport"};
    return {.full = true,
            .delta = true,
            .alias = intent.destination.acceptsAlias(intent.source.storage()),
            .rejection = {}};
}
Operation Transport::start(TransferJob job) {
    if (closed_) throw Error("Transport closed");
    if (!dynamic_cast<const Storage*>(&job.source().storage()) ||
        !dynamic_cast<Storage*>(&job.destination().storage()) ||
        (job.base() && !dynamic_cast<const Storage*>(&job.base()->storage())))
        throw Error("CPU transport requires CPU resources");
    job.source().produced().requireReady();
    if (job.base()) job.base()->produced().requireReady();
    OperationSource work{std::move(job)};
    auto result = work.operation();
    try {
        auto& transfer = work.job();
        auto read = transfer.source().read();
        auto from = map(read);
        auto to = map(transfer.destination());
        std::uint64_t prepared = 0;
        if (transfer.base()) {
            auto base = transfer.base()->read();
            std::ranges::copy(map(base), to.begin());
            prepared = to.size();
        }
        if (transfer.interest().watched())
            for (auto range : transfer.ranges().ranges())
                for (std::uint64_t at = 0; at < range.size; at += WatchedChunk) {
                    const auto size = std::min(WatchedChunk, range.size - at);
                    std::copy_n(from.begin() + range.offset + at, size, to.begin() + transfer.place(range) + at);
                    work.advance(size);
                }
        else
            for (auto range : transfer.ranges().ranges())
                std::copy_n(from.begin() + range.offset, range.size, to.begin() + transfer.place(range));
        const auto copied = transfer.ranges().bytes();
        work.succeed({copied, copied, prepared});
    } catch (...) { work.fail(std::current_exception()); }
    return result;
}
void Transport::close() { closed_ = true; }
Completion Transport::drain() const {
    if (!closed_) throw Error("Close CPU transport before drain");
    return {};
}
}
