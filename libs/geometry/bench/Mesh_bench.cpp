#include <lbm-runner/Main.hpp>
#include <lbm-runner/Benchmarks.hpp>
#include <geometry/MeshInput.hpp>
#include <transfercpu/Domain.hpp>
#include <array>
#include <optional>

namespace {
using Vertex = std::array<float, 3>;
using Mesh = Geometry::Mesh<Vertex>;
struct MeshSize { size_t triangles; };
class MeshInline final : public Transfer::ExecutorAPI {
public:
    bool post(std::function<void()> work) override {
        work();
        return true;
    }
};
struct MeshResident : Lattice::Fixture {
    using Input = MeshSize;
    static constexpr bool Reuse = true;
    explicit MeshResident(const Input& size)
        : mesh(Transfer::uniqueDataset(), host, 3 * size.triangles, 3 * size.triangles) {
        auto write = mesh.tryWrite(3 * size.triangles, 3 * size.triangles);
        auto view = write->view();
        for (size_t i = 0; i < view.vertices().size(); ++i) {
            view.vertices()[i] = {float(i % 17), 2, 3};
            view.indices()[i] = uint32_t(i);
        }
        snapshot.emplace(write->publish());
        read = mesh.tryRead();
        delivered = input.tryRead();
        vertices = read->view().vertices();
        indices = read->view().indices();
    }
    ~MeshResident() {
        delivered.reset();
        input.close();
        if (!input.idle()) std::terminate();
        domain.close();
    }
    Transfer::Cpu::Provider host{{1}};
    Mesh mesh;
    MeshInline executor;
    Transfer::Cpu::Domain domain{{1}, executor};
    Geometry::MeshInput<Vertex> input{mesh, domain};
    std::optional<Transfer::Snapshot> snapshot;
    std::optional<Mesh::Read> read, delivered;
    std::span<const Vertex> vertices;
    std::span<const uint32_t> indices;
};
double indexedSum(std::span<const Vertex> vertices, std::span<const uint32_t> indices) {
    double total = 0;
    for (auto i : indices) {
        const auto& p = vertices[i];
        total += p[0] + p[1] + p[2];
    }
    return total;
}
}

BENCH_GROUP(MeshAccess) {
    bench.config.sizes = {0, 1, 1'000, 100'000, 1'000'000};
    bench.config.samples = 15;
}
BENCH_WORK(MeshAccess, TraverseMesh, MeshSize, "indexed vertex sum; size in triangles; acquired access outside loop") {
    work.input([](size_t n) { return MeshSize{n}; });
}
BENCH_IMPLEMENTATION(MeshAccess, TraverseMesh, "span", MeshResident) {
    impl.measure([](MeshResident& data) { return indexedSum(data.vertices, data.indices); });
}
BENCH_IMPLEMENTATION(MeshAccess, TraverseMesh, "view", MeshResident) {
    impl.measure([](MeshResident& data) {
        Geometry::MeshView<const Vertex, const uint32_t> view{data.vertices, data.indices};
        return indexedSum(view.vertices(), view.indices());
    });
}
BENCH_IMPLEMENTATION(MeshAccess, TraverseMesh, "mesh", MeshResident) {
    impl.measure([](MeshResident& data) {
        auto view = data.read->view();
        return indexedSum(view.vertices(), view.indices());
    });
}
BENCH_IMPLEMENTATION(MeshAccess, TraverseMesh, "input", MeshResident) {
    impl.measure([](MeshResident& data) {
        auto view = data.delivered->view();
        return indexedSum(view.vertices(), view.indices());
    });
}
BENCH_WORK(MeshAccess, AcquireMesh, MeshSize, "acquire/validate mesh access separately from traversal") {
    work.input([](size_t n) { return MeshSize{n}; });
}
BENCH_IMPLEMENTATION(MeshAccess, AcquireMesh, "local", MeshResident) {
    impl.measure([](MeshResident& data) {
        auto read = data.mesh.tryRead();
        return read->view().primitives();
    });
}
BENCH_IMPLEMENTATION(MeshAccess, AcquireMesh, "input", MeshResident) {
    impl.measure([](MeshResident& data) {
        auto read = data.input.tryRead();
        return read->view().primitives();
    });
}
BENCH_IMPLEMENTATION(MeshAccess, AcquireMesh, "validate", MeshResident) {
    impl.measure([](MeshResident& data) {
        Mesh::Read read{data.snapshot->read()};
        return read.view().primitives();
    });
}

int main(int argc, char** argv) { return Lattice::Benchmarks::main(argc, argv); }
