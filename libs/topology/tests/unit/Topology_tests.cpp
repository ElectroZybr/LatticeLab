#include <lattice-test/Tests.hpp>
// Topology on synthetic machines: routes by size, shared resources, nodes told by summaries.
#include <algorithm>
#include <cmath>
#include <lattice-tools/Exception.hpp>
#include <topology/Graph.hpp>

namespace {

using namespace std::chrono_literals;
using Topology::Cost;
using Topology::DomainName;
using Topology::Graph;
using Topology::Seconds;

constexpr double GB = 1e9;

bool near(Seconds a, Seconds b) { return std::abs(a.count() - b.count()) <= 1e-9 + 1e-9 * std::abs(b.count()); }

bool fails(auto&& run) {
    try {
        run();
    } catch (const Lattice::ExceptionBase&) { return true; }
    return false;
}

std::vector<std::string> path(const Topology::Route& route) {
    std::vector<std::string> result;
    if (route.hops.empty()) return result;
    result.push_back(route.hops.front().from.node + "." + route.hops.front().from.device);
    for (const auto& hop : route.hops) result.push_back(hop.to.node + "." + hop.to.device);
    return result;
}

// One machine: host memory, two GPUs on one PCIe bus, a slow direct link between the GPUs.
struct Machine : Lattice::Fixture {
    Graph graph;
    Topology::DomainId host = graph.domain({"self", "cpu0"});
    Topology::DomainId gpu0 = graph.domain({"self", "gpu0"});
    Topology::DomainId gpu1 = graph.domain({"self", "gpu1"});
    Topology::ResourceId pcie = graph.resource("pcie0", 12 * GB);
    Topology::EdgeId up0 = graph.edge(host, gpu0, {.latency = 10us, .bandwidth = 12 * GB, .resources = {pcie}});
    Topology::EdgeId down0 = graph.edge(gpu0, host, {.latency = 10us, .bandwidth = 12 * GB, .resources = {pcie}});
    Topology::EdgeId up1 = graph.edge(host, gpu1, {.latency = 10us, .bandwidth = 12 * GB, .resources = {pcie}});
    Topology::EdgeId peer = graph.edge(gpu0, gpu1, {.latency = 5us, .bandwidth = 2 * GB});
};

}

TEST(Topology_domainsAndEdgesChange, Lattice::Fixture) {
    Graph graph;
    const auto a = graph.domain({"self", "cpu0"});
    const auto b = graph.domain({"self", "gpu0"});
    REQUIRE(graph.domain({"self", "cpu0"}) == a, "a name is one domain");
    const auto edge = graph.edge(a, b, {.latency = 1us, .bandwidth = GB});
    CHECK(near(graph.edgeAt(edge).cost.time(1'000'000), 1us + 1ms), "time is latency plus size over bandwidth");
    CHECK(fails([&] { graph.edge(a, b, {.latency = 1us, .bandwidth = 0}); }), "an edge without bandwidth");
    CHECK(fails([&] { graph.edge(a, 99, {.bandwidth = GB}); }), "an edge to no domain");
    graph.setCost(edge, {.latency = 2us, .bandwidth = 2 * GB});
    CHECK(near(graph.route(a, b, 2'000'000).time, 2us + 1ms), "a new cost without a new graph");
    graph.setMeasured(edge, {.bandwidth = 4 * GB});
    CHECK(near(graph.route(a, b, 2'000'000).time, 2us + 500us), "a measured bandwidth over the passport one");
    CHECK(graph.edgeAt(edge).cost.bandwidth == 2 * GB, "the passport stays");
    CHECK(fails([&] { graph.setMeasured(edge, {.bandwidth = 0.0}); }), "a measured bandwidth of zero");
    graph.setMeasured(edge, {});
    graph.remove(b);
    CHECK(graph.edges().empty() && !graph.find({"self", "gpu0"}), "a removed domain takes its edges");
    CHECK(fails([&] { graph.name(b); }), "and is no domain any more");
    const auto again = graph.domain({"self", "gpu0"});
    CHECK(again != b && graph.domains().size() == 2, "the name comes back as a new domain");
}

TEST(Topology_routeDependsOnSize, Machine) {
    auto& graph = fixture.graph;
    // Small data: the direct GPU link, its latency is lower. Large data: through the host, the bus is faster.
    const auto small = graph.route(fixture.gpu0, fixture.gpu1, 1'000);
    const auto large = graph.route(fixture.gpu0, fixture.gpu1, 64 << 20);
    CHECK((path(small) == std::vector<std::string>{"self.gpu0", "self.gpu1"}), "small data goes directly");
    CHECK((path(large) == std::vector<std::string>{"self.gpu0", "self.cpu0", "self.gpu1"}),
          "large data through the host");
    CHECK(near(large.time, 2 * (10us + Seconds{double(64 << 20) / (12 * GB)})), "time of the staged route");
    CHECK(near(graph.route(fixture.host, fixture.host, 1 << 20).time, 0s) &&
              graph.route(fixture.host, fixture.host, 1 << 20).found,
          "a domain to itself is no move");
}

TEST(Topology_unusableEdgesAreAvoided, Machine) {
    auto& graph = fixture.graph;
    graph.setUsable(fixture.down0, false);
    CHECK(
        (path(graph.route(fixture.gpu0, fixture.gpu1, 64 << 20)) == std::vector<std::string>{"self.gpu0", "self.gpu1"}),
        "without the way down to the host only the direct link stays");
    graph.setUsable(fixture.peer, false);
    CHECK(!graph.route(fixture.gpu0, fixture.gpu1, 1).found, "no route at all");
    CHECK(!graph.route(fixture.gpu0, fixture.host, 1).found, "the host is unreachable from gpu0");
}

TEST(Topology_sharedResourceDividesBandwidth, Machine) {
    auto& graph = fixture.graph;
    const uint64_t bytes = 120'000'000;
    const auto toGpu0 = graph.route(fixture.host, fixture.gpu0, bytes);
    const auto toGpu1 = graph.route(fixture.host, fixture.gpu1, bytes);
    const Topology::Movement one[] = {{toGpu0, bytes}};
    const Topology::Movement both[] = {{toGpu0, bytes}, {toGpu1, bytes}};
    const auto alone = graph.estimate(one);
    const auto together = graph.estimate(both);
    CHECK(near(alone.total, 10us + 10ms), "alone: as its route says");
    CHECK(near(together.total, 10us + 20ms), "two through one bus: twice as long");

    // Another bus for gpu1: the two go side by side.
    const auto second = graph.resource("pcie1", 12 * GB);
    graph.setCost(fixture.up1, {.latency = 10us, .bandwidth = 12 * GB, .resources = {second}});
    const Topology::Movement apart[] = {{toGpu0, bytes}, {graph.route(fixture.host, fixture.gpu1, bytes), bytes}};
    CHECK(near(graph.estimate(apart).total, 10us + 10ms), "two buses: in parallel");

    // Two on one edge share the edge even without a resource.
    graph.setCost(fixture.up0, {.latency = 10us, .bandwidth = 12 * GB});
    const auto route = graph.route(fixture.host, fixture.gpu0, bytes);
    const Topology::Movement same[] = {{route, bytes}, {route, bytes}};
    CHECK(near(graph.estimate(same).total, 10us + 20ms), "one edge: shared");
}

TEST(Topology_staggeredFinishes, Machine) {
    auto& graph = fixture.graph;
    // A short and a long transfer on one bus: the short one ends at twice its own time, the long one
    // gets the whole bus after that.
    const auto route = graph.route(fixture.host, fixture.gpu0, 1);
    const Topology::Movement movements[] = {{route, 12'000'000}, {route, 36'000'000}};
    const auto estimate = graph.estimate(movements);
    CHECK(near(estimate.finish[0], 10us + 2ms), "the short one shares the bus to its end");
    CHECK(near(estimate.finish[1], 10us + 4ms), "the long one: 12 MB shared, 24 MB alone");
}

TEST(Topology_executorsShareSlots, Lattice::Fixture) {
    // WGPU uploads through the compute queue: an upload and a kernel on it slow each other; a copy
    // engine of its own lets them run side by side.
    Graph graph;
    const auto host = graph.domain({"self", "cpu0"});
    const auto gpu = graph.domain({"self", "gpu0"});
    const auto pool = graph.executor(host, "pool", 4, true);
    const auto copy = graph.executor(host, "copy", 1, true);
    const auto compute = graph.executor(gpu, "compute");
    const auto dma = graph.executor(gpu, "dma.up");
    const auto queue = graph.edge(host, gpu, {.bandwidth = 1 * GB, .send = {copy}, .recv = {compute}});
    const auto engine = graph.edge(host, gpu, {.bandwidth = 1 * GB, .send = {copy}, .recv = {dma}});
    const auto through = [&](Topology::EdgeId edge) {
        return Topology::Movement{{{{{"self", "cpu0"}, {"self", "gpu0"}, edge, 1ms}}, 1ms, true}, 1'000'000};
    };
    const Topology::Work kernel[] = {{compute, 1ms}};

    const Topology::Movement onQueue[] = {through(queue)};
    const auto shared = graph.estimate(onQueue, kernel);
    CHECK(near(shared.finish[0], 2ms) && near(shared.finish[1], 2ms), "one queue: both at half speed");
    const Topology::Movement onEngine[] = {through(engine)};
    CHECK(near(graph.estimate(onEngine, kernel).total, 1ms), "own copy engine: side by side");

    const std::vector<Topology::Work> four(4, {pool, 1ms}), eight(8, {pool, 1ms});
    CHECK(near(graph.estimate({}, four).total, 1ms) && near(graph.estimate({}, eight).total, 2ms),
          "a pool runs as many tasks as it has threads");
    CHECK(fails([&] { graph.edge(host, gpu, {.bandwidth = 1 * GB, .send = {dma}}); }),
          "an end works with executors of its own domain");
}

TEST(Topology_executorsBySummary, Lattice::Fixture) {
    Graph b{"b"};
    const auto host = b.domain({"b", "cpu0"});
    const auto gpu = b.domain({"b", "gpu0"});
    const auto copy = b.executor(host, "copy", 1, true);
    const auto compute = b.executor(gpu, "compute");
    b.edge(host, gpu, {.bandwidth = 12 * GB, .send = {copy}, .recv = {compute}});
    const auto before = b.summary().version;
    b.executor(gpu, "compute");
    CHECK(b.summary().version == before, "the same executor again does not change the piece");

    Graph a{"a"};
    REQUIRE(a.apply(b.summary()), "a takes b's piece");
    const auto aGpu = *a.find({"b", "gpu0"});
    const auto told = a.executors(aGpu);
    REQUIRE(told.size() == 1 && a.executorAt(told[0]).name == "compute", "executors come by name");
    const auto& edge = a.edgeAt(a.edges().front());
    CHECK(edge.cost.send.size() == 1 && a.executorAt(edge.cost.send[0]).cpu && edge.cost.recv == told,
          "an edge keeps who works at its ends");

    b.executor(gpu, "dma.up");
    auto piece = b.summary();
    std::erase_if(piece.executors, [](const auto& executor) { return executor.name == "compute"; });
    std::erase_if(piece.links, [](const auto&) { return true; });
    REQUIRE(a.apply(piece), "a newer piece");
    const auto now = a.executors(aGpu);
    CHECK(now.size() == 1 && a.executorAt(now[0]).name == "dma.up", "an executor not told any more is gone");
}

TEST(Topology_nodesBySummary, Lattice::Fixture) {
    // Every node tells its whole piece; a holds its own and b's.
    Graph b{"b"};
    const auto bHost = b.domain({"b", "cpu0"});
    const auto bGpu = b.domain({"b", "gpu0"});
    const auto inside = b.edge(bHost, bGpu, {.latency = 10us, .bandwidth = 12 * GB});
    const auto nic = b.resource("b/nic0", 10 * GB);
    b.edge(bHost, b.domain({"a", "cpu0"}), {.latency = 2us, .bandwidth = 10 * GB, .resources = {nic}});

    Graph a{"a"};
    const auto aHost = a.domain({"a", "cpu0"});
    const auto aGpu = a.domain({"a", "gpu0"});
    a.edge(aGpu, aHost, {.latency = 10us, .bandwidth = 12 * GB});
    const auto aNic = a.resource("a/nic0", 10 * GB);
    a.edge(aHost, a.domain({"b", "cpu0"}), {.latency = 2us, .bandwidth = 10 * GB, .resources = {aNic}});

    auto told = b.summary();
    CHECK(told.node == "b" && told.devices.size() == 2 && told.links.size() == 2, "b tells its devices and every edge");
    CHECK(told.links.back().resources == std::vector<std::string>{"b/nic0"}, "resources go by name");
    REQUIRE(a.apply(told), "a newer piece is taken");
    CHECK(!a.apply(told), "the same version again changes nothing");
    CHECK(a.edges().size() == 4, "a's two edges and b's two");

    const auto bytes = uint64_t{100'000'000};
    const auto target = *a.find({"b", "gpu0"});
    const auto across = a.route(aGpu, target, bytes);
    CHECK((path(across) == std::vector<std::string>{"a.gpu0", "a.cpu0", "b.cpu0", "b.gpu0"}),
          "the whole route is known here");
    const auto expected = 2 * (10us + Seconds{double(bytes) / (12 * GB)}) + 2us + Seconds{double(bytes) / (10 * GB)};
    CHECK(near(across.time, expected), "the time adds up");
    CHECK(!a.route(target, aHost, bytes).found, "b has no way from its GPU to its host");

    // b measures its bus anew: its version grows, a takes the new piece.
    const auto before = b.summary().version;
    b.setCost(inside, {.latency = 10us, .bandwidth = 24 * GB});
    REQUIRE(b.summary().version > before, "a change of the own piece is a new version");
    b.setMeasured(inside, {.latency = Seconds{20e-6}});
    REQUIRE(a.apply(b.summary()));
    CHECK(near(a.route(aGpu, target, bytes).time, expected - Seconds{double(bytes) / (24 * GB)} + 10us),
          "the new cost and the measured latency are used");
    CHECK(a.edges().size() == 4, "a new piece replaces, not adds");

    // a taking b's piece is no change of a's own piece.
    const auto own = a.summary().version;
    told = b.summary();
    told.version += 1;
    a.apply(told);
    CHECK(a.summary().version == own, "a's version stays when only b's piece changes");

    // A resource named after a node is that node's to tell: naming it changes nothing.
    b.resource("b/rx", 3 * GB);
    CHECK(std::ranges::any_of(b.summary().resources, [](const auto& r) { return r.name == "b/rx"; }),
          "told even with no edge of its own");
    told = b.summary();
    told.version += 2;
    told.resources.push_back({"a/rx", 1 * GB});
    a.resource("a/rx", 5 * GB);
    a.apply(told);
    const auto mine = a.summary();
    CHECK(std::ranges::any_of(mine.resources, [](const auto& r) { return r.name == "a/rx" && r.bandwidth == 5 * GB; }),
          "another node does not overwrite this one's");

    // b drops its GPU: the domain leaves a's graph; b lost: its piece goes.
    told = b.summary();
    told.version += 3;
    told.devices.pop_back();
    std::erase_if(told.links, [](const auto& link) { return link.to.device == "gpu0"; });
    a.apply(told);
    CHECK(!a.find({"b", "gpu0"}) && a.find({"b", "cpu0"}), "a device b no longer tells is gone");
    a.forget("b");
    CHECK(!a.find({"b", "cpu0"}) && a.edges().size() == 1, "a lost node takes its piece and the edges into it");
    CHECK(fails([&] { a.apply(a.summary()); }), "a graph is not told about itself");
}

TEST(Topology_unknownPieceFromItsOwner, Lattice::Fixture) {
    // b's piece is not known here (told without its inside): its segment comes from b.
    Graph b{"b"};
    b.edge(b.domain({"b", "gpu0"}), b.domain({"b", "cpu0"}), {.latency = 10us, .bandwidth = 12 * GB});
    b.edge(b.domain({"b", "cpu0"}), b.domain({"a", "cpu0"}), {.latency = 2us, .bandwidth = 10 * GB});
    auto told = b.summary();
    std::erase_if(told.links, [](const auto& link) { return link.to.node == "b"; });
    Graph a{"a"};
    const auto aHost = a.domain({"a", "cpu0"});
    a.apply(told);
    const auto from = *a.find({"b", "gpu0"});
    CHECK(!a.route(from, aHost, 1'000'000).found, "without b's inside there is no route");
    const auto route =
        a.route(from, aHost, 1'000'000, [&](const DomainName& start, const DomainName& end, uint64_t size) {
            return b.route(*b.find(start), *b.find(end), size);
        });
    CHECK((path(route) == std::vector<std::string>{"b.gpu0", "b.cpu0", "a.cpu0"}), "b's segment, then its link");
    CHECK(!route.hops.front().edge && route.hops.back().edge, "the first hop is b's, the last one is here");
}
