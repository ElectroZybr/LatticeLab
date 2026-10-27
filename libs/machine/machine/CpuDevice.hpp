#pragma once

#include <memory>

#include <lattice-sysinfo/SystemInfo.hpp>
#include <transfercpu/Domain.hpp>

#include "DeviceAPI.hpp"
#include "Events.hpp"

namespace Machine {

/// The processors and memory of one NUMA node: a domain of host memory. `host` marks the
/// one the host thread works in.
class CpuDevice final : public DeviceAPI {
public:
    CpuDevice(Lattice::SystemInfo::MemoryNodeInfo numa, Transfer::DomainId id, std::shared_ptr<Events> events,
              bool host)
        : numa_(std::move(numa)), events_(std::move(events)), memory_(id, *events_, events_.get()), host_(host) {}

    Transfer::Cpu::Domain& memory() override { return memory_; }
    const Lattice::SystemInfo::MemoryNodeInfo& numa() const noexcept { return numa_; }
    bool host() const noexcept { return host_; }

private:
    Lattice::SystemInfo::MemoryNodeInfo numa_;
    std::shared_ptr<Events> events_;
    Transfer::Cpu::Domain memory_;
    bool host_;
};

}
