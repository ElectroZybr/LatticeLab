#include <lattice-test/Tests.hpp>

#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <Lattice/kernel/DLLoader.hpp>
#include <Lattice/kernel/PackageManager.hpp>
#include <glm/vec3.hpp>
#include <telemetry/Channel.hpp>
#include <telemetry/Manager.hpp>
#include <telemetry/Sink.hpp>
#include <telemetry/StepQueue.hpp>
#include <telemetry/TimeSeries.hpp>

using namespace Lattice;

namespace {

struct RuntimeFixture : Fixture {
    Context ctx;
    NodeId root = InvalidNodeId;
    DLLoader dlLoader;
    PackageManager packageManager;

    RuntimeFixture() : packageManager(ctx.nodes, dlLoader) {
        ctx.nodes.packages = &packageManager;
        root = ctx.nodes.factory.folder(InvalidNodeId, "Root");
    }

    ~RuntimeFixture() override { ctx.nodes.ops.destroyBranch(root); }

    Lattice::NodeBuild build(NodeId id) {
        ctx.nodes.registry.require(id);
        return Lattice::NodeBuild{id, ctx.nodes};
    }
};

struct Observed {
    double temperature = 300.0;
    double simTime = 0.0;
    glm::vec3 velocity{1.0f, 2.5f, -3.0f};
    Lattice::Status status;
};

struct RecordingSink final : Telemetry::SinkAPI {
    std::vector<Telemetry::Sample> samples;
    void onSample(double x, double y) override { samples.push_back({x, y}); }
};

bool near(double a, double b, double eps = 1e-9) { return std::abs(a - b) <= eps; }

} // namespace

TEST(Telemetry_TimeSeriesRingStatsAndDownsample, Fixture,
     "Кольцевой буфер TimeSeries, изменение ёмкости, сводная статистика и min-max downsampling.") {
    Telemetry::TimeSeries series(4);
    series.push(0.0, 10.0);
    series.push(1.0, 20.0);
    series.push(2.0, 30.0);
    series.push(3.0, 40.0);
    series.push(4.0, 50.0); // overwrites (0.0, 10.0)

    REQUIRE(series.size() == 4);
    REQUIRE(near(series.at(0).x, 1.0));
    REQUIRE(near(series.at(0).y, 20.0));
    REQUIRE(near(series.at(3).y, 50.0));

    const auto st = series.stats();
    REQUIRE(st.count == 5);
    REQUIRE(near(st.last, 50.0));
    REQUIRE(near(st.min, 20.0));
    REQUIRE(near(st.max, 50.0));
    REQUIRE(near(st.avg, 35.0));
    REQUIRE(near(st.rate, 10.0));

    // Shrink keeps latest samples.
    series.setCapacity(2);
    REQUIRE(series.size() == 2);
    REQUIRE(near(series.at(0).x, 3.0));
    REQUIRE(near(series.at(1).x, 4.0));

    // Downsample preserves sharp spike inside a bucket.
    Telemetry::TimeSeries spiked(100);
    for (int i = 0; i < 100; ++i) spiked.push(static_cast<double>(i), (i == 37) ? 999.0 : 1.0);
    std::vector<Telemetry::Sample> down;
    spiked.downsample(10, down);
    REQUIRE(down.size() <= 10);
    bool foundSpike = false;
    for (const auto& s : down)
        if (near(s.y, 999.0)) foundSpike = true;
    REQUIRE(foundSpike);
}

TEST(Telemetry_TimeSeriesBinaryTable, RuntimeFixture,
     "Декларативная проекция TimeSeries отдаёт read-only 2D бинарное окно и пропускает неизменённый снимок.") {
    auto ch = fixture.build(fixture.root).emplace<Telemetry::Channel>("ch");
    ch->series().setCapacity(8);
    ch->series().push(1.5, 10.25);
    ch->series().push(2.5, 20.5);
    ch->series().push(3.5, 30.75);

    const Lattice::ExportId samplesId = ch.table("samples", ch->series())
                                            .stamp(&Telemetry::TimeSeries::stamp)
                                            .span("x", &Telemetry::TimeSeries::rawX)
                                            .span("y", &Telemetry::TimeSeries::rawY);

    Lattice::ExportsView view{fixture.ctx.nodes};
    REQUIRE(fixture.ctx.nodes.exports.owned(ch.id()).size() == 1);
    const Lattice::Table* table = view.table(samplesId);
    REQUIRE(table != nullptr);
    REQUIRE(table->rows() == 3);
    REQUIRE(table->columns() == 2);
    REQUIRE(!table->columnEditable(0));
    REQUIRE(!table->columnEditable(1));
    REQUIRE(near(table->cell(0, 1).get<double>(), 2.5));
    REQUIRE(near(table->cell(1, 2).get<double>(), 30.75));

    std::vector<std::byte> buf;
    uint64_t stamp = 0;
    const Lattice::TableWindow win{.firstRow = 1, .rowCount = 2, .firstCol = 0, .colCount = 2};
    REQUIRE(view.readTableBinary(samplesId, win, buf, stamp));
    REQUIRE(stamp == ch->series().stamp());
    REQUIRE(buf.size() % 8 == 0);

    uint32_t header[6]{};
    std::memcpy(header, buf.data(), sizeof(header));
    REQUIRE(header[0] == 3u); // totalRows
    REQUIRE(header[1] == 1u); // firstRow
    REQUIRE(header[2] == 2u); // rowCount
    REQUIRE(header[3] == 2u); // totalCols
    REQUIRE(header[4] == 0u); // firstCol
    REQUIRE(header[5] == 2u); // colCount
    REQUIRE(static_cast<BinaryColumnType>(buf[24]) == BinaryColumnType::F64);
    REQUIRE(static_cast<BinaryColumnType>(buf[25]) == BinaryColumnType::F64);

    // Header (24) + 2 type bytes padded to 32 bytes.
    double xVals[2]{};
    double yVals[2]{};
    std::memcpy(xVals, buf.data() + 32, sizeof(xVals));
    std::memcpy(yVals, buf.data() + 32 + sizeof(xVals), sizeof(yVals));
    REQUIRE(near(xVals[0], 2.5));
    REQUIRE(near(xVals[1], 3.5));
    REQUIRE(near(yVals[0], 20.5));
    REQUIRE(near(yVals[1], 30.75));

    // Unchanged stamp yields empty payload and returns true.
    REQUIRE(table->readBinaryWindow(win, buf, stamp));
    REQUIRE(buf.empty());
}

TEST(Telemetry_StepQueueConcurrentAndOverflow, Fixture,
     "SPSC StepQueue и StepSampler передают шаги из рабочего потока без пропусков и считают переполнение.") {
    Telemetry::StepQueue small(4);
    size_t pushed = 0;
    for (int i = 0; i < 16; ++i)
        if (small.push(static_cast<double>(i), static_cast<double>(i * 2))) ++pushed;
    REQUIRE(pushed == small.capacity());
    REQUIRE(small.dropped() == 16 - pushed);

    Telemetry::StepQueue queue(1024);
    constexpr int Total = 20000;
    double simStep = 0.0;
    Telemetry::StepSampler sampler(queue, [&] { return simStep * 3.0; }, [&] { return simStep; });

    std::atomic<bool> done{false};
    std::thread producer([&] {
        for (int i = 0; i < Total; ++i) {
            simStep = static_cast<double>(i);
            const uint64_t before = queue.dropped();
            sampler.run();
            while (queue.dropped() > before) {
                std::this_thread::yield();
                if (queue.push(simStep, simStep * 3.0)) break;
            }
        }
        done.store(true, std::memory_order_release);
    });

    std::vector<Telemetry::Sample> received;
    received.reserve(Total);
    while (!done.load(std::memory_order_acquire) || received.size() < Total) {
        queue.drain([&](const Telemetry::Sample& s) { received.push_back(s); });
        if (!done.load(std::memory_order_acquire)) std::this_thread::yield();
    }
    producer.join();

    REQUIRE(received.size() == Total);
    for (int i = 0; i < Total; ++i) {
        REQUIRE(near(received[size_t(i)].x, static_cast<double>(i)));
        REQUIRE(near(received[size_t(i)].y, static_cast<double>(i * 3)));
    }
}

TEST(Telemetry_ChannelModesReconnectAndExport, RuntimeFixture,
     "Channel: произвольная шкала X, компоненты вектора, StatusView, on_change, переподключение и экспорт.") {
    auto& nodes = fixture.ctx.nodes;
    auto rootBuild = fixture.build(fixture.root);
    auto sim = rootBuild.emplace<Observed>("sim");
    sim.param("temperature", &Observed::temperature);
    sim.param("sim_time", &Observed::simTime);
    sim.param("velocity", &Observed::velocity);
    sim.status(sim->status);
    sim->status.touch(std::chrono::microseconds(2500));

    // Periodic channel with custom X scale (sim_time) and vector component (.y).
    Telemetry::Channel ch;
    RecordingSink sink;
    ch.setSinks({&sink});
    ch.attach(ExportsView{nodes}, TreeView{nodes}, StatusView{nodes}, fixture.root);
    REQUIRE(ch.setPeriodMs(0.0));
    REQUIRE(ch.setXSource("/sim/sim_time"));
    REQUIRE(ch.setSource("/sim/velocity.y"));
    REQUIRE(ch.connected());

    sim->simTime = 0.5;
    ch.tick();
    sim->simTime = 1.5;
    sim->velocity.y = 7.5f;
    ch.tick();

    REQUIRE(ch.series().size() == 2);
    REQUIRE(near(ch.series().at(0).x, 0.5));
    REQUIRE(near(ch.series().at(0).y, 2.5));
    REQUIRE(near(ch.series().at(1).x, 1.5));
    REQUIRE(near(ch.series().at(1).y, 7.5));
    REQUIRE(sink.samples.size() == 2);

    // Status latency source in ms.
    Telemetry::Channel statusCh;
    statusCh.attach(ExportsView{nodes}, TreeView{nodes}, StatusView{nodes}, fixture.root);
    REQUIRE(statusCh.setPeriodMs(0.0));
    REQUIRE(statusCh.setXScale("index"));
    REQUIRE(statusCh.setSource("status:/sim"));
    statusCh.tick();
    REQUIRE(statusCh.series().size() == 1);
    REQUIRE(near(statusCh.series().at(0).x, 0.0));
    REQUIRE(near(statusCh.series().at(0).y, 2.5, 1e-3));

    // On-change channel + graceful disconnect & automatic reconnect after target retirement.
    Telemetry::Channel onChange;
    onChange.attach(ExportsView{nodes}, TreeView{nodes}, StatusView{nodes}, fixture.root);
    REQUIRE(onChange.setMode("on_change"));
    REQUIRE(onChange.setXScale("index"));
    REQUIRE(onChange.setSource("/sim/temperature"));
    REQUIRE(onChange.connected());

    const ExportId tempId = nodes.exports.find(sim.id(), "temperature");
    REQUIRE(nodes.exports.set(tempId, Value{310.0}));
    REQUIRE(nodes.exports.set(tempId, Value{325.0}));
    REQUIRE(onChange.series().size() == 2);

    nodes.builder.del(fixture.root, sim.id());
    nodes.ops.maintain();
    REQUIRE(!onChange.connected());
    REQUIRE(onChange.series().size() == 2); // history preserved

    auto sim2 = fixture.build(fixture.root).emplace<Observed>("sim");
    sim2.param("temperature", &Observed::temperature);
    nodes.ops.maintain(); // triggers observeBuilds -> automatic reconnect
    REQUIRE(onChange.connected());
    const ExportId tempId2 = nodes.exports.find(sim2.id(), "temperature");
    REQUIRE(nodes.exports.set(tempId2, Value{340.0}));
    REQUIRE(onChange.series().size() == 3);
    REQUIRE(near(onChange.series().at(2).y, 340.0));

    // Export CSV snapshot.
    const auto tmpFile = std::filesystem::temp_directory_path() / "latticelab_telemetry_test.csv";
    std::filesystem::remove(tmpFile);
    onChange.exportFile(tmpFile);
    std::ifstream in(tmpFile);
    REQUIRE(in.good());
    std::string header;
    std::getline(in, header);
    REQUIRE(header == "index,/sim/temperature");
    std::filesystem::remove(tmpFile);
}
