#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include <lattice-tools/Exception.hpp>
#include <lattice-tools/TypeName.hpp>
#include <transfer/Versions.hpp>

#include "Buffer.hpp"
#include "Uniform.hpp"

namespace Data {

/// Направленное ребро обмена `from → to` в графе соседей `Data::Exchange`.
struct ExchangeEdge {
    uint32_t id = 0;
    uint32_t from = 0;
    uint32_t to = 0;
    uint32_t tag = 0; // доменно-независимый тег (например, направление периодического сдвига)
};

/// Транспортный примитив обмена гало и миграции: по одному `Transfer::Versions` на каждое
/// направленное ребро `p → q` и фактический объём данных `actualBytes`.
template<class Packet>
class Exchange {
    using Error = Lattice::Exception<Exchange>;

public:
    using PacketType = Packet;

    Exchange(std::vector<ExchangeEdge> edges, uint64_t maxBytes, Transfer::PoolLimits limits = {.buffers = 2},
             uint64_t alignment = 64)
        : id_(Detail::nextResourceId()), alive_(std::make_shared<std::atomic<bool>>(true)), edges_(std::move(edges)),
          maxBytes_(std::max<uint64_t>(16, (maxBytes + 15u) & ~uint64_t{15u})), actualBytes_(edges_.size(), 0) {
        uint32_t maxPart = 0;
        for (size_t i = 0; i < edges_.size(); ++i) {
            edges_[i].id = uint32_t(i);
            maxPart = std::max({maxPart, edges_[i].from, edges_[i].to});
        }
        const size_t partCount = edges_.empty() ? 0 : size_t(maxPart) + 1;
        outgoing_.resize(partCount);
        incoming_.resize(partCount);
        versions_.reserve(edges_.size());
        const Transfer::Layout layout{
            .bytes = maxBytes_, .alignment = alignment, .schema = Detail::hashTypeKey(Lattice::typeKey<Packet>())};
        for (size_t i = 0; i < edges_.size(); ++i) {
            outgoing_[edges_[i].from].push_back(uint32_t(i));
            incoming_[edges_[i].to].push_back(uint32_t(i));
            versions_.push_back(std::make_unique<Transfer::Versions>(Transfer::uniqueDataset(), layout, limits));
        }
    }

    ~Exchange() {
        alive_->store(false, std::memory_order_release);
        close();
    }

    Exchange(const Exchange&) = delete;
    Exchange& operator=(const Exchange&) = delete;

    uint64_t id() const noexcept { return id_; }
    std::shared_ptr<const std::atomic<bool>> aliveToken() const noexcept { return alive_; }
    size_t edgeCount() const noexcept { return edges_.size(); }
    size_t partCount() const noexcept { return outgoing_.size(); }
    uint64_t maxBytes() const noexcept { return maxBytes_; }

    const std::vector<ExchangeEdge>& edges() const noexcept { return edges_; }
    const ExchangeEdge& edge(size_t edgeId) const { return edges_.at(edgeId); }

    std::span<const uint32_t> outgoingEdges(size_t part) const {
        if (part >= outgoing_.size()) return {};
        return outgoing_[part];
    }
    std::span<const uint32_t> incomingEdges(size_t part) const {
        if (part >= incoming_.size()) return {};
        return incoming_[part];
    }

    Transfer::Versions& version(size_t edgeId) { return *versions_.at(edgeId); }
    const Transfer::Versions& version(size_t edgeId) const { return *versions_.at(edgeId); }

    uint64_t actualBytes(size_t edgeId) const { return actualBytes_.at(edgeId); }
    void setActualBytes(size_t edgeId, uint64_t bytes) {
        if (bytes > maxBytes_) throw Error("actualBytes {} exceeds maxBytes {}", bytes, maxBytes_);
        actualBytes_.at(edgeId) = bytes;
    }
    uint64_t* actualBytesPtr(size_t edgeId) { return &actualBytes_.at(edgeId); }

    void close() {
        for (auto& v : versions_) v->close();
    }
    bool idle() const {
        return std::ranges::all_of(versions_, [](const auto& v) { return v->idle(); });
    }

private:
    uint64_t id_;
    std::shared_ptr<std::atomic<bool>> alive_;
    std::vector<ExchangeEdge> edges_;
    uint64_t maxBytes_;
    std::vector<uint64_t> actualBytes_;
    std::vector<std::vector<uint32_t>> outgoing_;
    std::vector<std::vector<uint32_t>> incoming_;
    std::vector<std::unique_ptr<Transfer::Versions>> versions_;
};

} // namespace Data
