#include <lattice-test/Tests.hpp>
#include <geometry/MeshInput.hpp>
#include <transfercpu/Domain.hpp>

#include <array>
#include <deque>

namespace {
using Vertex = std::array<float, 3>;
using Mesh = Geometry::Mesh<Vertex>;
using Format = Geometry::MeshFormat<Vertex>;

class Queued final : public Transfer::ExecutorAPI, public Transfer::ProgressAPI {
public:
    bool post(std::function<void()> work) override {
        queue.push_back(std::move(work));
        return true;
    }
    void progress() override {
        while (!queue.empty()) {
            auto work = std::move(queue.front());
            queue.pop_front();
            work();
        }
    }

private:
    std::deque<std::function<void()>> queue;
};
template<class F>
void rejects(F action) {
    bool failed = false;
    try {
        action();
    } catch (const Lattice::ExceptionBase&) { failed = true; }
    REQUIRE(failed);
}
Transfer::Stamp triangle(Mesh& mesh, float x) {
    auto write = mesh.tryWrite(3, 3);
    REQUIRE(write.has_value());
    auto view = write->view();
    for (size_t i = 0; i < 3; ++i) {
        view.vertices()[i] = {x, float(i), 0};
        view.indices()[i] = uint32_t(i);
    }
    return write->publish().stamp();
}

TEST(Geometry_meshPublicationAndRebuildKeepOneVersion, Lattice::Fixture) {
    Transfer::Cpu::Provider host{{1}};
    std::optional<Mesh::Read> old;
    {
        Mesh mesh{Transfer::uniqueDataset(), host, 4, 6};
        REQUIRE(!mesh.tryRead());
        const auto first = triangle(mesh, 1);
        old = mesh.tryRead();
        REQUIRE(old->stamp() == first && old->view().primitives() == 1);
        auto write = mesh.tryWrite(4, 6, Geometry::MeshTopology::Lines);
        REQUIRE(write.has_value());
        auto view = write->view();
        REQUIRE(view.vertices().data() != old->view().vertices().data());
        for (auto& v : view.vertices()) v = {9, 8, 7};
        for (size_t i = 0; i < 6; ++i) view.indices()[i] = uint32_t(i % 4);
        REQUIRE(mesh.tryRead()->stamp() == first && old->view().vertices()[0][0] == 1);
        const auto next = write->publish().stamp();
        rejects([&] { (void)write->view(); });
        auto read = mesh.tryRead();
        REQUIRE(read->stamp() == next && read->view().topology() == Geometry::MeshTopology::Lines);
        REQUIRE(read->view().primitives() == 3 && read->view().vertices().size() == 4);
        REQUIRE(old->view().topology() == Geometry::MeshTopology::Triangles && old->view().indices().size() == 3);
        mesh.close();
        REQUIRE(!mesh.tryRead() && !mesh.tryWrite(0, 0));
    }
    REQUIRE(old->view().vertices()[0][0] == 1, "both data arrays outlive the source through the same lease");
}

TEST(Geometry_meshRejectsBadWritesAndSupportsCorrection, Lattice::Fixture) {
    Transfer::Cpu::Provider host{{1}};
    Mesh mesh{Transfer::uniqueDataset(), host, 3, 3};
    const auto first = triangle(mesh, 1);
    rejects([&] { mesh.tryWrite(4, 3); });
    rejects([&] { mesh.tryWrite(3, 2); });
    rejects([&] { mesh.tryWrite(3, 0, Geometry::MeshTopology(99)); });
    auto write = mesh.tryWrite(3, 3);
    auto view = write->view();
    for (auto& vertex : view.vertices()) vertex = {2, 3, 4};
    view.indices()[0] = 0;
    view.indices()[1] = 1;
    view.indices()[2] = 3;
    rejects([&] { write->publish(); });
    REQUIRE(mesh.tryRead()->stamp() == first, "validation failure does not replace the published mesh");
    view.indices()[2] = 2;
    write->publish();
    REQUIRE(mesh.tryRead()->view().vertices()[0][0] == 2);
    auto moved = std::move(*write);
    rejects([&] { (void)write->view(); });
    rejects([&] { moved.publish(); });
}

TEST(Geometry_meshPackedLayoutRejectsCorruption, Lattice::Fixture) {
    Transfer::Cpu::Provider host{{1}};
    Mesh mesh{Transfer::uniqueDataset(), host, 3, 3};
    triangle(mesh, 1);
    auto read = mesh.tryRead();
    auto lease = read->snapshot().read();
    auto source = Transfer::Cpu::map(lease);
    alignas(64) std::array<std::byte, 256> storage{};
    auto bytes = std::span(storage).first(source.size());
    std::ranges::copy(source, bytes.begin());
    using View = Geometry::MeshView<const Vertex, const uint32_t>;
    auto view = View::fromBytes(bytes, Format::schema());
    REQUIRE(view.vertices().data() == reinterpret_cast<const Vertex*>(bytes.data() + sizeof(Format::Header)));
    rejects([&] { View::fromBytes(bytes, Data::ArrayView<Vertex>::schema()); });
    rejects([&] { View::fromBytes(bytes.first(bytes.size() - 1), Format::schema()); });
    Format::Header header;
    std::memcpy(&header, bytes.data(), sizeof(header));
    for (auto corrupt : {0, 1, 2, 3, 4}) {
        auto bad = header;
        if (corrupt == 0) bad.indexOffset = bad.vertexOffset;
        if (corrupt == 1) bad.vertices = bad.vertexCapacity + 1;
        if (corrupt == 2) bad.magic = 0;
        if (corrupt == 3) bad.topology = 9;
        if (corrupt == 4) bad.format = 9;
        std::memcpy(bytes.data(), &bad, sizeof(bad));
        rejects([&] { View::fromBytes(bytes, Format::schema()); });
    }
    std::memcpy(bytes.data(), &header, sizeof(header));
    uint32_t bad = 3;
    std::memcpy(bytes.data() + header.indexOffset, &bad, sizeof(bad));
    rejects([&] { View::fromBytes(bytes, Format::schema()).validateIndices(); });
    auto unaligned = std::span(storage).subspan(1, source.size());
    std::ranges::copy(source, unaligned.begin());
    rejects([&] { View::fromBytes(unaligned, Format::schema()); });
    rejects([] { Format::layout(std::numeric_limits<size_t>::max(), 0); });
    rejects([] { Format::layout(0, std::numeric_limits<size_t>::max()); });
}

TEST(Geometry_meshInputRetainsBothArraysThroughCompletion, Lattice::Fixture) {
    Transfer::Cpu::Provider host{{1}};
    Queued queue;
    Transfer::Cpu::Domain consumer{{2}, queue, &queue};
    Mesh mesh{Transfer::uniqueDataset(), host, 4, 6};
    Geometry::MeshInput<Vertex> input{mesh, consumer};
    const auto first = triangle(mesh, 1);
    REQUIRE(!input.tryRead());
    consumer.progress();
    auto old = input.tryRead();
    const auto borrowed = old->view();
    REQUIRE(old->stamp() == first && old->domain() == Transfer::DomainId{2});
    const auto second = triangle(mesh, 2);
    REQUIRE(input.tryRead()->stamp() == first);
    consumer.progress();
    auto current = input.tryRead();
    REQUIRE(current->stamp() == second && current->view().vertices()[0][0] == 2);
    REQUIRE(borrowed.vertices()[0][0] == 1 && borrowed.indices()[2] == 2);
    REQUIRE(input.stats().copiedBytes == 2 * Format::layout(4, 6).bytes);
    Async::CompletionSource consumed;
    old->releaseAfter(consumed.completion());
    rejects([&] { (void)old->view(); });
    old.reset();
    current.reset();
    input.close();
    REQUIRE(!input.idle());
    REQUIRE(borrowed.vertices()[0][0] == 1 && borrowed.indices().size() == 3);
    consumed.succeed();
    REQUIRE(input.idle());
    consumer.close();
    consumer.drain().requireReady();
}

TEST(Geometry_meshEmptyAndAlignedVertexLayout, Lattice::Fixture) {
    struct alignas(32) Aligned { float values[8]; };
    Transfer::Cpu::Provider host{{1}};
    Geometry::Mesh<Aligned, uint16_t> mesh{Transfer::uniqueDataset(), host, 3, 3};
    auto write = mesh.tryWrite(3, 3);
    auto view = write->view();
    REQUIRE(reinterpret_cast<uintptr_t>(view.vertices().data()) % 32 == 0);
    view.indices()[0] = 0;
    view.indices()[1] = 1;
    view.indices()[2] = 2;
    write->publish();
    auto read = mesh.tryRead();
    REQUIRE(read->view().indices().size_bytes() == 6);
    Geometry::Mesh<Vertex> empty{Transfer::uniqueDataset(), host, 0, 0};
    empty.tryWrite(0, 0)->publish();
    auto noData = empty.tryRead();
    REQUIRE(noData && noData->view().vertices().empty() && noData->view().primitives() == 0);
}
}
