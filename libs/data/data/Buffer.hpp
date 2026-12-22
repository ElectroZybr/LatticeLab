#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

#include <transfer/Versions.hpp>

#include "Schema.hpp"

namespace Data {

namespace Detail {
inline uint64_t nextResourceId() noexcept {
    static std::atomic<uint64_t> next{1};
    return next.fetch_add(1, std::memory_order_relaxed);
}
} // namespace Detail

/// Версионный разделённый буфер из `P` частей поверх `Transfer::Versions` (без зависимости от
/// `Compute::Runtime&`). Метаданные части `PartMeta` хранят `{owned, total}`.
class Buffer {
public:
    struct Shape {
        size_t parts = 1;
        uint64_t bytes = 0;
        uint64_t alignment = 64;
        uint64_t schema = 0;
        Transfer::PoolLimits limits = {.buffers = 2};
        ResourceRole role = ResourceRole::State;
    };

    explicit Buffer(Shape shape)
        : id_(Detail::nextResourceId()), alive_(std::make_shared<std::atomic<bool>>(true)), role_(shape.role),
          meta_(shape.parts), bytes_(shape.bytes), alignment_(shape.alignment), schema_(shape.schema) {
        parts_.reserve(shape.parts);
        const Transfer::Layout layout{.bytes = shape.bytes, .alignment = shape.alignment, .schema = shape.schema};
        for (size_t i = 0; i < shape.parts; ++i)
            parts_.push_back(std::make_unique<Transfer::Versions>(Transfer::uniqueDataset(), layout, shape.limits));
    }

    ~Buffer() {
        alive_->store(false, std::memory_order_release);
        close();
    }

    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;

    size_t parts() const noexcept { return parts_.size(); }
    uint64_t bytes() const noexcept { return bytes_; }
    uint64_t alignment() const noexcept { return alignment_; }
    uint64_t schema() const noexcept { return schema_; }
    ResourceRole role() const noexcept { return role_; }
    uint64_t id() const noexcept { return id_; }
    std::shared_ptr<const std::atomic<bool>> aliveToken() const noexcept { return alive_; }

    Transfer::Versions& part(size_t index) { return *parts_.at(index); }
    const Transfer::Versions& part(size_t index) const { return *parts_.at(index); }

    PartMeta meta(size_t index) const { return meta_.at(index); }
    void setMeta(size_t index, PartMeta meta) { meta_.at(index) = meta; }

    void close() {
        for (auto& versions : parts_) versions->close();
    }
    bool idle() const {
        return std::ranges::all_of(parts_, [](const auto& versions) { return versions->idle(); });
    }

private:
    uint64_t id_;
    std::shared_ptr<std::atomic<bool>> alive_;
    ResourceRole role_;
    std::vector<PartMeta> meta_;
    std::vector<std::unique_ptr<Transfer::Versions>> parts_;
    uint64_t bytes_;
    uint64_t alignment_;
    uint64_t schema_;
};

} // namespace Data
