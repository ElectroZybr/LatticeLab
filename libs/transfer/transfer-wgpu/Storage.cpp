#include "Storage.hpp"
#include <lattice-tools/Exception.hpp>
#include <algorithm>
#include <limits>

namespace Transfer::Wgpu {
using Error = Lattice::Exception<Storage>;
namespace {
::Wgpu::BufferDesc describe(Layout layout, ::Wgpu::Device& device, ::Wgpu::BufferUsage usage) {
    layout.validate();
    auto bytes = paddedBytes(layout.bytes);
    if (bytes > std::numeric_limits<std::size_t>::max() || bytes > device.limits().maxBufferSize ||
        ::Wgpu::has(usage, ::Wgpu::BufferUsage::MapRead) || ::Wgpu::has(usage, ::Wgpu::BufferUsage::MapWrite))
        throw Error("Unsupported GPU allocation size or mapping usage");
    return {.size = static_cast<std::size_t>(bytes), .usage = usage, .label = "Transfer/storage"};
}
bool contains(::Wgpu::BufferUsage actual, ::Wgpu::BufferUsage requested) {
    return (static_cast<std::uint64_t>(actual) & static_cast<std::uint64_t>(requested)) ==
           static_cast<std::uint64_t>(requested);
}
}
std::uint64_t paddedBytes(std::uint64_t bytes) {
    if (bytes > std::numeric_limits<std::uint64_t>::max() - 3) throw Error("GPU padding overflows size");
    return std::max(std::uint64_t{4}, (bytes + 3) & ~std::uint64_t{3});
}
Storage::Storage(DomainId domain, Layout layout, ::Wgpu::Device& device, ::Wgpu::BufferUsage usage)
    : StorageAPI(domain, layout), buffer_(device, describe(layout, device, usage)) {}
Provider::Provider(DomainId domain, ::Wgpu::Device& device, ::Wgpu::BufferUsage usage)
    : domain_(domain), device_(device), usage_(usage) {
    if (!domain.value) throw Error("Zero GPU domain identity");
}
WriteLease Provider::allocate(Layout layout, const StorageRequirementsAPI* requirements) {
    auto usage = usage_;
    if (requirements) {
        auto* gpu = dynamic_cast<const Requirements*>(requirements);
        if (!gpu) throw Error("Unsupported GPU requirements");
        usage = usage | gpu->usage;
    } else if (paddedBytes(layout.bytes) <= 65536 && !::Wgpu::has(usage, ::Wgpu::BufferUsage::MapRead) &&
               !::Wgpu::has(usage, ::Wgpu::BufferUsage::MapWrite)) {
        usage = usage | ::Wgpu::BufferUsage::Uniform;
    }
    return WriteLease{std::make_unique<Storage>(domain_, layout, device_, usage)};
}
bool Provider::acceptsAlias(const StorageAPI& storage, const StorageRequirementsAPI* requirements) const {
    auto* gpu = dynamic_cast<const Storage*>(&storage);
    auto requested = usage_;
    if (requirements) {
        auto* extra = dynamic_cast<const Requirements*>(requirements);
        if (!extra) return false;
        requested = requested | extra->usage;
    }
    return gpu && gpu->domain() == domain_ && &gpu->device() == &device_ && contains(gpu->buffer().usage(), requested);
}
const ::Wgpu::Buffer& buffer(const ReadLease& read) {
    auto* gpu = dynamic_cast<const Storage*>(&read.storage());
    if (!gpu) throw Error("Read lease is not GPU storage");
    return gpu->buffer();
}
::Wgpu::Buffer& buffer(WriteLease& write) {
    auto* gpu = dynamic_cast<Storage*>(&write.storage());
    if (!gpu) throw Error("Write lease is not GPU storage");
    return gpu->buffer();
}
}
