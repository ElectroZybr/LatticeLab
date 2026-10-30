#pragma once

#include <memory>

#include <Lattice/kernel/Status.hpp>
#include <lattice-sysinfo/SystemInfo.hpp>
#include <tasks/Pool.hpp>
#include <transfercpu/Domain.hpp>

#include "DeviceAPI.hpp"
#include "Events.hpp"

namespace Machine {

/// The processors and memory of one NUMA node: a domain of host memory and a pool of one
/// thread per logical CPU, started once and asleep between jobs; `cores` of them run on
/// cores of their own. `host` marks the one the host thread works in.
class CpuDevice final : public DeviceAPI {
public:
    CpuDevice(Lattice::SystemInfo::MemoryNodeInfo numa, Transfer::DomainId id, std::shared_ptr<Events> events,
              bool host, std::chrono::microseconds spin = {}, size_t cores = 0)
        : numa_(std::move(numa)), events_(std::move(events)), memory_(id, *events_, events_.get()), host_(host),
          pool_(numa_.logicalCpus.empty() ? std::max(1u, std::thread::hardware_concurrency())
                                          : numa_.logicalCpus.size(),
                spin, cores) {
        // The runtime runs here: up, as `host`.
        if (host_) status.set(Lattice::Status::State::Ready, "host");
    }

    /// Up; the host's device says `host`. A CPU of this process goes only with the process.
    Lattice::Status status;

    Transfer::Cpu::Domain& memory() override { return memory_; }
    Tasks::Pool& pool() noexcept { return pool_; }
    const Lattice::SystemInfo::MemoryNodeInfo& numa() const noexcept { return numa_; }
    bool host() const noexcept { return host_; }

private:
    Lattice::SystemInfo::MemoryNodeInfo numa_;
    std::shared_ptr<Events> events_;
    Transfer::Cpu::Domain memory_;
    bool host_;
    Tasks::Pool pool_;
};

}
