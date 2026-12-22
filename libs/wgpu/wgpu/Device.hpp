#pragma once

#include <optional>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <vector>
#include <memory>
#include <functional>
#include <exception>
#include <webgpu/webgpu.h>

namespace Wgpu {

class Buffer;
namespace Detail {
struct AsyncState;
struct LostState;
struct StagingPool;
}

/// A GPU adapter: its name and the PCI ids of the device, 0 when the backend does not say.
struct AdapterInfo {
    std::string name;
    uint32_t vendor = 0;
    uint32_t device = 0;
};

/// Owns the native instance and selects adapters.
class Instance final {
public:
    Instance();
    ~Instance();
    Instance(const Instance&) = delete;
    Instance& operator=(const Instance&) = delete;

    /// Request a device from the first available adapter; returns it with `adapter` set.
    /// `lost` receives the device's loss (Detail::LostState of its Device), or nothing.
    WGPUDevice createDevice(WGPUAdapter& adapter, Detail::LostState* lost = nullptr);
    /// Name of the adapter createDevice selects, e.g. "NVIDIA GeForce RTX 3060".
    std::string adapterName() { return adapterInfo().name; }
    /// The adapter createDevice selects.
    AdapterInfo adapterInfo();
    WGPUInstance native() const noexcept { return instance_; }

private:
    std::vector<WGPUAdapter> enumerateAdapters();

    WGPUInstance instance_ = nullptr;
};

struct ResourceInfo {
    uint64_t id = 0;
    std::string kind;
    std::string label;
    uint64_t bytes = 0;
};

/// Live GPU resources of one device. Thread-safe: resources are created on the render
/// thread while tooling reads snapshots from elsewhere.
class ResourceRegistry final {
public:
    uint64_t add(std::string kind, std::string label, uint64_t bytes);
    void remove(uint64_t id) noexcept;
    [[nodiscard]] std::vector<ResourceInfo> snapshot() const;
    [[nodiscard]] size_t size() const;
    [[nodiscard]] uint64_t bytes() const;
    /// Snapshot rendered as a text table.
    [[nodiscard]] std::string report() const;

private:
    mutable std::mutex mutex_;
    std::vector<ResourceInfo> live_;
    uint64_t next_ = 1;
};

/// Optional device capabilities, requested at creation when the adapter has them.
enum class Feature {
    Timestamps,       // GPU time at the beginning and end of passes (Timer)
    EncoderTimestamps // GPU time between commands of an encoder (copies)
};

/// What the device allows (requested at creation as the adapter's maxima).
struct DeviceLimits {
    uint64_t maxBufferSize = 0;
    uint64_t maxStorageBinding = 0;
    uint32_t storageBindingOffsetAlignment = 0;
    uint32_t minUniformBufferOffsetAlignment = 256;
    uint32_t maxWorkgroupsPerDimension = 0;
};

class Device final {
public:
    using Done = std::function<void(std::exception_ptr)>;
    /// Called once, on any thread, when the GPU is gone (driver reset, device removed); not on destruction.
    using Lost = std::function<void(const std::string& reason)>;
    explicit Device(Instance& instance);
    ~Device();
    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;

    /// Queue write: visible to work submitted after it. A large write goes through the device's own mapped
    /// staging buffers and is submitted at once; a small one waits in the queue for the next submit.
    void writeBuffer(Buffer& buffer, uint64_t offset, std::span<const std::byte> data);
    // Completes the queue prefix submitted before this call; later submissions do
    // not extend it. Callbacks run through serve(), outside native C++ exceptions.
    void onSubmittedWorkDone(Done done);
    void submitWrites(); // submit pending queue writes, no command list or host wait
    // Map a submitted readback buffer, consume its bytes, then unmap BEFORE done.
    // Consume's span is valid only during that call; buffer/device must outlive done.
    void mapReadAsync(Buffer& buffer, uint64_t size, std::function<void(std::span<const std::byte>)> consume,
                      Done done);
    void serve();                         // nonblocking, called on the device owner context
    std::size_t pendingCallbacks() const; // includes completions awaiting delivery through serve()
    std::exception_ptr callbackError() const;

    /// Copy `size` bytes of a GPU buffer (CopySource) back to the host; waits for the
    /// GPU. The mappable staging buffer is the device's own and is kept (creating one
    /// costs ~1 ms); it grows to the largest read.
    std::vector<std::byte> readBuffer(Buffer& buffer, uint64_t offset, uint64_t size);
    /// The same into the caller's memory (`out.size()` bytes): no allocation per read.
    void readBuffer(Buffer& buffer, uint64_t offset, std::span<std::byte> out);

    /// Wait until the GPU has finished all submitted work.
    void wait();

    /// Submit what writeBuffer has staged and wait for it: writeBuffer only copies into a
    /// staging area, the GPU copies to the buffer at the next submit. Measuring code calls
    /// this to keep a transfer inside its own phase.
    void flush();

    /// Handler of the loss; a device already lost calls it at once.
    void onLost(Lost lost);
    /// Why the device was lost; nothing while it works.
    std::optional<std::string> lost() const;

    bool has(Feature feature) const noexcept;
    DeviceLimits limits() const noexcept;
    /// Nanoseconds per timestamp tick.
    double timestampPeriod() const noexcept;

    WGPUDevice native() const noexcept { return device_; }
    WGPUAdapter adapter() const noexcept { return adapter_; }
    WGPUInstance instance() const noexcept { return instance_; }
    WGPUQueue queue() const noexcept { return queue_; }

    ResourceRegistry& resources() noexcept { return resources_; }
    const ResourceRegistry& resources() const noexcept { return resources_; }

private:
    // Allocate callback state before submitting, so failure cannot release pins
    // while accepted commands are still using their storage.
    void submitTracked(WGPUCommandBuffer commands, Done done);
    friend class CommandList;
    std::unique_ptr<Detail::LostState> lost_;
    WGPUAdapter adapter_ = nullptr;
    WGPUInstance instance_ = nullptr;
    WGPUDevice device_ = nullptr;
    WGPUQueue queue_ = nullptr;
    ResourceRegistry resources_;
    // readBuffer's staging buffer: device-internal, not a registered resource.
    std::mutex readbackMutex_;
    WGPUBuffer readback_ = nullptr;
    uint64_t readbackSize_ = 0;
    std::shared_ptr<Detail::StagingPool> staging_;
    std::shared_ptr<Detail::AsyncState> async_;
};

/// Uncaptured WGPU errors (validation, out of memory) of all devices since start.
/// Errors are also logged; tests compare the count before and after.
uint64_t errorCount() noexcept;

/// RAII registration of a resource in its device's registry.
class Tracked {
public:
    Tracked(Device& device, std::string kind, std::string label, uint64_t bytes)
        : device_(device), id_(device.resources().add(std::move(kind), std::move(label), bytes)) {}
    ~Tracked() { device_.resources().remove(id_); }
    Tracked(const Tracked&) = delete;
    Tracked& operator=(const Tracked&) = delete;

    Device& device() const noexcept { return device_; }

private:
    Device& device_;
    uint64_t id_;
};

}
