#pragma once

#include <memory>

#include <lattice-sysinfo/SystemInfo.hpp>

#include "Events.hpp"

namespace Machine {

/// This machine: its description as lattice-sysinfo collects it (processors, NUMA
/// memory, GPUs) and the events its devices deliver to. The devices are its children.
class Node final {
public:
    Node() : info_(Lattice::SystemInfo::collectMachineInfo()), events_(std::make_shared<Events>()) {}

    const Lattice::SystemInfo::MachineInfo& info() const noexcept { return info_; }
    const std::shared_ptr<Events>& events() const noexcept { return events_; }

    /// Runs the deliveries that arrived; on the host, once per maintain.
    void serve() { events_->progress(); }

private:
    Lattice::SystemInfo::MachineInfo info_;
    std::shared_ptr<Events> events_;
};

}
