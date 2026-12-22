#pragma once

#include <array>
#include <cstdint>
#include <span>

#include <data/Halo.hpp>
#include <data/SendLists.hpp>
#include <lattice-tools/Exception.hpp>
#include <wgpu/Resources.hpp>
#include <wgpu/ShaderSpec.hpp>

namespace Data::Wgpu {

inline constexpr std::array<::Wgpu::ShaderConstantCheck, 2> kHaloConstants{{{"WORKGROUP", 64}, {"HEADER_WORDS", 4}}};

inline const ::Wgpu::ShaderSpec kGatherRowsShader{
    .moduleDir = DATA_SHADERS,
    .file = "GatherRows.wgsl",
    .entry = "main",
    .workgroupSize = 64,
    .constants = kHaloConstants,
};

inline const ::Wgpu::ShaderSpec kAppendRowsShader{
    .moduleDir = DATA_SHADERS,
    .file = "AppendRows.wgsl",
    .entry = "main",
    .workgroupSize = 64,
    .constants = kHaloConstants,
};

/// Невладеющий GPU-вид списков отправки `Data::SendLists` одной части.
class SendLists {
public:
    SendLists(const ::Wgpu::Buffer& buffer, std::span<const SendEdgeSlice> slices)
        : buffer_(&buffer), slices_(slices) {}

    const ::Wgpu::Buffer& buffer() const noexcept { return *buffer_; }
    uint64_t size() const noexcept { return buffer_->size(); }
    size_t edges() const noexcept { return slices_.size(); }
    uint32_t offset(size_t edgeIdx) const {
        if (edgeIdx >= slices_.size())
            throw Lattice::Exception<SendLists>("edge index {} out of range ({})", edgeIdx, slices_.size());
        return slices_[edgeIdx].offset;
    }
    uint32_t count(size_t edgeIdx) const {
        if (edgeIdx >= slices_.size())
            throw Lattice::Exception<SendLists>("edge index {} out of range ({})", edgeIdx, slices_.size());
        return slices_[edgeIdx].count;
    }

private:
    const ::Wgpu::Buffer* buffer_;
    std::span<const SendEdgeSlice> slices_;
};

/// Невладеющий GPU-вид упакованного пакета строк поля `Data::FieldPacket<Tag>`.
template<class Tag>
class FieldPacket {
public:
    using FieldTag = Tag;

    FieldPacket(const ::Wgpu::Buffer& buffer, uint64_t capacityBytes, uint64_t* actualBytes = nullptr)
        : buffer_(&buffer), capacityBytes_(capacityBytes), maxRows_(Data::FieldPacket<Tag>::maxRowsIn(capacityBytes)),
          actualBytes_(actualBytes) {}

    const ::Wgpu::Buffer& buffer() const noexcept { return *buffer_; }
    uint64_t size() const noexcept { return capacityBytes_; }
    uint64_t capacityBytes() const noexcept { return capacityBytes_; }
    size_t maxRows() const noexcept { return maxRows_; }
    size_t rows() const noexcept {
        if (!actualBytes_ || *actualBytes_ <= sizeof(FieldPacketHeader)) return 0;
        if constexpr (Data::FieldPacket<Tag>::RowBytes >= 4) {
            return size_t((*actualBytes_ - sizeof(FieldPacketHeader)) / Data::FieldPacket<Tag>::RowBytes);
        } else {
            return 0;
        }
    }
    void setRows(size_t r) const {
        if (r > maxRows_) throw Lattice::Exception<FieldPacket>("{} packet rows exceed capacity {}", r, maxRows_);
        if (actualBytes_) *actualBytes_ = r == 0 ? sizeof(FieldPacketHeader) : Data::FieldPacket<Tag>::packetBytes(r);
    }

private:
    const ::Wgpu::Buffer* buffer_;
    uint64_t capacityBytes_;
    size_t maxRows_;
    uint64_t* actualBytes_;
};

} // namespace Data::Wgpu
