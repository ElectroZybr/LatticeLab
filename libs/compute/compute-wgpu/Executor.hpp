#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include <compute/ExecutorAPI.hpp>
#include <compute/Runtime.hpp>
#include <machinewgpu/GpuDevice.hpp>
#include <wgpu/CommandList.hpp>
#include <wgpu/Device.hpp>
#include <wgpu/Resources.hpp>
#include <wgpu/ShaderSpec.hpp>
#include <wgpu/Timer.hpp>

#include "Pass.hpp"

namespace Compute {

/// Исполнитель WebGPU-устройства: владеет кэшем пайплайнов, `BindingSet` и кольцевым uniform-буфером
/// с dynamic uniform offsets. Освобождает все GPU-ресурсы в `~WgpuExecutor()`.
class WgpuExecutor final : public BackendExecutorAPI {
public:
    explicit WgpuExecutor(Machine::GpuDevice& device);
    WgpuExecutor(::Wgpu::Device& device, Transfer::DomainAPI& memory);
    ~WgpuExecutor() override;

    std::string_view backend() const noexcept override { return WgpuBackend::name; }
    Transfer::DomainAPI& memory() noexcept override { return memory_; }
    void serve() override;
    void wait() override;
    bool supportsHardwareTimings() const noexcept override;
    void beginTimingBatch() override;
    void setNextOpTiming(uint32_t opId, bool enabled) override;
    std::vector<OpTimingSpan> readTimingBatch() override;
    void writeBytes(Transfer::WriteLease& dst, std::span<const std::byte> src) override;
    void readBytes(const Transfer::ReadLease& src, std::span<std::byte> dst) override;
    Transfer::Completion reduceBuffer(ReduceOp op, const Transfer::ReadLease& src, Transfer::WriteLease& dst,
                                      uint64_t dataBytes) override;
    void warmup(const ImplEntry& impl, std::string_view opPath) override;
    Transfer::Completion execute(const ImplEntry& impl, std::string_view opPath, size_t part, Data::PartMeta meta,
                                 std::span<const ExecArg> args) override;

    ::Wgpu::Device& device() noexcept { return device_; }

    /// Запись временного uniform-слота в кольцевой буфер; возвращает `(ringBuffer, dynamicOffset, slotSize)`.
    struct RingSlice {
        const ::Wgpu::Buffer* buffer = nullptr;
        uint32_t offset = 0;
        uint32_t slotSize = 0;
    };
    RingSlice writeRingUniform(::Wgpu::CommandList& commands, std::span<const std::byte> data);

    struct CachedPipeline;
    CachedPipeline& getOrCreatePipeline(const ::Wgpu::ShaderSpec& spec);
    void dispatch(CachedPipeline& cached, ::Wgpu::CommandList& commands, uint64_t count,
                  std::span<const WgpuDispatchArg> args);

private:
    ::Wgpu::Device& device_;
    Transfer::DomainAPI& memory_;
    uint32_t uniformAlignment_ = 256;
    struct State;
    std::unique_ptr<State> state_;
};

namespace Wgpu {

inline std::unique_ptr<BackendExecutorAPI> makeExecutor(Machine::GpuDevice& gpu) {
    return std::make_unique<WgpuExecutor>(gpu);
}

inline void addDevice(Runtime& rt, std::string id, Machine::GpuDevice& gpu) {
    rt.addDevice(std::move(id), makeExecutor(gpu));
}

} // namespace Wgpu

} // namespace Compute
