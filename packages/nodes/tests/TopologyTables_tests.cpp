#include <lattice-test/Tests.hpp>

#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <cmath>
#include <cstring>
#include <nodes/Router.hpp>
#include <nodes/TopologyTables.hpp>
#include <nodes/VirtualTopology.hpp>
#include <vector>

namespace {

using Kind = Nodes::Router::Device::Kind;

const Nodes::LinkRow& rowOf(const Nodes::LinksTable& table, std::string_view from, std::string_view to) {
    for (const auto& row : table.rows()) {
        if (row.from == from && row.to == to) return row;
    }
    REQUIRE(false, "expected link row not found");
    return table.rows().front();
}

const Nodes::DomainRow& domainRowOf(const Nodes::DomainsTable& table, std::string_view id) {
    for (const auto& row : table.rows()) {
        if (row.id == id) return row;
    }
    REQUIRE(false, "expected domain row not found");
    return table.rows().front();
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

    Nodes::LinksTable table;
    REQUIRE(Nodes::syncLinksTable(table, graph), "initial sync updates table");
    REQUIRE(table.size() == 5, "one row per directed edge");

    const auto& pcieUp = rowOf(table, "desk.cpu0", "desk.gpu0");
    CHECK(pcieUp.duplex == "independent");
    CHECK(pcieUp.observed == "dependent");
    CHECK(std::abs(pcieUp.specGbps - 12.0) < 1e-9);
    CHECK(std::abs(pcieUp.specUs - 10.0) < 1e-9);
    CHECK(std::abs(pcieUp.benchGbps - 9.5) < 1e-9);
    CHECK(std::abs(pcieUp.benchUs - 14.0) < 1e-9);
    CHECK(pcieUp.usable);

    const auto& pcieDown = rowOf(table, "desk.gpu0", "desk.cpu0");
    CHECK(pcieDown.duplex == "independent");
    CHECK(pcieDown.observed == "dependent");
    CHECK(std::isfinite(pcieDown.benchGbps) && pcieDown.benchGbps == 0.0);
    CHECK(std::isfinite(pcieDown.benchUs) && pcieDown.benchUs == 0.0);

    const auto& wifiOut = rowOf(table, "desk.cpu0", "laptop.cpu0");
    CHECK(wifiOut.duplex == "dependent");
    CHECK(wifiOut.resources == "desk/net:rx");

    const auto& orphanRow = rowOf(table, "desk.cpu0", "storage.nvme0");
    CHECK(orphanRow.duplex == "one-way");
    CHECK(orphanRow.observed.empty());
    CHECK(!orphanRow.usable);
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

    Nodes::DomainsTable table;
    REQUIRE(Nodes::syncDomainsTable(table, router.graph(), meta));
    REQUIRE(table.size() == 4);

    const auto& cpuRow = domainRowOf(table, "desk.cpu0");
    CHECK(cpuRow.kind == "cpu");
    CHECK(cpuRow.cluster == "local");
    CHECK(cpuRow.executors == "pool ×16 (cpu)");
    CHECK(cpuRow.status == "host");
    CHECK(cpuRow.treePath == "/Nodes:Nodes/Node:desk/CpuDevice:cpu0");
    CHECK(!cpuRow.isVirtual);

    const auto& gpuRow = domainRowOf(table, "desk.gpu0");
    CHECK(gpuRow.kind == "gpu");
    CHECK(gpuRow.executors == "compute");

    const auto& laptopRow = domainRowOf(table, "laptop.cpu0");
    CHECK(laptopRow.kind == "cpu", "kind inferred from device name");
    CHECK(laptopRow.cluster == "remote-lan", "fallback meta by node");
    CHECK(laptopRow.status == "ready");
    CHECK(laptopRow.treePath == "/Nodes:Nodes/Node:laptop");

    const auto& virtualRow = domainRowOf(table, "simcluster.acc0");
    CHECK(virtualRow.kind == "gpu", "non-cpu name defaults to gpu");
    CHECK(virtualRow.isVirtual);
}

TEST(TopologyTables_readOnlyAndBinaryWindow, Lattice::Fixture) {
    Topology::Graph graph{"desk"};
    const auto cpu = graph.domain({"desk", "cpu0"});
    const auto gpu = graph.domain({"desk", "gpu0"});
    graph.edge(cpu, gpu, {.latency = std::chrono::microseconds{8}, .bandwidth = 16e9, .transport = "pcie"});

    Lattice::Context runtime;
    const auto rootId = runtime.nodes.factory.folder(Lattice::InvalidNodeId, "Topo");
    auto links = Lattice::NodeBuild{rootId, runtime.nodes}.emplace<Nodes::LinksTable>("links");
    const Lattice::ExportId linksId = links.table("links", &Nodes::LinksTable::rows)
                                          .stamp(&Nodes::LinksTable::stamp)
                                          .column("from", &Nodes::LinkRow::from)
                                          .column("to", &Nodes::LinkRow::to)
                                          .column("transport", &Nodes::LinkRow::transport)
                                          .column("duplex", &Nodes::LinkRow::duplex)
                                          .column("observed", &Nodes::LinkRow::observed)
                                          .column("spec_gbps", &Nodes::LinkRow::specGbps)
                                          .column("spec_us", &Nodes::LinkRow::specUs)
                                          .column("bench_gbps", &Nodes::LinkRow::benchGbps)
                                          .column("bench_us", &Nodes::LinkRow::benchUs)
                                          .column("usable", &Nodes::LinkRow::usable)
                                          .column("resources", &Nodes::LinkRow::resources);
    Lattice::ExportsView view{runtime.nodes};
    Lattice::Table& projected = *view.table(linksId);

    // Verify 0-row binary window produces valid 8-byte aligned output before first sync.
    {
        std::vector<std::byte> bytes;
        uint64_t stamp = 0;
        REQUIRE(projected.readBinaryWindow({.firstRow = 0, .rowCount = 16}, bytes, stamp));
        REQUIRE(!bytes.empty() && (bytes.size() % 8 == 0));
        CHECK(readScalar<uint32_t>(bytes, 8) == 0u, "rowCount is 0");
    }

    REQUIRE(Nodes::syncLinksTable(*links, graph));
    const uint64_t stampAfterFirst = links->stamp();
    CHECK(!Nodes::syncLinksTable(*links, graph), "identical table keeps stamp unchanged");
    CHECK(links->stamp() == stampAfterFirst);

    for (size_t c = 0; c < projected.columns(); ++c) CHECK(!projected.columnEditable(c), "read-only columns");
    bool threwSet = false;
    try {
        projected.set(0, 0, Lattice::Value{std::string{"other"}});
    } catch (const Lattice::ExceptionBase&) { threwSet = true; }
    CHECK(threwSet, "set rejects writes");

    bool threwResize = false;
    try {
        projected.resize(0);
    } catch (const Lattice::ExceptionBase&) { threwResize = true; }
    CHECK(threwResize, "resize rejects writes");

    std::vector<std::byte> payload;
    uint64_t streamStamp = 0;
    REQUIRE(projected.readBinaryWindow({.firstRow = 0, .rowCount = 10}, payload, streamStamp));
    REQUIRE(streamStamp == links->stamp());
    REQUIRE(payload.size() >= 40 && payload.size() % 8 == 0);
    CHECK(readScalar<uint32_t>(payload, 0) == 1u, "totalRows");
    CHECK(readScalar<uint32_t>(payload, 4) == 0u, "firstRow");
    CHECK(readScalar<uint32_t>(payload, 8) == 1u, "rowCount");
    CHECK(readScalar<uint32_t>(payload, 12) == uint32_t(projected.columns()), "totalCols");
    CHECK(readScalar<uint32_t>(payload, 16) == 0u, "firstCol");
    CHECK(readScalar<uint32_t>(payload, 20) == uint32_t(projected.columns()), "colCount");
    CHECK(payload[24] == std::byte(Lattice::BinaryColumnType::Utf8));
    CHECK(payload[29] == std::byte(Lattice::BinaryColumnType::F64));
    CHECK(payload[33] == std::byte(Lattice::BinaryColumnType::Bool));

    // Repeated poll with matching stamp clears payload.
    REQUIRE(projected.readBinaryWindow({.firstRow = 0, .rowCount = 10}, payload, streamStamp));
    CHECK(payload.empty());

    // Changing graph advances stamp.
    graph.setMeasured(graph.edges().front(), {std::chrono::microseconds{12}, 10e9, std::nullopt});
    REQUIRE(Nodes::syncLinksTable(*links, graph));
    CHECK(links->stamp() > stampAfterFirst);
    runtime.nodes.ops.destroyBranch(rootId);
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

    Nodes::DomainsTable domainsTable;
    Nodes::LinksTable linksTable;
    REQUIRE(Nodes::syncDomainsTable(domainsTable, router.graph(), meta));
    REQUIRE(Nodes::syncLinksTable(linksTable, router.graph(), extraResources));
    CHECK(domainsTable.size() == 10);

    const auto& gpuRow = domainRowOf(domainsTable, "server-a.gpu0");
    CHECK(gpuRow.cluster == "rack-a");
    CHECK(gpuRow.isVirtual);

    const auto& wifiRow = rowOf(linksTable, "server-a.cpu0", "edge-b.cpu0");
    CHECK(wifiRow.duplex == "dependent");
    CHECK(wifiRow.resources == "lab/wifi");

    const auto& telemetryRow = rowOf(linksTable, "server-a.cpu1", "edge-b.cpu0");
    CHECK(telemetryRow.duplex == "one-way");
    CHECK(!telemetryRow.usable);

    const auto route = router.graph().route(*router.graph().find({"server-a", "gpu0"}),
                                            *router.graph().find({"edge-b", "gpu0"}), 64ull << 20);
    CHECK(route.found, "virtual topology supports cross-node routing");
    CHECK(route.hops.size() == 3, "server-a.gpu0 -> server-a.cpu0 -> edge-b.cpu0 -> edge-b.gpu0");

    for (const auto& name : parsed.nodes) router.graph().forget(name);
    CHECK(router.graph().domains().size() == 2, "forgetting clears all virtual nodes");
}
