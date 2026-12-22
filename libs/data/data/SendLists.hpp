#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include <lattice-tools/Exception.hpp>

#include "Buffer.hpp"
#include "Schema.hpp"

namespace Data {

/// Отрезок индексов строк для одного исходящего ребра внутри плоского буфера `SendLists` части.
struct SendEdgeSlice {
    uint32_t offset = 0;
    uint32_t count = 0;
};

/// Плоские списки индексов строк для отправки по исходящим рёбрам `Data::Exchange`.
/// Метаданные `SendEdgeSlice` хранятся на host, поэтому на обычном шаге не нужен readback с GPU.
class SendLists {
    using Error = Lattice::Exception<SendLists>;

public:
    SendLists(size_t parts, uint32_t maxIndicesPerPart, Transfer::PoolLimits limits = {.buffers = 2},
              ResourceRole role = ResourceRole::Transient)
        : maxIndices_(maxIndicesPerPart), slices_(parts),
          buffer_({.parts = parts,
                   .bytes = std::max<uint64_t>(16, uint64_t(maxIndicesPerPart) * sizeof(uint32_t)),
                   .alignment = 64,
                   .schema = ArraySchema<uint32_t>::schema(),
                   .limits = limits,
                   .role = role}) {}

    size_t parts() const noexcept { return slices_.size(); }
    uint32_t maxIndices() const noexcept { return maxIndices_; }

    std::span<const SendEdgeSlice> slices(size_t part) const { return slices_.at(part); }
    void setSlices(size_t part, std::vector<SendEdgeSlice> slices) {
        for (const auto& s : slices) {
            if (uint64_t(s.offset) + s.count > maxIndices_)
                throw Error("SendEdgeSlice [{}, +{}) exceeds maxIndices {}", s.offset, s.count, maxIndices_);
        }
        slices_.at(part) = std::move(slices);
    }

    Buffer& buffer() noexcept { return buffer_; }
    const Buffer& buffer() const noexcept { return buffer_; }
    uint64_t id() const noexcept { return buffer_.id(); }
    std::shared_ptr<const std::atomic<bool>> aliveToken() const noexcept { return buffer_.aliveToken(); }

    void close() { buffer_.close(); }
    bool idle() const { return buffer_.idle(); }

private:
    uint32_t maxIndices_;
    std::vector<std::vector<SendEdgeSlice>> slices_;
    Buffer buffer_;
};

} // namespace Data
