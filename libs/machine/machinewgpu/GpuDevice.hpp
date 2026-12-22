#pragma once

#include <memory>
#include <string>

#include <Lattice/kernel/Status.hpp>
#include <machine/DeviceAPI.hpp>
#include <machine/Events.hpp>
#include <transfer-wgpu/Domain.hpp>
#include <wgpu/Device.hpp>

namespace Machine {

/// One GPU: its adapter from the instance shared by every GPU of the process, the device
/// and its memory as a domain. Everything runs on the host; serve() serves both the
/// deliveries and the device's completions.
class GpuDevice final : public DeviceAPI {
public:
    GpuDevice(std::shared_ptr<Wgpu::Instance> gpuInstance, Transfer::DomainId id, std::shared_ptr<Events> events)
        : gpuInstance_(std::move(gpuInstance)), adapter_(gpuInstance_->adapterInfo()), events_(std::move(events)),
          device_(*gpuInstance_), memory_(id, device_, *events_, events_.get()) {
        device_.onLost([this](const std::string& reason) { status.set(Lattice::Status::State::Lost, reason); });
    }

    /// Up while the GPU works; lost with the driver's reason when it is gone (reset, removed).
    Lattice::Status status;

    Transfer::Wgpu::Domain& memory() override { return memory_; }
    Wgpu::Device& device() noexcept { return device_; }
    const std::string& adapter() const noexcept { return adapter_.name; }
    const Wgpu::AdapterInfo& adapterInfo() const noexcept { return adapter_; }

private:
    std::shared_ptr<Wgpu::Instance> gpuInstance_;
    Wgpu::AdapterInfo adapter_;
    std::shared_ptr<Events> events_;
    Wgpu::Device device_;
    Transfer::Wgpu::Domain memory_;
};

}
