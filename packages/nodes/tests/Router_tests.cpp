#include <lattice-test/Tests.hpp>
// The own piece of the topology from a node's devices, without any runtime.
#include <cmath>
#include <nodes/Links.hpp>
#include <nodes/Router.hpp>
#include <nodes/Transports.hpp>

namespace {

using Device = Nodes::Router::Device;
using Kind = Device::Kind;

bool near(Topology::Seconds a, Topology::Seconds b) {
    return std::abs(a.count() - b.count()) <= 1e-12 + 1e-9 * b.count();
}

Topology::DomainId at(const Nodes::Router& router, const std::string& device) {
    return *router.graph().find({router.node(), device});
}

}

TEST(Router_ownPieceFromDevices, Lattice::Fixture) {
    Nodes::Router router{"desk"};
    router.setDevices({{"cpu0", Kind::Cpu, {}}, {"gpu0", Kind::Gpu, {}}});
    const auto& graph = router.graph();
    REQUIRE(graph.domains().size() == 2 && graph.edges().size() == 2, "host and GPU, an edge each way");
    const uint64_t bytes = 64 << 20;
    CHECK(near(graph.route(at(router, "cpu0"), at(router, "gpu0"), bytes).time,
               std::chrono::microseconds{10} + Topology::Seconds{double(bytes) / 12e9}),
          "the default cost until a measurement");
    const auto summary = graph.summary();
    CHECK(summary.links.size() == 2 && summary.links.front().resources.empty(),
          "the two ways of a bus are independent");

    // Two GPUs: separate buses, a pool thread stages each, side by side.
    router.setDevices({{"cpu0", Kind::Cpu, {}, 16}, {"gpu0", Kind::Gpu, {}}, {"gpu1", Kind::Gpu, {}}});
    const Topology::Movement both[] = {{graph.route(at(router, "cpu0"), at(router, "gpu0"), bytes), bytes},
                                       {graph.route(at(router, "cpu0"), at(router, "gpu1"), bytes), bytes}};
    CHECK(near(router.graph().estimate(both).total,
               std::chrono::microseconds{10} + Topology::Seconds{double(bytes) / 12e9}),
          "two GPUs load in parallel");
}

TEST(Router_executorsFromDevices, Lattice::Fixture) {
    Nodes::Router router{"desk"};
    router.setDevices({{"cpu0", Kind::Cpu, {}, 16}, {"gpu0", Kind::Gpu, {}}});
    const auto& graph = router.graph();
    const auto only = [&](const std::string& device) {
        const auto executors = graph.executors(at(router, device));
        REQUIRE(executors.size() == 1, "one executor in a domain");
        return graph.executorAt(executors.front());
    };
    const auto pool = only("cpu0"), compute = only("gpu0");
    CHECK(pool.name == "pool" && pool.slots == 16 && pool.cpu, "a CPU works with its pool");
    CHECK(compute.name == "compute" && compute.slots == 1 && !compute.cpu, "a GPU of WGPU with one queue");
    for (const auto id : graph.edges()) {
        const auto& edge = graph.edgeAt(id);
        const auto up = edge.from == at(router, "cpu0");
        CHECK(graph.executorAt(edge.cost.send.at(0)).name == (up ? "pool" : "compute") &&
                  graph.executorAt(edge.cost.recv.at(0)).name == (up ? "compute" : "pool"),
              "a copy is staged by a CPU thread and goes through the compute queue");
    }

    router.setPeers({{.node = "laptop"}});
    const auto& toLaptop = graph.edgeAt(graph.edges().back());
    CHECK(toLaptop.cost.send.empty() && toLaptop.cost.recv.empty(), "a network edge is held by the cards");
    router.setDevices({{"cpu0", Kind::Cpu, {}, 8}, {"gpu0", Kind::Gpu, {}}});
    CHECK(only("cpu0").slots == 8, "the pool follows its threads");
}

TEST(Router_devicesChangeOnlyWhatChanged, Lattice::Fixture) {
    Nodes::Router router{"desk"};
    router.setDevices({{"cpu0", Kind::Cpu, {}}, {"gpu0", Kind::Gpu, {}}});
    // Another node told a link into this host.
    Topology::Graph laptop{"laptop"};
    laptop.edge(laptop.domain({"laptop", "cpu0"}), laptop.domain({"desk", "cpu0"}),
                {.latency = std::chrono::microseconds{400}, .bandwidth = 1e8});
    router.graph().apply(laptop.summary());
    REQUIRE(router.graph().edges().size() == 3);

    const auto version = router.graph().summary().version;
    router.setDevices({{"cpu0", Kind::Cpu, {}}, {"gpu0", Kind::Gpu, {}}});
    CHECK(router.graph().summary().version == version, "the same devices: no new version");
    router.setDevices({{"cpu0", Kind::Cpu, {}}, {"gpu0", Kind::Gpu, {}}, {"gpu1", Kind::Gpu, {}}});
    CHECK(router.graph().edges().size() == 5 && router.graph().summary().version > version, "a new GPU and its edges");
    router.setDevices({{"cpu0", Kind::Cpu, {}}, {"gpu1", Kind::Gpu, {}}});
    CHECK(!router.graph().find({"desk", "gpu0"}) && router.graph().edges().size() == 3, "a GPU gone takes its edges");
    CHECK(router.graph().route(*router.graph().find({"laptop", "cpu0"}), at(router, "gpu1"), 1).found,
          "the link of the other node into this host stays");
}

TEST(Router_numaNodes, Lattice::Fixture) {
    Nodes::Router router{"server"};
    router.setDevices({{"cpu0", Kind::Cpu, {}}, {"cpu1", Kind::Cpu, {}}, {"gpu0", Kind::Gpu, {}}});
    const auto& graph = router.graph();
    CHECK(graph.edges().size() == 4, "cpu0 and cpu1 each way, the GPU on cpu0");
    const auto route = graph.route(at(router, "cpu1"), at(router, "gpu0"), 1 << 20);
    CHECK(route.found && route.hops.size() == 2 && route.hops.front().to.device == "cpu0",
          "memory of the second socket reaches the GPU through the first");
}

TEST(Router_edgesToReadyNodes, Lattice::Fixture) {
    Nodes::Router router{"desk"};
    router.setDevices({{"cpu0", Kind::Cpu, {}}, {"gpu0", Kind::Gpu, {}}});
    router.setPeers({{"laptop", std::chrono::microseconds{400}, {}}});
    auto& graph = router.graph();
    const auto laptop = graph.find({"laptop", "cpu0"});
    REQUIRE(laptop.has_value(), "the host of a ready node");
    const auto route = graph.route(at(router, "gpu0"), *laptop, 1'000'000);
    CHECK(route.found && route.hops.size() == 2, "a GPU reaches another node through the host");
    CHECK(near(route.hops.back().time, std::chrono::microseconds{400} + Topology::Seconds{1'000'000 / 1.25e8}),
          "the passport network bandwidth until databench");
    CHECK(near(graph.edgeAt(route.hops.back().edge.value()).cost.latency, std::chrono::microseconds{100}),
          "the passport latency stays beside the measured one");

    const auto version = graph.summary().version;
    router.setPeers({{"laptop", std::chrono::microseconds{440}, {}}});
    CHECK(graph.summary().version == version, "ping jitter within the hysteresis: no new version");
    router.setPeers({{"laptop", std::chrono::microseconds{400}, 1.1e9}});
    CHECK(graph.summary().version > version, "a measured bandwidth is a new version");
    CHECK(near(graph.route(at(router, "cpu0"), *laptop, 1'100'000).time,
               std::chrono::microseconds{400} + std::chrono::milliseconds{1}),
          "and is used");

    router.setPeers({});
    CHECK(!graph.route(at(router, "cpu0"), *laptop, 1).found, "a node no longer ready loses its edge");
    router.setPeers({{"laptop", std::chrono::microseconds{400}, {}}});
    graph.forget("laptop");
    router.setPeers({{"laptop", std::chrono::microseconds{400}, {}}});
    CHECK(graph.route(at(router, "cpu0"), *graph.find({"laptop", "cpu0"}), 1).found,
          "a forgotten node ready again gets its edge back");
}

TEST(Router_linksGoBothWays, Lattice::Fixture) {
    Nodes::Router desk{"desk"};
    desk.setDevices({{"cpu0", Kind::Cpu, {}}, {"gpu0", Kind::Gpu, {}}});
    desk.setPeers({{"laptop", std::chrono::microseconds{400}, {}}});
    Nodes::Router::Defaults wireless;
    wireless.network.transport = "wifi";
    Nodes::Router laptop{"laptop", wireless};
    laptop.setDevices({{"cpu0", Kind::Cpu, {}}});
    laptop.setPeers({{"desk", std::chrono::microseconds{500}, 9e7}});
    desk.graph().apply(laptop.graph().summary());

    const auto links = Nodes::linksOf(desk.graph());
    REQUIRE(links.size() == 2, "the bus and the network: a line for each pair");
    CHECK(links[0].to.device == "gpu0" && links[0].duplex == Nodes::Duplex::Independent &&
              links[0].there.transport == "pcie",
          "the inside goes first");
    REQUIRE(links[1].to.node == "laptop" && links[1].back.has_value(), "two nodes, one link");
    CHECK(links[1].there.transport == "lan" && links[1].back->transport == "wifi", "each side names its own card");
    CHECK(links[1].duplex == Nodes::Duplex::Independent, "sending and receiving are separate sides of a card");
    CHECK(!links[1].there.measured.bandwidth && links[1].back->measured.bandwidth == 9e7, "and has its own measure");

    Topology::Graph one{"one"};
    const auto a = one.domain({"one", "a"});
    const auto b = one.domain({"one", "b"});
    one.edge(a, b, {.bandwidth = 1e9, .transport = "pcie"});
    one.edge(b, a, {.bandwidth = 1e9, .transport = "nvlink"});
    const auto apart = Nodes::linksOf(one);
    CHECK(apart.size() == 2 && !apart.front().back && apart.front().duplex == Nodes::Duplex::OneWay,
          "two transports inside a node stay apart");

    Topology::Graph air{"air"};
    const auto x = air.domain({"air", "x"});
    const auto y = air.domain({"air", "y"});
    const auto medium = air.resource("air/wifi", 1e8);
    air.edge(x, y, {.bandwidth = 1e8, .resources = {medium}, .transport = "wifi"});
    air.edge(y, x, {.bandwidth = 1e8, .resources = {medium}, .transport = "wifi"});
    CHECK(Nodes::linksOf(air).front().duplex == Nodes::Duplex::Dependent,
          "a shared medium makes the two ways dependent");
}

TEST(Router_cardsLimitBothEnds, Lattice::Fixture) {
    Nodes::Router left{"left"}, right{"right"}, hub{"hub"};
    for (auto* router : {&left, &right, &hub}) router->setDevices({{"cpu0", Kind::Cpu, {}}});
    left.setPeers({{"hub", {}, {}}});
    right.setPeers({{"hub", {}, {}}});
    hub.setPeers({{"left", {}, {}}, {"right", {}, {}}});
    auto& graph = hub.graph();
    graph.apply(left.graph().summary());
    graph.apply(right.graph().summary());

    const uint64_t bytes = 125'000'000;
    const Topology::Seconds alone = std::chrono::microseconds{100} + std::chrono::seconds{1};
    const auto route = [&](const std::string& from, const std::string& to) {
        return graph.route(*graph.find({from, "cpu0"}), *graph.find({to, "cpu0"}), bytes);
    };
    const Topology::Movement intoOne[] = {{route("left", "hub"), bytes}, {route("right", "hub"), bytes}};
    CHECK(near(graph.estimate(intoOne).total, alone + std::chrono::seconds{1}), "two senders share the receiving card");
    const Topology::Movement fromOne[] = {{route("hub", "left"), bytes}, {route("hub", "right"), bytes}};
    CHECK(near(graph.estimate(fromOne).total, alone + std::chrono::seconds{1}), "two receivers share the sending card");
    const Topology::Movement opposite[] = {{route("left", "hub"), bytes}, {route("hub", "left"), bytes}};
    CHECK(near(graph.estimate(opposite).total, alone), "the two ways of a card do not meet");
}

TEST(Router_realLinks, Lattice::Fixture) {
    using Lattice::SystemInfo::NetworkInfo;
    using Lattice::SystemInfo::NetworkKind;
    using Lattice::SystemInfo::PcieLink;

    const auto bus = Nodes::linkOf(PcieLink{3, 16});
    CHECK(bus.transport == "pcie 3.0 x16" && std::abs(bus.bandwidth - 15.7538e9) < 1e6, "128b/130b on 16 lanes");
    CHECK(std::abs(PcieLink{2, 8}.bytesPerSecond() - 4e9) < 1, "8b/10b before the third generation");
    CHECK(PcieLink{}.bytesPerSecond() == 0, "no link, no bandwidth");

    CHECK(Nodes::hostOf("tcp://192.168.1.139:7401") == "192.168.1.139", "the host of an address");
    CHECK(Nodes::hostOf("tcp://[fe80::1]:7401") == "fe80::1", "and of an IPv6 one");
    CHECK(Nodes::speedLabel(1000) == "1G" && Nodes::speedLabel(2500) == "2.5G" && Nodes::speedLabel(100) == "100M",
          "nominal speeds");

    const std::vector<NetworkInfo> networks{
        {.name = "tun", .kind = NetworkKind::Virtual, .up = true, .addresses = {"172.19.0.1"}},
        {.name = "eth", .kind = NetworkKind::Ethernet, .up = true, .megabits = 1000, .addresses = {"192.168.1.111"}},
        {.name = "air", .kind = NetworkKind::Wireless, .up = true, .megabits = 300, .addresses = {"192.168.1.139"}}};
    const auto wired = Nodes::cardFor(networks, "192.168.1.111", "192.168.1.139");
    REQUIRE(wired.has_value(), "the card by its local address");
    CHECK(wired->link.transport == "lan 1G" && wired->link.bandwidth == 1.25e8 && !wired->shared, "a wired card");
    const auto air = Nodes::cardFor(networks, "192.168.1.139", "192.168.1.111");
    REQUIRE(air.has_value());
    CHECK(air->link.transport == "wifi" && air->shared, "Wi-Fi is one medium");
    CHECK(Nodes::cardFor(networks, "172.19.0.1", "8.8.8.8")->link.transport == "virtual", "a tunnel says so");
    CHECK(Nodes::cardFor(networks, "192.168.1.111", "192.168.1.111")->link.transport == "loopback", "its own address");
    CHECK(!Nodes::cardFor(networks, "10.0.0.1", "10.0.0.2"), "no card with that address");

    Nodes::Router desk{"desk"};
    desk.setDevices({{"cpu0", Kind::Cpu, {}}, {"gpu0", Kind::Gpu, bus}});
    desk.setPeers({{"laptop", {}, {}, *wired}});
    Nodes::Router laptop{"laptop"};
    laptop.setDevices({{"cpu0", Kind::Cpu, {}}});
    laptop.setPeers({{"desk", {}, {}, *air}});
    desk.graph().apply(laptop.graph().summary());
    const auto links = Nodes::linksOf(desk.graph());
    REQUIRE(links.size() == 2 && links[1].back.has_value());
    CHECK(links[0].there.transport == "pcie 3.0 x16" && links[0].there.bandwidth == bus.bandwidth, "the bus as read");
    CHECK(links[1].there.transport == "lan 1G" && links[1].back->transport == "wifi", "each side's own card");
    CHECK(links[1].duplex == Nodes::Duplex::Dependent, "a wireless end makes the link dependent");

    // A version stays until something really changes.
    const auto version = desk.graph().summary().version;
    desk.setPeers({{"laptop", {}, {}, *wired}});
    CHECK(desk.graph().summary().version == version, "the same card: no new version");
    auto faster = *wired;
    faster.link = {"lan 10G", 1.25e9};
    desk.setPeers({{"laptop", {}, {}, faster}});
    CHECK(desk.graph().summary().version > version && Nodes::linksOf(desk.graph())[1].there.transport == "lan 10G",
          "another card replaces the passport");
}

TEST(Router_measuredByDirection, Lattice::Fixture) {
    Nodes::Router router{"desk"};
    router.setDevices({{"cpu0", Kind::Cpu, {}}, {"gpu0", Kind::Gpu, {}}});
    const auto version = router.graph().summary().version;
    router.setMeasured("gpu0", {.bandwidth = 8e9}, {.latency = std::chrono::microseconds{60}, .bandwidth = 5e9});
    const auto links = Nodes::linksOf(router.graph());
    REQUIRE(links.size() == 1 && links[0].back.has_value());
    CHECK(links[0].there.measured.bandwidth == 8e9 && links[0].back->measured.bandwidth == 5e9, "each way its own");
    CHECK(links[0].there.bandwidth == 12e9, "the passport stays");
    CHECK(router.graph().summary().version > version, "a measure is told to others");
    router.setMeasured("nothing", {}, {});
    CHECK(Nodes::linksOf(router.graph())[0].there.measured.bandwidth == 8e9, "an unknown device changes nothing");
}

TEST(Router_measureContradictsTheGraph, Lattice::Fixture) {
    Nodes::Router router{"desk"};
    router.setDevices({{"cpu0", Kind::Cpu, {}}, {"gpu0", Kind::Gpu, {}}});
    CHECK(!Nodes::linksOf(router.graph())[0].observed, "nothing measured, nothing observed");
    router.setMeasured("gpu0", {.independence = 0.08}, {.independence = 0.08});
    auto link = Nodes::linksOf(router.graph())[0];
    CHECK(link.duplex == Nodes::Duplex::Independent, "the graph still expects independent ways");
    CHECK(link.observed == Nodes::Duplex::Dependent, "the measure found otherwise");
    router.setMeasured("gpu0", {.independence = 0.9}, {.independence = 0.9});
    CHECK(Nodes::linksOf(router.graph())[0].observed == Nodes::Duplex::Independent, "and agrees when it is so");
}
