#ifdef GEOMETRY_GPU
#include <lattice-test/Tests.hpp>
#include <geometry/Mesh.hpp>
#include <transferwgpu/Storage.hpp>
#include <transferwgpu/Transport.hpp>
#include <array>
#include <chrono>
#include <thread>

namespace {
using Vertex = std::array<float, 3>;
using Mesh = Geometry::Mesh<Vertex, uint16_t>;
namespace Gpu = Transfer::Wgpu;
void waitMesh(Gpu::Transport& transport, Transfer::Completion done) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (done.status() == Transfer::Completion::Status::Pending && std::chrono::steady_clock::now() < deadline) {
        transport.progress();
        std::this_thread::yield();
    }
    done.requireReady();
}
Transfer::Snapshot meshCopy(Gpu::Transport& transport, const Transfer::Snapshot& source,
                            Transfer::StorageProviderAPI& destination) {
    const Transfer::ByteRange all{0, source.layout().bytes};
    auto work =
        transport.start({source, Transfer::Candidate{source, destination.allocate(source.layout())},
                         Transfer::TransferMode::Full, Transfer::RangeSet{source.layout().bytes, std::span{&all, 1}}});
    waitMesh(transport, work.completion());
    REQUIRE(work.stats().logicalBytes == source.layout().bytes);
    return work.result();
}
TEST(Geometry_meshGpuRoundtripKeepsLayoutAndOldSnapshot, Lattice::Fixture) {
    ::Wgpu::Instance instance;
    std::unique_ptr<::Wgpu::Device> device;
    try {
        device = std::make_unique<::Wgpu::Device>(instance);
    } catch (const std::exception& error) { SKIP(error.what()); }
    const auto errors = ::Wgpu::errorCount();
    {
        Transfer::Cpu::Provider host{{1}}, receiver{{3}};
        Gpu::Provider gpu{{2}, *device};
        Gpu::Transport transport{*device};
        Mesh mesh{Transfer::uniqueDataset(), host, 4, 9};
        auto write = mesh.tryWrite(3, 3);
        auto view = write->view();
        for (size_t i = 0; i < 3; ++i) {
            view.vertices()[i] = {float(i), 2, 3};
            view.indices()[i] = uint16_t(i);
        }
        const auto first = write->publish();
        auto resident = meshCopy(transport, first, gpu);
        REQUIRE(resident.layout() == first.layout() && resident.stamp() == first.stamp());
        REQUIRE(resident.layout().bytes % 4 != 0, "the logical mesh extent is distinct from GPU padding");
        auto next = mesh.tryWrite(4, 6, Geometry::MeshTopology::Lines);
        for (auto& vertex : next->view().vertices()) vertex = {9, 8, 7};
        for (size_t i = 0; i < 6; ++i) next->view().indices()[i] = uint16_t(i % 4);
        const auto newer = next->publish().stamp();
        auto returned = meshCopy(transport, resident, receiver);
        Mesh::Read old{returned.read()};
        REQUIRE(old.stamp() == first.stamp() && old.stamp() != newer);
        REQUIRE(old.view().topology() == Geometry::MeshTopology::Triangles && old.view().primitives() == 1);
        for (size_t i = 0; i < 3; ++i) {
            REQUIRE((old.view().vertices()[i] == Vertex{float(i), 2, 3}));
            REQUIRE(old.view().indices()[i] == i);
        }
        transport.close();
        waitMesh(transport, transport.drain());
    }
    REQUIRE(device->resources().size() == 0 && device->pendingCallbacks() == 0 && ::Wgpu::errorCount() == errors);
}
}
#endif
