#include "Versions.hpp"

#include <algorithm>

#include <lattice-tools/Exception.hpp>

namespace Transfer {

Completion Delivery::completion() const { return resident_ ? resident_->produced() : moving_->completion(); }

ReadLease Delivery::read() const { return resident_ ? resident_->read() : moving_->read(); }

Versions::Versions(DatasetId dataset, Layout layout, PoolLimits limits)
    : layout_(layout), limits_(limits), source_(dataset) {}

Versions::~Versions() { close(); }

std::optional<WriteLease> Versions::write(DomainAPI& domain) {
    const auto id = domain.provider().domain();
    auto found = std::ranges::find_if(writers_, [id](const Writer& w) { return w.domain->provider().domain() == id; });
    if (found == writers_.end())
        found = writers_.insert(writers_.end(),
                                {&domain, std::make_unique<BufferPool>(domain.provider(), layout_, limits_)});
    return found->pool->acquire();
}

Snapshot Versions::publish(WriteLease write, Completion produced) {
    return source_.publish(std::move(write), Changes::full(), std::move(produced));
}

Delivery Versions::read(const Snapshot& version, DomainAPI& domain) {
    if (auto local = find(version, domain)) return Delivery{std::move(*local)};
    return Delivery{reader(version, domain).link->request(version)};
}

bool Versions::resident(const Snapshot& version, DomainAPI& domain) const { return find(version, domain).has_value(); }

std::optional<Snapshot> Versions::find(const Snapshot& version, DomainAPI& domain) const {
    const DomainId target = domain.provider().domain();
    if (version.domain() == target) return version;
    {
        std::lock_guard lock(cacheMutex_);
        for (const auto& [dom, snap] : cached_) {
            if (dom == target && snap.stamp() == version.stamp()) return snap;
        }
    }
    for (const auto& reader : readers_) {
        if (reader.to != target) continue;
        if (auto current = reader.replica->latest(); current && current->stamp() == version.stamp()) return *current;
    }
    return std::nullopt;
}

Snapshot Versions::place(const Snapshot& sourceVersion, WriteLease dstWrite) {
    if (sourceVersion.stamp().dataset != source_.dataset())
        throw Lattice::Exception<Versions>("cannot place snapshot of another dataset");
    Snapshot placed = Candidate{sourceVersion, std::move(dstWrite)}.seal();
    const DomainId target = placed.domain();
    std::lock_guard lock(cacheMutex_);
    for (auto& [dom, snap] : cached_) {
        if (dom == target) {
            snap = placed;
            return placed;
        }
    }
    cached_.emplace_back(target, placed);
    return placed;
}

Versions::Reader& Versions::reader(const Snapshot& version, DomainAPI& to) {
    const auto from = version.domain();
    const auto into = to.provider().domain();
    for (auto& reader : readers_)
        if (reader.from == from && reader.to == into) return reader;
    const auto written =
        std::ranges::find_if(writers_, [from](const Writer& w) { return w.domain->provider().domain() == from; });
    if (written == writers_.end())
        throw Lattice::Exception<Versions>("version of domain {} was not written through these versions", from.value);
    // Везёт транспорт домена читателя, если умеет эту пару, иначе — домена версии (GPU → CPU).
    auto& carrier = to.transport().inspect({.source = version, .destination = to.provider()}).rejection.empty()
                        ? to
                        : *written->domain;
    auto replica = std::make_unique<Replica>(source_.dataset(), to.provider(), limits_);
    auto link = std::make_unique<Link>(source_, *replica, carrier.transport(), carrier.executor(),
                                       LinkOptions{.latest = false});
    return readers_.emplace_back(from, into, std::move(replica), std::move(link));
}

void Versions::relayout(Layout layout) {
    {
        std::lock_guard lock(cacheMutex_);
        cached_.clear();
    }
    layout_ = layout;
    writers_.clear();
}

TransferStats Versions::stats() const {
    TransferStats total;
    for (const auto& reader : readers_) {
        const auto moved = reader.link->stats();
        total.logicalBytes += moved.logicalBytes;
        total.copiedBytes += moved.copiedBytes;
        total.preparedBytes += moved.preparedBytes;
    }
    return total;
}

void Versions::close() {
    {
        std::lock_guard lock(cacheMutex_);
        cached_.clear();
    }
    for (auto& reader : readers_) reader.link->close();
    source_.close();
}

bool Versions::idle() const {
    return std::ranges::all_of(
        readers_, [](const Reader& reader) { return reader.link->drain().status() != Completion::Status::Pending; });
}

}
