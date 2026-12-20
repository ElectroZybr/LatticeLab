#include <lattice-test/Tests.hpp>
#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <Lattice/kernel/PackageManager.hpp>
#include <data/Array.hpp>
#include <datawgpu/ArrayInput.hpp>
#include <filesystem>
#include <machine/CpuDevice.hpp>
#include <machinewgpu/GpuDevice.hpp>
#include <nodes/Network.hpp>

using namespace Lattice;

// The devices of this machine serve their memory in maintain: a copy to the GPU arrives with
// nothing else serving it (it once did not, and no test noticed).
TEST(Nodes_devicesServeTheirMemoryInMaintain, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT; // the application root with the built packages
    DLLoader libraries;
    Context runtime;
    PackageManager packages{runtime.blueprints, libraries};
    packages.scanDirectory(project / "packages/stdio");
    packages.scanDirectory(project / "packages/nodes");
    packages.checkCandidates();
    REQUIRE((packages.loadCandidates() == 2), "StdIo and Nodes load");
    auto& nodes = runtime.nodes;
    const auto root = nodes.factory.folder(InvalidNodeId, "root");
    NodeBuild{root, nodes}
        .emplace<Nodes::Network>(
            "network", "test", std::vector<Control::PackageVersion>{}, [](std::string_view) { return std::string{}; },
            [] { return Control::Keys::generate(); })
        .share();
    nodes.builder.add(root, runtime.blueprints.resolve("Nodes::Self"), "self");
    auto* cpu = NodeBuild{root, nodes}.focus<Machine::CpuDevice>().get();
    auto* gpu = NodeBuild{root, nodes}.focus<Machine::GpuDevice>().get();
    if (!cpu || !gpu) {
        nodes.ops.destroyBranch(root);
        SKIP("no GPU device");
    }
    {
        Data::Array<float> values{Transfer::uniqueDataset(), cpu->memory().provider(), 64};
        Data::Wgpu::ArrayInput<float> input{values, gpu->memory()};
        auto write = values.write();
        std::ranges::fill(write->values(), 2.0f);
        write->publish();
        for (int i = 0; i < 1000 && !input.read(); ++i) nodes.ops.maintain();
        REQUIRE((input.read().has_value()), "the copy to the GPU arrives through maintain alone");
        input.close();
        for (int i = 0; i < 1000 && !input.idle(); ++i) nodes.ops.maintain();
        REQUIRE((input.idle()));
    }
    nodes.ops.destroyBranch(root);
}
