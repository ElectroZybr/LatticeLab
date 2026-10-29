#include <algorithm>
#include <chrono>
#include <format>
#include <memory>

#include <Lattice/Composition.hpp>
#include <machine/CpuDevice.hpp>
#include <machine/Node.hpp>
#include <machinewgpu/GpuDevice.hpp>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Nodes",
    .version = {1, 0, 0},
};

namespace {

// The cores of the machine with a logical CPU in `node`: threads of one core share it.
size_t coresOf(const Lattice::SystemInfo::MachineInfo& machine, const Lattice::SystemInfo::MemoryNodeInfo& node) {
    size_t cores = 0;
    for (const auto& processor : machine.processors)
        for (const auto& core : processor.cores)
            if (node.logicalCpus.empty() || std::ranges::any_of(core.logicalCpus, [&](uint32_t cpu) {
                    return std::ranges::find(node.logicalCpus, cpu) != node.logicalCpus.end();
                }))
                ++cores;
    return cores;
}

// A device goes after its consumers: it closes the transport into its memory and serves
// it until drained — maintain no longer serves a retiring node.
template<class Device>
void closeOnRetire(Lattice::ObjectBuild<Device>& device) {
    device.onRetire([](Device& self) { self.memory().close(); });
    device.readyToDestroy([self = device.ref()](const Device&) {
        self->memory().progress();
        return self->memory().drain().status() != Transfer::Completion::Status::Pending;
    });
}

}

// This machine: the node object and its devices. Consumers mount a device by its type
// (CpuDevice, GpuDevice) for local access; DeviceAPI is the role placement chooses by.
extern "C" void compose(NodeBuild root) {
    auto self = root.branch("self");
    auto node = self.construct<Machine::Node>();
    node.onMaintain([](Machine::Node& self) { self.serve(); });

    // One CPU device per NUMA node; the first is the host's. Its threads poll 50 µs for the
    // next job before they sleep: the jobs of one step follow each other that closely
    auto numa = node->info().memory.nodes;
    if (numa.empty()) numa.emplace_back();
    uint64_t domain = 1;
    for (size_t i = 0; i < numa.size(); ++i) {
        auto cpu = self.emplaceShared<Machine::CpuDevice, Machine::DeviceAPI>(
            std::format("cpu{}", i), numa[i], Transfer::DomainId{domain++}, node->events(), i == 0,
            std::chrono::microseconds{50}, coresOf(node->info(), numa[i]));
        cpu.action("pool", [](Machine::CpuDevice& self, Lattice::ActionContext& context) {
            context.emit(Lattice::Value{std::format("{} threads, {} cores, spin {} µs", self.pool().threads(),
                                                    self.pool().cores(), self.pool().spin().count())});
        });
        closeOnRetire(cpu);
    }

    // GPUs share one instance of the process: the adapters come from it.
    auto gpuInstance = std::make_shared<Wgpu::Instance>();
    auto gpu = self.emplaceShared<Machine::GpuDevice, Machine::DeviceAPI>("gpu0", gpuInstance,
                                                                          Transfer::DomainId{domain++}, node->events());
    gpu.action("adapter", [](Machine::GpuDevice& self, Lattice::ActionContext& context) {
        context.emit(Lattice::Value{self.adapter()});
    });
    gpu.action("resources", [](Machine::GpuDevice& self, Lattice::ActionContext& context) {
        context.emit(Lattice::Value{self.device().resources().report()});
    });
    closeOnRetire(gpu);
}
