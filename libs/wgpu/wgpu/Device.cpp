#include <mutex>
#include "Device.hpp"
#include "CommandList.hpp"
#include "Resources.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <format>
#include <string_view>
#include <utility>

#include <lattice-tools/Exception.hpp>
#include <lattice-logger/Logger.hpp>

namespace Wgpu {

namespace Detail {

struct AsyncCallback;

struct AsyncState {
    std::atomic<std::size_t> pending{};
    std::mutex mutex;
    std::exception_ptr error;
    AsyncCallback* ready = nullptr;
    AsyncCallback* tail = nullptr;
    ~AsyncState();
};

struct AsyncCallback {
    std::shared_ptr<AsyncState> state;
    Device::Done done;
    WGPUBuffer mapped{};
    std::uint64_t size{};
    std::function<void(std::span<const std::byte>)> consume;
    std::exception_ptr error;
    AsyncCallback* next = nullptr;
    ~AsyncCallback() {
        if (mapped) wgpuBufferRelease(mapped);
    }
    // A callback may come from another thread or from inside a call into WebGPU.
    // Enqueue without allocating; application code runs only from serve().
    void enqueue(std::exception_ptr result) noexcept {
        error = std::move(result);
        auto owner = std::move(state);
        std::lock_guard lock(owner->mutex);
        if (owner->tail)
            owner->tail->next = this;
        else
            owner->ready = this;
        owner->tail = this;
    }
    void complete(AsyncState& owner) noexcept {
        if (mapped) {
            if (!error) {
                try {
                    auto* bytes = static_cast<const std::byte*>(wgpuBufferGetConstMappedRange(mapped, 0, size));
                    if (!bytes) throw Lattice::Exception<Device>("Readback mapping returned no bytes");
                    consume({bytes, static_cast<std::size_t>(size)});
                } catch (...) { error = std::current_exception(); }
                wgpuBufferUnmap(mapped);
            }
            wgpuBufferRelease(mapped);
            mapped = nullptr;
        }
        consume = {};
        --owner.pending;
        try {
            done(std::move(error));
        } catch (...) {
            std::lock_guard lock(owner.mutex);
            owner.error = std::current_exception();
        }
    }
};

AsyncState::~AsyncState() {
    while (ready) {
        auto* next = ready->next;
        delete ready;
        ready = next;
    }
}
}

namespace Detail {
// Mapped staging buffers of large writes. A used one is mapped again in the background and comes back when the
// GPU has copied out of it; a write that finds none ready makes a new one.
struct StagingPool {
    struct Entry {
        WGPUBuffer buffer = nullptr;
        uint64_t size = 0;
        bool ready = false; // mapped and not in use
    };
    std::mutex mutex;
    std::vector<Entry> entries;

    ~StagingPool() {
        for (auto& entry : entries) wgpuBufferRelease(entry.buffer);
    }

    // The smallest ready entry of at least `size`, taken out of the pool; or a new one, mapped at creation.
    Entry take(WGPUDevice device, uint64_t size) {
        {
            std::lock_guard lock(mutex);
            Entry* best = nullptr;
            for (auto& entry : entries)
                if (entry.ready && entry.size >= size && (!best || entry.size < best->size)) best = &entry;
            if (best) {
                best->ready = false;
                return *best;
            }
        }
        WGPUBufferDescriptor desc{};
        desc.label = {"staging", 7};
        desc.size = size;
        desc.usage = WGPUBufferUsage_MapWrite | WGPUBufferUsage_CopySrc;
        desc.mappedAtCreation = true;
        Entry entry{wgpuDeviceCreateBuffer(device, &desc), size, false};
        if (!entry.buffer)
            throw Lattice::Exception<Device>("writeBuffer: cannot create a staging buffer of {} bytes", size);
        std::lock_guard lock(mutex);
        entries.push_back(entry);
        return entry;
    }

    // Map a used entry again; it is ready once the copy out of it is done.
    static void recycle(const std::shared_ptr<StagingPool>& pool, Entry entry) {
        struct Return {
            std::weak_ptr<StagingPool> pool;
            WGPUBuffer buffer;
        };
        WGPUBufferMapCallbackInfo callback{};
        callback.mode = WGPUCallbackMode_AllowProcessEvents;
        callback.userdata1 = new Return{pool, entry.buffer};
        callback.callback = [](WGPUMapAsyncStatus status, WGPUStringView, void* data, void*) {
            std::unique_ptr<Return> back{static_cast<Return*>(data)};
            const auto owner = back->pool.lock();
            if (!owner || status != WGPUMapAsyncStatus_Success) return;
            std::lock_guard lock(owner->mutex);
            for (auto& entry : owner->entries)
                if (entry.buffer == back->buffer) entry.ready = true;
        };
        wgpuBufferMapAsync(entry.buffer, WGPUMapMode_Write, 0, entry.size, callback);
    }
};
}

// Below this a write goes through the queue: Dawn stages small writes in its own ring.
constexpr uint64_t StagedWrite = 1 << 20;
// A large write is copied in pieces of this size (all staging buffers are this big).
constexpr uint64_t StagingChunk = 8 << 20;

namespace {
std::atomic<uint64_t> errors{0};
}

uint64_t errorCount() noexcept { return errors.load(std::memory_order_relaxed); }

Instance::Instance() {
    // Timed waits: wait() blocks on the queue without spinning.
    const WGPUInstanceFeatureName timed = WGPUInstanceFeatureName_TimedWaitAny;
    WGPUInstanceDescriptor desc{};
    desc.requiredFeatureCount = 1;
    desc.requiredFeatures = &timed;
    instance_ = wgpuCreateInstance(&desc);
    if (!instance_) throw Lattice::Exception<Instance>("failed to create instance");
}

Instance::~Instance() {
    if (instance_) wgpuInstanceRelease(instance_);
}

// The adapter WebGPU recommends for high performance: the discrete GPU when there is one.
std::vector<WGPUAdapter> Instance::enumerateAdapters() {
    struct Request {
        WGPUAdapter adapter = nullptr;
        std::atomic_bool done = false;
    } request;
    WGPURequestAdapterOptions options{};
    options.powerPreference = WGPUPowerPreference_HighPerformance;
    WGPURequestAdapterCallbackInfo callback{};
    callback.mode = WGPUCallbackMode_AllowProcessEvents;
    callback.callback = [](WGPURequestAdapterStatus status, WGPUAdapter adapter, WGPUStringView, void* data, void*) {
        auto& self = *static_cast<Request*>(data);
        if (status == WGPURequestAdapterStatus_Success) self.adapter = adapter;
        self.done.store(true, std::memory_order_release);
    };
    callback.userdata1 = &request;
    wgpuInstanceRequestAdapter(instance_, &options, callback);
    while (!request.done.load(std::memory_order_acquire)) wgpuInstanceProcessEvents(instance_);
    if (!request.adapter) return {};
    WGPUAdapterInfo info{};
    if (wgpuAdapterGetInfo(request.adapter, &info) == WGPUStatus_Success) {
        const bool emptyBackend =
            info.backendType == WGPUBackendType_Null || info.backendType == WGPUBackendType_Undefined;
        wgpuAdapterInfoFreeMembers(info);
        if (emptyBackend) {
            wgpuAdapterRelease(request.adapter);
            return {};
        }
    }
    return {request.adapter};
}

AdapterInfo Instance::adapterInfo() {
    auto adapters = enumerateAdapters();
    if (adapters.empty()) throw Lattice::Exception<Instance>("no GPU adapters found");
    WGPUAdapterInfo native{};
    AdapterInfo info;
    if (wgpuAdapterGetInfo(adapters.front(), &native) == WGPUStatus_Success) {
        info.name.assign(native.device.data, native.device.length);
        info.vendor = native.vendorID;
        info.device = native.deviceID;
        wgpuAdapterInfoFreeMembers(native);
    }
    for (auto adapter : adapters) wgpuAdapterRelease(adapter);
    if (info.name.empty()) info.name = "device";
    return info;
}

namespace Detail {
struct LostState {
    std::mutex mutex;
    std::optional<std::string> reason;
    Device::Lost handler;

    void report(std::string text) {
        Device::Lost call;
        {
            std::lock_guard lock(mutex);
            if (reason) return;
            reason = std::move(text);
            call = handler;
        }
        if (call) call(*reason);
    }
};
}

WGPUDevice Instance::createDevice(WGPUAdapter& selectedAdapter, Detail::LostState* lost) {
    auto adapters = enumerateAdapters();
    struct AdapterCleanup {
        std::vector<WGPUAdapter>& adapters;
        ~AdapterCleanup() {
            for (auto adapter : adapters) wgpuAdapterRelease(adapter);
        }
    } cleanup{adapters};

    if (adapters.empty()) throw Lattice::Exception<Instance>("no GPU adapters found");
    const auto adapter = adapters.front();

    // Timestamps (GPU time of passes and copies) when the adapter has them: measuring
    // tools use them, everything else works without. Implicit synchronization: the device
    // is used from the host, simulation and transfer threads. Shared texture memory and
    // fences: frames handed to another process without a copy.
    std::vector<WGPUFeatureName> features;
    for (const auto feature :
         {WGPUFeatureName_TimestampQuery, WGPUFeatureName_ChromiumExperimentalTimestampQueryInsidePasses,
          WGPUFeatureName_ImplicitDeviceSynchronization, WGPUFeatureName_SharedTextureMemoryDmaBuf,
          WGPUFeatureName_SharedFenceSyncFD, WGPUFeatureName_DawnDrmFormatCapabilities})
        if (wgpuAdapterHasFeature(adapter, feature)) features.push_back(feature);

    // The adapter's own limits instead of WebGPU's defaults (256 MB buffers, 128 MB storage
    // bindings): a table of millions of particles needs more.
    WGPULimits limits{};
    const bool haveLimits = wgpuAdapterGetLimits(adapter, &limits) == WGPUStatus_Success;
    limits.nextInChain = nullptr;

    // Native desktop app: disable WebGPU's browser side-channel timestamp quantization so GPU
    // pass timers keep hardware precision instead of snapping to 16.384/65.536 us buckets.
    constexpr const char* kDisabledToggles[] = {"timestamp_quantization"};
    WGPUDawnTogglesDescriptor toggles{};
    toggles.chain.sType = WGPUSType_DawnTogglesDescriptor;
    toggles.disabledToggleCount = 1;
    toggles.disabledToggles = kDisabledToggles;

    WGPUDeviceDescriptor desc{};
    desc.nextInChain = &toggles.chain;
    desc.requiredFeatureCount = features.size();
    desc.requiredFeatures = features.data();
    if (haveLimits) desc.requiredLimits = &limits;
    desc.deviceLostCallbackInfo.mode = WGPUCallbackMode_AllowSpontaneous;
    desc.deviceLostCallbackInfo.userdata1 = lost;
    desc.deviceLostCallbackInfo.callback = [](WGPUDevice const*, WGPUDeviceLostReason reason, WGPUStringView message,
                                              void* state, void*) {
        // Releasing the device or the instance is how it ends, not a loss.
        if (reason == WGPUDeviceLostReason_Destroyed || reason == WGPUDeviceLostReason_CallbackCancelled) return;
        std::string text(message.data, message.length);
        Logger::error("WGPU", "device lost ({}): {}", static_cast<int>(reason), text);
        if (state) static_cast<Detail::LostState*>(state)->report(text.empty() ? "device lost" : text);
    };

    desc.uncapturedErrorCallbackInfo.callback = [](WGPUDevice const*, WGPUErrorType type, WGPUStringView message, void*,
                                                   void*) {
        errors.fetch_add(1, std::memory_order_relaxed);
        Logger::error("WGPU", "error ({}): {}", static_cast<int>(type), std::string_view(message.data, message.length));
    };

    struct UserData {
        WGPUDevice device = nullptr;
        std::string error;
        std::atomic_bool done = false;
    } data;

    WGPURequestDeviceCallbackInfo callback{};
    callback.mode = WGPUCallbackMode_AllowSpontaneous;
    callback.callback = [](WGPURequestDeviceStatus status, WGPUDevice device, WGPUStringView message, void* userdata1,
                           void*) {
        auto* data = static_cast<UserData*>(userdata1);
        if (status == WGPURequestDeviceStatus_Success)
            data->device = device;
        else
            data->error = std::string(message.data, message.length);
        data->done.store(true, std::memory_order_release);
    };

    callback.userdata1 = &data;

    wgpuAdapterRequestDevice(adapter, &desc, callback);
    while (!data.done.load(std::memory_order_acquire)) wgpuInstanceProcessEvents(instance_);

    if (!data.device) throw Lattice::Exception<Instance>("failed to create device: {}", data.error);

    wgpuAdapterAddRef(adapter);
    selectedAdapter = adapter;
    return data.device;
}

uint64_t ResourceRegistry::add(std::string kind, std::string label, uint64_t bytes) {
    std::lock_guard lock(mutex_);
    const uint64_t id = next_++;
    live_.push_back({id, std::move(kind), std::move(label), bytes});
    return id;
}

void ResourceRegistry::remove(uint64_t id) noexcept {
    std::lock_guard lock(mutex_);
    std::erase_if(live_, [id](const ResourceInfo& info) { return info.id == id; });
}

std::vector<ResourceInfo> ResourceRegistry::snapshot() const {
    std::lock_guard lock(mutex_);
    return live_;
}

size_t ResourceRegistry::size() const {
    std::lock_guard lock(mutex_);
    return live_.size();
}

uint64_t ResourceRegistry::bytes() const {
    std::lock_guard lock(mutex_);
    uint64_t total = 0;
    for (const auto& info : live_) total += info.bytes;
    return total;
}

std::string ResourceRegistry::report() const {
    const auto rows = snapshot();
    size_t kindWidth = 4, labelWidth = 5;
    uint64_t total = 0;
    for (const auto& row : rows) {
        kindWidth = std::max(kindWidth, row.kind.size());
        labelWidth = std::max(labelWidth, row.label.size());
        total += row.bytes;
    }
    std::string text =
        std::format("{:>4}  {:<{}}  {:<{}}  {:>10}\n", "id", "kind", kindWidth, "label", labelWidth, "bytes");
    for (const auto& row : rows)
        text += std::format("{:>4}  {:<{}}  {:<{}}  {:>10}\n", row.id, row.kind, kindWidth, row.label, labelWidth,
                            row.bytes ? std::to_string(row.bytes) : std::string{"-"});
    text += std::format("{} live, {} bytes", rows.size(), total);
    return text;
}

Device::Device(Instance& instance)
    : lost_(std::make_unique<Detail::LostState>()), staging_(std::make_shared<Detail::StagingPool>()),
      async_(std::make_shared<Detail::AsyncState>()) {
    device_ = instance.createDevice(adapter_, lost_.get());
    instance_ = instance.native();
    wgpuInstanceAddRef(instance_);
    queue_ = wgpuDeviceGetQueue(device_);
}

void Device::onLost(Lost lost) {
    std::optional<std::string> already;
    {
        std::lock_guard lock(lost_->mutex);
        lost_->handler = lost;
        already = lost_->reason;
    }
    if (already && lost) lost(*already);
}

std::optional<std::string> Device::lost() const {
    std::lock_guard lock(lost_->mutex);
    return lost_->reason;
}

Device::~Device() {
    if (async_->pending.load()) Logger::warning("WGPU", "device destroyed with pending asynchronous callbacks");
    if (const auto leaked = resources_.snapshot(); !leaked.empty()) {
        Logger::warning("WGPU", "device destroyed with {} live resources", leaked.size());
        for (const auto& info : leaked) Logger::warning("WGPU", "  {} '{}'", info.kind, info.label);
    }
    if (readback_) wgpuBufferRelease(readback_);
    staging_.reset();
    if (queue_) wgpuQueueRelease(queue_);
    if (device_) wgpuDeviceRelease(device_);
    if (adapter_) wgpuAdapterRelease(adapter_);
    if (instance_) wgpuInstanceRelease(instance_);
}

// Dawn's own path for a large write allocates new staging memory every time (16 ms for 40 MB on the CPU); reused
// mapped buffers cost a memcpy into them and the copy on the GPU. In chunks, so that the GPU copies one while the
// next is filled.
void Device::writeBuffer(Buffer& buffer, uint64_t offset, std::span<const std::byte> data) {
    if (data.size() < StagedWrite || data.size() % 4) {
        wgpuQueueWriteBuffer(queue_, buffer.native(), offset, data.data(), data.size());
        return;
    }
    wgpuInstanceProcessEvents(instance_);
    for (uint64_t at = 0; at < data.size(); at += StagingChunk) {
        const uint64_t size = std::min<uint64_t>(StagingChunk, data.size() - at);
        auto staging = staging_->take(device_, StagingChunk);
        std::memcpy(wgpuBufferGetMappedRange(staging.buffer, 0, size), data.data() + at, size);
        wgpuBufferUnmap(staging.buffer);
        CommandList commands{*this};
        wgpuCommandEncoderCopyBufferToBuffer(commands.encoder(), staging.buffer, 0, buffer.native(), offset + at, size);
        commands.submit();
        Detail::StagingPool::recycle(staging_, staging);
    }
}

bool Device::has(Feature feature) const noexcept {
    switch (feature) {
    case Feature::Timestamps: return wgpuDeviceHasFeature(device_, WGPUFeatureName_TimestampQuery);
    case Feature::EncoderTimestamps:
        return wgpuDeviceHasFeature(device_, WGPUFeatureName_ChromiumExperimentalTimestampQueryInsidePasses);
    }
    return false;
}

DeviceLimits Device::limits() const noexcept {
    WGPULimits limits{};
    if (wgpuDeviceGetLimits(device_, &limits) != WGPUStatus_Success) return {};
    return {.maxBufferSize = limits.maxBufferSize,
            .maxStorageBinding = limits.maxStorageBufferBindingSize,
            .storageBindingOffsetAlignment = limits.minStorageBufferOffsetAlignment,
            .minUniformBufferOffsetAlignment = limits.minUniformBufferOffsetAlignment,
            .maxWorkgroupsPerDimension = limits.maxComputeWorkgroupsPerDimension};
}

// Dawn resolves timestamps in nanoseconds.
double Device::timestampPeriod() const noexcept { return 1.0; }

// Until the queue has done everything submitted so far.
void Device::wait() {
    WGPUQueueWorkDoneCallbackInfo callback{};
    callback.mode = WGPUCallbackMode_WaitAnyOnly;
    callback.callback = [](WGPUQueueWorkDoneStatus, WGPUStringView, void*, void*) {};
    WGPUFutureWaitInfo future{wgpuQueueOnSubmittedWorkDone(queue_, callback), false};
    wgpuInstanceWaitAny(instance_, 1, &future, UINT64_MAX);
}

void Device::flush() {
    CommandList{*this}.submit();
    wait();
}

void Device::readBuffer(Buffer& buffer, uint64_t offset, std::span<std::byte> out) {
    const uint64_t size = out.size();
    if (offset % 4 || size % 4)
        throw Lattice::Exception<Device>("readBuffer: offset {} and size {} must be multiples of 4", offset, size);
    if (offset + size > buffer.size())
        throw Lattice::Exception<Device>("readBuffer: {} bytes at {} exceed the buffer of {}", size, offset,
                                         buffer.size());
    if (!size) return;

    std::lock_guard lock(readbackMutex_);
    if (!readback_ || readbackSize_ < size) {
        if (readback_) wgpuBufferRelease(readback_);
        WGPUBufferDescriptor desc{};
        desc.label = {"readback", 8};
        desc.size = std::max(size, readbackSize_ * 2);
        desc.usage = WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst;
        readback_ = wgpuDeviceCreateBuffer(device_, &desc);
        if (!readback_)
            throw Lattice::Exception<Device>("readBuffer: cannot create a staging buffer of {} bytes", desc.size);
        readbackSize_ = desc.size;
    }
    CommandList commands{*this};
    wgpuCommandEncoderCopyBufferToBuffer(commands.encoder(), buffer.native(), offset, readback_, 0, size);
    commands.submit();

    struct Mapping { WGPUMapAsyncStatus status = WGPUMapAsyncStatus_Error; } mapping;
    WGPUBufferMapCallbackInfo callback{};
    callback.mode = WGPUCallbackMode_WaitAnyOnly;
    callback.callback = [](WGPUMapAsyncStatus status, WGPUStringView, void* data, void*) {
        static_cast<Mapping*>(data)->status = status;
    };
    callback.userdata1 = &mapping;
    WGPUFutureWaitInfo future{wgpuBufferMapAsync(readback_, WGPUMapMode_Read, 0, size, callback), false};
    if (wgpuInstanceWaitAny(instance_, 1, &future, UINT64_MAX) != WGPUWaitStatus_Success)
        throw Lattice::Exception<Device>("readBuffer: wait failed");
    if (mapping.status != WGPUMapAsyncStatus_Success)
        throw Lattice::Exception<Device>("readBuffer: mapping failed ({})", static_cast<int>(mapping.status));
    const auto* data = static_cast<const std::byte*>(wgpuBufferGetConstMappedRange(readback_, 0, size));
    std::copy(data, data + size, out.begin());
    wgpuBufferUnmap(readback_);
}

std::vector<std::byte> Device::readBuffer(Buffer& buffer, uint64_t offset, uint64_t size) {
    std::vector<std::byte> result(size);
    readBuffer(buffer, offset, result);
    return result;
}

}

namespace Wgpu {
void Device::onSubmittedWorkDone(Done done) { submitTracked(nullptr, std::move(done)); }
void Device::submitTracked(WGPUCommandBuffer commands, Done done) {
    using Error = Lattice::Exception<Device>;
    if (!done) throw Error("Empty submission callback");
    auto data = std::make_unique<Detail::AsyncCallback>();
    data->state = async_;
    data->done = std::move(done);
    WGPUQueueWorkDoneCallbackInfo callback{};
    callback.mode = WGPUCallbackMode_AllowProcessEvents;
    callback.userdata1 = data.get();
    callback.callback = [](WGPUQueueWorkDoneStatus status, WGPUStringView, void* user, void*) {
        auto* self = static_cast<Detail::AsyncCallback*>(user);
        std::exception_ptr error;
        if (status != WGPUQueueWorkDoneStatus_Success) {
            try {
                throw Error("Submission failed ({})", static_cast<int>(status));
            } catch (...) { error = std::current_exception(); }
        }
        self->enqueue(error);
    };
    ++async_->pending;
    auto* raw = data.release();
    callback.userdata1 = raw;
    if (commands) wgpuQueueSubmit(queue_, 1, &commands);
    wgpuQueueOnSubmittedWorkDone(queue_, callback);
}
void Device::mapReadAsync(Buffer& buffer, uint64_t size, std::function<void(std::span<const std::byte>)> consume,
                          Done done) {
    using Error = Lattice::Exception<Device>;
    if (&buffer.device() != this || !Wgpu::has(buffer.usage(), BufferUsage::MapRead) || !size || size % 4 ||
        size > buffer.size() || !consume || !done)
        throw Error("Invalid asynchronous readback mapping");
    auto data = std::make_unique<Detail::AsyncCallback>();
    data->state = async_;
    data->done = std::move(done);
    data->consume = std::move(consume);
    data->size = size;
    data->mapped = buffer.native();
    wgpuBufferAddRef(data->mapped);
    WGPUBufferMapCallbackInfo callback{};
    callback.mode = WGPUCallbackMode_AllowProcessEvents;
    callback.callback = [](WGPUMapAsyncStatus status, WGPUStringView, void* user, void*) {
        auto* self = static_cast<Detail::AsyncCallback*>(user);
        std::exception_ptr error;
        if (status != WGPUMapAsyncStatus_Success) {
            try {
                throw Error("Readback mapping failed ({})", static_cast<int>(status));
            } catch (...) { error = std::current_exception(); }
        }
        self->enqueue(error);
    };
    ++async_->pending;
    callback.userdata1 = data.release();
    wgpuBufferMapAsync(buffer.native(), WGPUMapMode_Read, 0, size, callback);
}
void Device::serve() {
    // Callback code may release its owner; do not access Device fields afterwards.
    const auto nativeDevice = device_;
    const auto nativeInstance = instance_;
    const auto state = async_;
    wgpuDeviceAddRef(nativeDevice);
    wgpuInstanceAddRef(nativeInstance);
    wgpuDeviceTick(nativeDevice);
    wgpuInstanceProcessEvents(nativeInstance);
    Detail::AsyncCallback* ready;
    {
        std::lock_guard lock(state->mutex);
        ready = std::exchange(state->ready, nullptr);
        state->tail = nullptr;
    }
    while (ready) {
        std::unique_ptr<Detail::AsyncCallback> current{ready};
        ready = ready->next;
        current->complete(*state);
    }
    wgpuDeviceRelease(nativeDevice);
    wgpuInstanceRelease(nativeInstance);
}
void Device::submitWrites() { wgpuQueueSubmit(queue_, 0, nullptr); }
std::size_t Device::pendingCallbacks() const { return async_->pending.load(); }
std::exception_ptr Device::callbackError() const {
    std::lock_guard lock(async_->mutex);
    return async_->error;
}
}
