#include "Versions.hpp"

#include <algorithm>

#include <lattice-tools/Exception.hpp>

namespace Transfer {

Completion Delivery::completion() const { return resident_ ? resident_->produced() : moving_->completion(); }

ReadLease Delivery::read() const { return resident_ ? resident_->read() : moving_->read(); }

Versions::Versions(DatasetId dataset, Layout layout, PoolLimits limits)
    : layout_(layout), limits_(limits), source_(dataset, 64, limits.buffers) {}

Versions::~Versions() { close(); }

Versions::Writer& Versions::writer(DomainAPI& domain) {
    const auto id = domain.provider().domain();
    for (auto& entry : writers_)
        if (entry.domain->provider().domain() == id) return entry;
    return writers_.emplace_back(&domain, std::make_unique<BufferPool>(domain.provider(), layout_, limits_));
}

std::optional<WriteLease> Versions::write(DomainAPI& domain) {
    if (source_.isClosed()) return {};
    auto& pool = *writer(domain).pool;
    if (auto lease = pool.acquire()) return lease;
    if (source_.retireLatest(domain.provider().domain()))
        if (auto lease = pool.acquire()) return lease;
    return {};
}

std::optional<WriteLease> Versions::acquireInPlace(std::optional<Snapshot>& version, DomainAPI& domain) {
    const DomainId target = domain.provider().domain();
    if (source_.isClosed() || !version || version->domain() != target || version->layout() != layout_ ||
        version->produced().status() != Completion::Status::Ready)
        return {};
    std::optional<std::pair<DomainId, Snapshot>> cachedEntry;
    {
        std::lock_guard lock(cacheMutex_);
        const auto it = std::ranges::find_if(cached_, [&](const auto& entry) {
            return entry.first == target && entry.second.stamp() == version->stamp();
        });
        if (it != cached_.end()) {
            cachedEntry.emplace(std::move(*it));
            cached_.erase(it);
        }
    }
    const auto restoreCached = [&] {
        if (!cachedEntry) return;
        std::lock_guard lock(cacheMutex_);
        cached_.push_back(std::move(*cachedEntry));
    };
    if (!source_.releaseLatestIfUnique(*version)) {
        restoreCached();
        return {};
    }
    auto mutableStorage = version->takeStorageIfUnique();
    if (!mutableStorage) {
        restoreCached();
        return {};
    }
    version.reset();
    return WriteLease{std::move(mutableStorage), WriteLease::Pooled{}, nullptr};
}

Completion Versions::whenWritable(DomainAPI& domain) { return writer(domain).pool->available(); }

PoolStats Versions::poolStats(DomainAPI& domain) const {
    const auto id = domain.provider().domain();
    for (const auto& entry : writers_)
        if (entry.domain->provider().domain() == id) return entry.pool->stats();
    return {};
}

PoolStats Versions::totalPoolStats() const {
    PoolStats total;
    const auto add = [&](const PoolStats& s) {
        total.allocated += s.allocated;
        total.free += s.free;
        total.bytes += s.bytes;
        total.allocations += s.allocations;
        total.reuses += s.reuses;
    };
    for (const auto& entry : writers_) add(entry.pool->stats());
    for (const auto& reader : readers_) add(reader.replica->poolStats());
    return total;
}

std::size_t Versions::activeDomains() const {
    std::vector<DomainId> doms;
    const auto mark = [&](DomainId id, std::size_t allocated) {
        if (allocated == 0) return;
        if (std::ranges::find(doms, id) == doms.end()) doms.push_back(id);
    };
    for (const auto& entry : writers_) mark(entry.domain->provider().domain(), entry.pool->stats().allocated);
    for (const auto& reader : readers_) mark(reader.to, reader.replica->poolStats().allocated);
    return doms.size();
}

void Versions::trimCache() {
    const auto latest = source_.latest();
    std::vector<std::pair<DomainId, Snapshot>> dropped;
    {
        std::lock_guard lock(cacheMutex_);
        for (auto it = cached_.begin(); it != cached_.end();) {
            if (!latest || it->second.stamp() != latest->stamp()) {
                dropped.push_back(std::move(*it));
                it = cached_.erase(it);
            } else {
                ++it;
            }
        }
    }
    dropped.clear();
}

void Versions::shrinkIdle(std::size_t minBuffers) {
    const auto latest = source_.latest();
    for (auto& entry : writers_) {
        const auto st = entry.pool->stats();
        if (latest && entry.domain->provider().domain() != latest->domain() && st.allocated > 0 &&
            st.free == st.allocated)
            entry.pool->releaseIdle();
    }
    for (auto& reader : readers_) {
        const auto st = reader.replica->poolStats();
        if (latest && reader.to != latest->domain() && st.allocated > 0 && st.free == st.allocated)
            reader.replica->releaseIdle();
    }
    if (limits_.buffers <= minBuffers) return;
    for (const auto& entry : writers_) {
        const auto st = entry.pool->stats();
        if (st.allocated >= limits_.buffers && st.free < 2) return;
    }
    for (const auto& reader : readers_) {
        const auto st = reader.replica->poolStats();
        if (st.allocated >= limits_.buffers && st.free < 2) return;
    }
    auto next = limits_;
    --next.buffers;
    setLimits(next);
}

void Versions::setLimits(PoolLimits limits) {
    if (!limits.buffers) throw Lattice::Exception<Versions>("Versions requires a nonzero buffer limit");
    limits_ = limits;
    source_.setBufferCapacityHint(limits.buffers);
    for (auto& entry : writers_) entry.pool->setLimits(limits);
    for (auto& reader : readers_) reader.replica->setLimits(limits);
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
    for (auto& entry : writers_) entry.pool->close();
    source_.close();
}

bool Versions::idle() const {
    return std::ranges::all_of(
        readers_, [](const Reader& reader) { return reader.link->drain().status() != Completion::Status::Pending; });
}

}
