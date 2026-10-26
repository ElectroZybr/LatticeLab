#pragma once

#include <transfer/Source.hpp>
#include <wgpu/Resources.hpp>

namespace Transfer::Wgpu {
std::uint64_t paddedBytes(std::uint64_t logicalBytes);
inline constexpr auto DefaultUsage = ::Wgpu::BufferUsage::Storage |
    ::Wgpu::BufferUsage::CopySource | ::Wgpu::BufferUsage::CopyDestination;
struct Requirements final : StorageRequirementsAPI {
    explicit Requirements(::Wgpu::BufferUsage usage) : usage(usage) {}
    ::Wgpu::BufferUsage usage;
};
class Storage final : public StorageAPI {
public:
    Storage(DomainId domain, Layout layout, ::Wgpu::Device& device, ::Wgpu::BufferUsage usage);
    ::Wgpu::Device& device() const { return buffer_.device(); }
    const ::Wgpu::Buffer& buffer() const { return buffer_; }
    ::Wgpu::Buffer& buffer() { return buffer_; }
    std::uint64_t allocationBytes() const override { return buffer_.size(); }
private:
    ::Wgpu::Buffer buffer_;
};
class Provider final : public StorageProviderAPI {
public:
    Provider(DomainId domain, ::Wgpu::Device& device, ::Wgpu::BufferUsage usage = DefaultUsage);
    DomainId domain() const override { return domain_; }
    std::uint64_t allocationBytes(Layout layout) const override { return paddedBytes(layout.bytes); }
    ::Wgpu::Device& device() const { return device_; }
    ::Wgpu::BufferUsage usage() const { return usage_; }
    WriteLease allocate(Layout layout, const StorageRequirementsAPI* requirements = nullptr) override;
    bool acceptsAlias(const StorageAPI& storage,
                      const StorageRequirementsAPI* requirements = nullptr) const override;
private:
    DomainId domain_;
    ::Wgpu::Device& device_;
    ::Wgpu::BufferUsage usage_;
};
std::uint64_t paddedBytes(std::uint64_t logicalBytes);
const ::Wgpu::Buffer& buffer(const ReadLease& read);
::Wgpu::Buffer& buffer(WriteLease& write);
inline ::Wgpu::Buffer& buffer(Source::Write& write) { return buffer(write.lease()); }
}
