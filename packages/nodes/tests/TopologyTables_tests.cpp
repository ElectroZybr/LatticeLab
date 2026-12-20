#include <lattice-test/Tests.hpp>

#include <cmath>
#include <cstring>
#include <nodes/Router.hpp>
#include <nodes/TopologyTables.hpp>
#include <nodes/VirtualTopology.hpp>
#include <vector>

namespace {

using Kind = Nodes::Router::Device::Kind;

size_t rowOf(const Lattice::Table& table, std::string_view from, std::string_view to) {
    const auto fromCol = *table.findColumn("from");
    const auto toCol = *table.findColumn("to");
    for (size_t r = 0; r < table.rows(); ++r) {
        if (table.cell(fromCol, r).get<std::string>() == from && table.cell(toCol, r).get<std::string>() == to)
            return r;
    }
    REQUIRE(false, "expected link row not found");
    return 0;
}

size_t domainRowOf(const Lattice::Table& table, std::string_view id) {
    const auto idCol = *table.findColumn("id");
    for (size_t r = 0; r < table.rows(); ++r) {
        if (table.cell(idCol, r).get<std::string>() == id) return r;
    }
    REQUIRE(false, "expected domain row not found");
    return 0;
}

template<typename T>
T readScalar(std::span<const std::byte> bytes, size_t offset) {
    T out{};
    std::memcpy(&out, bytes.data() + offset, sizeof(T));
    return out;
}

} // namespace

TEST(TopologyTables_syncLinksTableCoversDuplexMeasuredContradictedAndResources, Lattice::Fixture) {
    Topology::Graph graph{"desk"};
    const auto cpu = graph.domain({"desk", "cpu0"});
    const auto gpu = graph.domain({"desk", "gpu0"});
    const auto laptop = graph.domain({"laptop", "cpu0"});
    const auto orphan = graph.domain({"storage", "nvme0"});

    // Independent CPU <-> GPU bus, with contradiction observed on upload edge.
    const auto cpuToGpu = graph.edge(
        cpu, gpu, {.latency = std::chrono::microseconds{10}, .bandwidth = 12e9, .transport = "pcie 3.0 x16"});
    graph.edge(gpu, cpu, {.latency = std::chrono::microseconds{10}, .bandwidth = 12e9, .transport = "pcie 3.0 x16"});
    graph.setMeasured(cpuToGpu, {std::chrono::microseconds{14}, 9.5e9, 0.1});

    // Shared-resource Wi-Fi bidirectional pair -> dependent duplex + resource names.
    const auto wifiRes = graph.resource("desk/net:rx", 1.25e8);
    graph.edge(
        cpu, laptop,
        {.latency = std::chrono::microseconds{400}, .bandwidth = 1.25e8, .resources = {wifiRes}, .transport = "wifi"});
    graph.edge(
        laptop, cpu,
        {.latency = std::chrono::microseconds{400}, .bandwidth = 1.25e8, .resources = {wifiRes}, .transport = "wifi"});

    // Unusable one-way edge.
    const auto oneWay =
        graph.edge(cpu, orphan, {.latency = std::chrono::microseconds{50}, .bandwidth = 3.0e9, .transport = "nvlink"});
    graph.setUsable(oneWay, false);

    Nodes::TopologyTable table;
    REQUIRE(Nodes::syncLinksTable(table, graph), "initial sync updates table");
    REQUIRE(table.rows() == 5, "one row per directed edge");

    const auto duplexCol = *table.findColumn("duplex");
    const auto observedCol = *table.findColumn("observed");
    const auto specBwCol = *table.findColumn("spec_gbps");
    const auto specLatCol = *table.findColumn("spec_us");
    const auto benchBwCol = *table.findColumn("bench_gbps");
    const auto benchLatCol = *table.findColumn("bench_us");
    const auto usableCol = *table.findColumn("usable");
    const auto resCol = *table.findColumn("resources");

    const size_t pcieUp = rowOf(table, "desk.cpu0", "desk.gpu0");
    CHECK(table.cell(duplexCol, pcieUp).get<std::string>() == "independent");
    CHECK(table.cell(observedCol, pcieUp).get<std::string>() == "dependent");
    CHECK(std::abs(table.cell(specBwCol, pcieUp).get<double>() - 12.0) < 1e-9);
    CHECK(std::abs(table.cell(specLatCol, pcieUp).get<double>() - 10.0) < 1e-9);
    CHECK(std::abs(table.cell(benchBwCol, pcieUp).get<double>() - 9.5) < 1e-9);
    CHECK(std::abs(table.cell(benchLatCol, pcieUp).get<double>() - 14.0) < 1e-9);
    CHECK(table.cell(usableCol, pcieUp).get<bool>());

    const size_t pcieDown = rowOf(table, "desk.gpu0", "desk.cpu0");
    CHECK(table.cell(duplexCol, pcieDown).get<std::string>() == "independent");
    CHECK(table.cell(observedCol, pcieDown).get<std::string>() == "dependent");
    CHECK(std::isfinite(table.cell(benchBwCol, pcieDown).get<double>()) &&
          table.cell(benchBwCol, pcieDown).get<double>() == 0.0);
    CHECK(std::isfinite(table.cell(benchLatCol, pcieDown).get<double>()) &&
          table.cell(benchLatCol, pcieDown).get<double>() == 0.0);

    const size_t wifiOut = rowOf(table, "desk.cpu0", "laptop.cpu0");
    CHECK(table.cell(duplexCol, wifiOut).get<std::string>() == "dependent");
    CHECK(table.cell(resCol, wifiOut).get<std::string>() == "desk/net:rx");

    const size_t orphanRow = rowOf(table, "desk.cpu0", "storage.nvme0");
    CHECK(table.cell(duplexCol, orphanRow).get<std::string>() == "one-way");
    CHECK(table.cell(observedCol, orphanRow).get<std::string>().empty());
    CHECK(!table.cell(usableCol, orphanRow).get<bool>());
}

TEST(TopologyTables_syncDomainsTableMetadataAndFallback, Lattice::Fixture) {
    Nodes::Router router{"desk"};
    router.setDevices({{"cpu0", Kind::Cpu, {}, 16}, {"gpu0", Kind::Gpu, {}}});
    router.setPeers({{.node = "laptop"}});
    // Add an extra virtual device domain directly to check kind inference & virtual flag.
    router.graph().domain({"simcluster", "acc0"});

    const std::vector<Nodes::DomainMeta> meta = {
        {"desk", "cpu0", "cpu", "local", "host", "/Nodes:Nodes/Node:desk/CpuDevice:cpu0", false},
        {"desk", "gpu0", "gpu", "local", "up", "/Nodes:Nodes/Node:desk/GpuDevice:gpu0", false},
        {"laptop", "", "", "remote-lan", "ready", "/Nodes:Nodes/Node:laptop", false},
        {"simcluster", "acc0", "", "future", "planned", "", true},
    };

    Nodes::TopologyTable table;
    REQUIRE(Nodes::syncDomainsTable(table, router.graph(), meta));
    REQUIRE(table.rows() == 4);

    const auto kindCol = *table.findColumn("kind");
    const auto clusterCol = *table.findColumn("cluster");
    const auto execCol = *table.findColumn("executors");
    const auto statusCol = *table.findColumn("status");
    const auto pathCol = *table.findColumn("tree_path");
    const auto virtualCol = *table.findColumn("virtual");

    const size_t cpuRow = domainRowOf(table, "desk.cpu0");
    CHECK(table.cell(kindCol, cpuRow).get<std::string>() == "cpu");
    CHECK(table.cell(clusterCol, cpuRow).get<std::string>() == "local");
    CHECK(table.cell(execCol, cpuRow).get<std::string>() == "pool ×16 (cpu)");
    CHECK(table.cell(statusCol, cpuRow).get<std::string>() == "host");
    CHECK(table.cell(pathCol, cpuRow).get<std::string>() == "/Nodes:Nodes/Node:desk/CpuDevice:cpu0");
    CHECK(!table.cell(virtualCol, cpuRow).get<bool>());

    const size_t gpuRow = domainRowOf(table, "desk.gpu0");
    CHECK(table.cell(kindCol, gpuRow).get<std::string>() == "gpu");
    CHECK(table.cell(execCol, gpuRow).get<std::string>() == "compute");

    const size_t laptopRow = domainRowOf(table, "laptop.cpu0");
    CHECK(table.cell(kindCol, laptopRow).get<std::string>() == "cpu", "kind inferred from device name");
    CHECK(table.cell(clusterCol, laptopRow).get<std::string>() == "remote-lan", "fallback meta by node");
    CHECK(table.cell(statusCol, laptopRow).get<std::string>() == "ready");
    CHECK(table.cell(pathCol, laptopRow).get<std::string>() == "/Nodes:Nodes/Node:laptop");

    const size_t virtualRow = domainRowOf(table, "simcluster.acc0");
    CHECK(table.cell(kindCol, virtualRow).get<std::string>() == "gpu", "non-cpu name defaults to gpu");
    CHECK(table.cell(virtualCol, virtualRow).get<bool>());
}

TEST(TopologyTables_readOnlyAndBinaryWindow, Lattice::Fixture) {
    Topology::Graph graph{"desk"};
    const auto cpu = graph.domain({"desk", "cpu0"});
    const auto gpu = graph.domain({"desk", "gpu0"});
    graph.edge(cpu, gpu, {.latency = std::chrono::microseconds{8}, .bandwidth = 16e9, .transport = "pcie"});

    Nodes::TopologyTable table;
    // Verify 0-row binary window produces valid 8-byte aligned output before first sync.
    {
        Lattice::BasicTable empty;
        empty.addColumn<std::string>("from");
        empty.addColumn<double>("spec_gbps");
        empty.addColumn<bool>("usable");
        REQUIRE(table.replace(std::move(empty)));
        std::vector<std::byte> bytes;
        uint64_t stamp = 0;
        REQUIRE(table.readBinaryWindow({.firstRow = 0, .rowCount = 16}, bytes, stamp));
        REQUIRE(!bytes.empty() && (bytes.size() % 8 == 0));
        CHECK(readScalar<uint32_t>(bytes, 8) == 0u, "rowCount is 0");
    }

    REQUIRE(Nodes::syncLinksTable(table, graph));
    const uint64_t stampAfterFirst = table.stamp();
    CHECK(!Nodes::syncLinksTable(table, graph), "identical table keeps stamp unchanged");
    CHECK(table.stamp() == stampAfterFirst);

    for (size_t c = 0; c < table.columns(); ++c) CHECK(!table.columnEditable(c), "read-only columns");
    bool threwSet = false;
    try {
        table.set(0, 0, Lattice::Value{std::string{"other"}});
    } catch (const Lattice::ExceptionBase&) { threwSet = true; }
    CHECK(threwSet, "set rejects writes");

    bool threwResize = false;
    try {
        table.resize(0);
    } catch (const Lattice::ExceptionBase&) { threwResize = true; }
    CHECK(threwResize, "resize rejects writes");

    std::vector<std::byte> payload;
    uint64_t streamStamp = 0;
    REQUIRE(table.readBinaryWindow({.firstRow = 0, .rowCount = 10}, payload, streamStamp));
    REQUIRE(streamStamp == table.stamp());
    REQUIRE(payload.size() >= 40 && payload.size() % 8 == 0);
    CHECK(readScalar<uint32_t>(payload, 0) == 1u, "totalRows");
    CHECK(readScalar<uint32_t>(payload, 4) == 0u, "firstRow");
    CHECK(readScalar<uint32_t>(payload, 8) == 1u, "rowCount");
    CHECK(readScalar<uint32_t>(payload, 12) == uint32_t(table.columns()), "totalCols");
    CHECK(readScalar<uint32_t>(payload, 16) == 0u, "firstCol");
    CHECK(readScalar<uint32_t>(payload, 20) == uint32_t(table.columns()), "colCount");
    CHECK(payload[24] == std::byte(Lattice::BinaryColumnType::Utf8));
    CHECK(payload[29] == std::byte(Lattice::BinaryColumnType::F64));
    CHECK(payload[33] == std::byte(Lattice::BinaryColumnType::Bool));

    // Repeated poll with matching stamp clears payload.
    REQUIRE(table.readBinaryWindow({.firstRow = 0, .rowCount = 10}, payload, streamStamp));
    CHECK(payload.empty());

    // Changing graph advances stamp.
    graph.setMeasured(graph.edges().front(), {std::chrono::microseconds{12}, 10e9, std::nullopt});
    REQUIRE(Nodes::syncLinksTable(table, graph));
    CHECK(table.stamp() > stampAfterFirst);
}

TEST(TopologyTables_virtualTopologyAppliesRoutesAndForgetsCleanly, Lattice::Fixture) {
    Lattice::Object root;
    Lattice::Object nodes;

    Lattice::Object server;
    server.emplace("cluster", Lattice::Value{std::string{"rack-a"}});
    server.emplace("status", Lattice::Value{std::string{"up"}});
    Lattice::Object serverDevs;
    serverDevs.emplace("cpu0", Lattice::Value{Lattice::Object{{"kind", Lattice::Value{std::string{"cpu"}}},
                                                              {"threads", Lattice::Value{int64_t{32}}}}});
    serverDevs.emplace("cpu1", Lattice::Value{Lattice::Object{{"kind", Lattice::Value{std::string{"cpu"}}},
                                                              {"threads", Lattice::Value{int64_t{32}}}}});
    for (const char* gpuName : {"gpu0", "gpu1", "gpu2", "gpu3"})
        serverDevs.emplace(gpuName, Lattice::Value{Lattice::Object{{"kind", Lattice::Value{std::string{"gpu"}}}}});
    server.emplace("devices", Lattice::Value{std::move(serverDevs)});
    nodes.emplace("server-a", Lattice::Value{std::move(server)});

    Lattice::Object edge;
    edge.emplace("cluster", Lattice::Value{std::string{"rack-b"}});
    Lattice::Object edgeDevs;
    edgeDevs.emplace("cpu0", Lattice::Value{Lattice::Object{}});
    edgeDevs.emplace("gpu0", Lattice::Value{Lattice::Object{}});
    edge.emplace("devices", Lattice::Value{std::move(edgeDevs)});
    nodes.emplace("edge-b", Lattice::Value{std::move(edge)});

    root.emplace("nodes", Lattice::Value{std::move(nodes)});

    Lattice::Array links;
    links.push_back(Lattice::Value{Lattice::Object{
        {"from", Lattice::Value{std::string{"server-a.cpu0"}}},
        {"to", Lattice::Value{std::string{"server-a.cpu1"}}},
        {"transport", Lattice::Value{std::string{"numa"}}},
        {"duplex", Lattice::Value{std::string{"independent"}}},
        {"gbps", Lattice::Value{int64_t{40}}},
        {"us", Lattice::Value{1.0}},
    }});
    links.push_back(Lattice::Value{Lattice::Object{
        {"from", Lattice::Value{std::string{"server-a.cpu0"}}},
        {"to", Lattice::Value{std::string{"server-a.gpu0"}}},
        {"transport", Lattice::Value{std::string{"pcie 4.0 x16"}}},
        {"duplex", Lattice::Value{std::string{"independent"}}},
        {"gbps", Lattice::Value{25.0}},
        {"us", Lattice::Value{8.0}},
        {"resources", Lattice::Value{Lattice::Array{Lattice::Value{std::string{"server-a/pcie-sw0"}}}}},
    }});
    links.push_back(Lattice::Value{Lattice::Object{
        {"from", Lattice::Value{std::string{"edge-b.cpu0"}}},
        {"to", Lattice::Value{std::string{"edge-b.gpu0"}}},
        {"transport", Lattice::Value{std::string{"pcie 3.0 x16"}}},
        {"duplex", Lattice::Value{std::string{"independent"}}},
        {"gbps", Lattice::Value{12.0}},
        {"us", Lattice::Value{10.0}},
    }});
    links.push_back(Lattice::Value{Lattice::Object{
        {"from", Lattice::Value{std::string{"server-a.cpu0"}}},
        {"to", Lattice::Value{std::string{"edge-b.cpu0"}}},
        {"transport", Lattice::Value{std::string{"wifi"}}},
        {"duplex", Lattice::Value{std::string{"dependent"}}},
        {"gbps", Lattice::Value{0.3}},
        {"us", Lattice::Value{350.0}},
        {"resources", Lattice::Value{Lattice::Array{Lattice::Value{std::string{"lab/wifi"}}}}},
    }});
    links.push_back(Lattice::Value{Lattice::Object{
        {"from", Lattice::Value{std::string{"server-a.cpu1"}}},
        {"to", Lattice::Value{std::string{"edge-b.cpu0"}}},
        {"transport", Lattice::Value{std::string{"telemetry"}}},
        {"duplex", Lattice::Value{std::string{"one-way"}}},
        {"gbps", Lattice::Value{1.0}},
        {"us", Lattice::Value{120.0}},
        {"usable", Lattice::Value{false}},
    }});
    root.emplace("links", Lattice::Value{std::move(links)});

    // Reject self-node collision cleanly.
    bool threwCollision = false;
    try {
        (void)Nodes::parseVirtualTopology(root, "server-a", 1);
    } catch (const Lattice::ExceptionBase&) { threwCollision = true; }
    CHECK(threwCollision, "self node name must be rejected");

    Nodes::Router router{"desk"};
    router.setDevices({{"cpu0", Kind::Cpu, {}, 16}, {"gpu0", Kind::Gpu, {}}});

    const auto parsed = Nodes::parseVirtualTopology(root, router.node(), 2);
    REQUIRE(parsed.nodes.size() == 2);
    REQUIRE(parsed.meta.size() == 8);

    const auto extraResources = Nodes::applyVirtualTopology(router.graph(), {}, parsed);
    std::vector<Nodes::DomainMeta> meta = {
        {"desk", "cpu0", "cpu", "", "host", "", false},
        {"desk", "gpu0", "gpu", "", "up", "", false},
    };
    meta.insert(meta.end(), parsed.meta.begin(), parsed.meta.end());

    Nodes::TopologyTable domainsTable;
    Nodes::TopologyTable linksTable;
    REQUIRE(Nodes::syncDomainsTable(domainsTable, router.graph(), meta));
    REQUIRE(Nodes::syncLinksTable(linksTable, router.graph(), extraResources));
    CHECK(domainsTable.rows() == 10);

    const size_t gpuRow = domainRowOf(domainsTable, "server-a.gpu0");
    CHECK(domainsTable.cell(*domainsTable.findColumn("cluster"), gpuRow).get<std::string>() == "rack-a");
    CHECK(domainsTable.cell(*domainsTable.findColumn("virtual"), gpuRow).get<bool>());

    const size_t wifiRow = rowOf(linksTable, "server-a.cpu0", "edge-b.cpu0");
    CHECK(linksTable.cell(*linksTable.findColumn("duplex"), wifiRow).get<std::string>() == "dependent");
    CHECK(linksTable.cell(*linksTable.findColumn("resources"), wifiRow).get<std::string>() == "lab/wifi");

    const size_t telemetryRow = rowOf(linksTable, "server-a.cpu1", "edge-b.cpu0");
    CHECK(linksTable.cell(*linksTable.findColumn("duplex"), telemetryRow).get<std::string>() == "one-way");
    CHECK(!linksTable.cell(*linksTable.findColumn("usable"), telemetryRow).get<bool>());

    const auto route = router.graph().route(*router.graph().find({"server-a", "gpu0"}),
                                            *router.graph().find({"edge-b", "gpu0"}), 64ull << 20);
    CHECK(route.found, "virtual topology supports cross-node routing");
    CHECK(route.hops.size() == 3, "server-a.gpu0 -> server-a.cpu0 -> edge-b.cpu0 -> edge-b.gpu0");

    for (const auto& name : parsed.nodes) router.graph().forget(name);
    CHECK(router.graph().domains().size() == 2, "forgetting clears all virtual nodes");
}
