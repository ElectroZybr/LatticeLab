#include <lattice-test/Tests.hpp>

#include <cmath>
#include <cstring>
#include <vector>

#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <telemetry-wgui/PlotStream.hpp>
#include <telemetry/Channel.hpp>

using namespace Lattice;

namespace {

struct PlotFixture : Fixture {
    Context ctx;
    NodeId root = InvalidNodeId;

    PlotFixture() { root = ctx.nodes.factory.folder(InvalidNodeId, "Root"); }
    ~PlotFixture() override { ctx.nodes.ops.destroyBranch(root); }

    Lattice::NodeBuild build(NodeId id) {
        ctx.nodes.registry.require(id);
        return Lattice::NodeBuild{id, ctx.nodes};
    }
};

struct Metric { double value = 42.0; };

bool near(double a, double b, double eps = 1e-9) { return std::abs(a - b) <= eps; }

} // namespace

TEST(TelemetryWgui_PlotStreamBinaryDownsampleAndDedup, PlotFixture,
     "PlotStream отдаёт выровненный бинарный кадр с downsampling, сводкой и пропуском неизменённых снимков.") {
    auto& nodes = fixture.ctx.nodes;
    auto rootBuild = fixture.build(fixture.root);
    auto src = rootBuild.emplace<Metric>("src");
    src.param("value", &Metric::value);

    auto chBuild = rootBuild.emplace<Telemetry::Channel>("fps");
    chBuild->attach(ExportsView{nodes}, TreeView{nodes}, StatusView{nodes}, fixture.root);
    REQUIRE(chBuild->setPeriodMs(0.0));
    REQUIRE(chBuild->setXScale("index"));
    REQUIRE(chBuild->setSource("/src/value"));

    for (int i = 0; i < 60; ++i) {
        src->value = (i == 23) ? 500.0 : static_cast<double>(i);
        chBuild->tick();
    }

    TelemetryWgui::PlotStream stream([&](NodeId id, std::string_view name) -> const Telemetry::Channel* {
        return (id == chBuild.id() || name == "fps") ? chBuild.get() : nullptr;
    });
    stream.configure(R"({"channel":"fps","maxPoints":20})");

    std::vector<std::byte> out;
    uint64_t stamp = 0;
    REQUIRE(stream.poll(out, stamp));
    REQUIRE(stamp != 0);
    REQUIRE(out.size() >= sizeof(TelemetryWgui::PlotHeader));
    REQUIRE(out.size() % 8 == 0);

    TelemetryWgui::PlotHeader header{};
    std::memcpy(&header, out.data(), sizeof(header));
    REQUIRE(header.pointCount <= 20);
    REQUIRE(header.pointCount > 0);
    REQUIRE((header.flags & 1u) != 0);
    REQUIRE(header.totalCount == 60);
    REQUIRE(near(header.max, 500.0));
    REQUIRE(out.size() == sizeof(TelemetryWgui::PlotHeader) + header.pointCount * sizeof(double) * 2);

    const auto* yPtr = reinterpret_cast<const double*>(out.data() + sizeof(TelemetryWgui::PlotHeader) +
                                                       header.pointCount * sizeof(double));
    bool foundSpike = false;
    for (uint32_t i = 0; i < header.pointCount; ++i)
        if (near(yPtr[i], 500.0)) foundSpike = true;
    REQUIRE(foundSpike);

    // Unchanged series produces empty payload.
    REQUIRE(stream.poll(out, stamp));
    REQUIRE(out.empty());

    // Missing channel emits an empty 64-byte header without closing the stream.
    stream.configure(R"({"channel":"missing"})");
    REQUIRE(stream.poll(out, stamp));
    REQUIRE(out.size() == sizeof(TelemetryWgui::PlotHeader));
    std::memcpy(&header, out.data(), sizeof(header));
    REQUIRE(header.pointCount == 0);
    REQUIRE(header.flags == 0);
}
