#include <lattice-test/Tests.hpp>

#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <Lattice/kernel/DLLoader.hpp>
#include <Lattice/kernel/PackageManager.hpp>
#include <journal/Journal.hpp>

using namespace Lattice;

namespace {

struct JournalFixture : Fixture {
    Context run_ctx;
    NodeId root = InvalidNodeId;
    DLLoader dlLoader;
    PackageManager packageManager;

    JournalFixture() : packageManager(run_ctx.nodes, dlLoader) {
        run_ctx.nodes.packages = &packageManager;
        root = run_ctx.nodes.factory.folder(InvalidNodeId, "Root");
    }

    ~JournalFixture() override { run_ctx.nodes.ops.destroyBranch(root); }
};

struct SampleOwner {};

struct CountingArg { int* calls = nullptr; };

struct DecodedBinaryWindow {
    uint32_t totalRows = 0;
    uint32_t firstRow = 0;
    uint32_t rowCount = 0;
    uint32_t colCount = 0;
    std::vector<uint8_t> colTypes;
    std::vector<int64_t> ids;
    std::vector<std::string> times;
    std::vector<std::string> levels;
    std::vector<std::string> sources;
    std::vector<std::string> texts;
    std::vector<std::string> codes;
    std::vector<std::string> locations;
    std::vector<int64_t> counts;
    std::vector<std::string> states;
};

DecodedBinaryWindow decodeWindow(const std::vector<std::byte>& bytes) {
    DecodedBinaryWindow out;
    size_t pos = 0;
    auto read = [&](void* dst, size_t size) {
        std::memcpy(dst, bytes.data() + pos, size);
        pos += size;
    };
    auto align = [&] { pos = (pos + 7u) & ~size_t{7u}; };

    uint32_t totalCols = 0;
    uint32_t firstCol = 0;
    read(&out.totalRows, 4);
    read(&out.firstRow, 4);
    read(&out.rowCount, 4);
    read(&totalCols, 4);
    read(&firstCol, 4);
    read(&out.colCount, 4);
    out.colTypes.resize(out.colCount);
    read(out.colTypes.data(), out.colCount);
    align();

    const auto readI64 = [&](std::vector<int64_t>& dst) {
        dst.resize(out.rowCount);
        if (out.rowCount > 0) read(dst.data(), out.rowCount * sizeof(int64_t));
        align();
    };
    const auto readUtf8 = [&](std::vector<std::string>& dst) {
        std::vector<uint32_t> offsets(out.rowCount + 1);
        read(offsets.data(), (out.rowCount + 1) * sizeof(uint32_t));
        const uint32_t bytesLen = offsets[out.rowCount];
        std::string pool(bytesLen, '\0');
        if (bytesLen > 0) read(pool.data(), bytesLen);
        align();
        dst.reserve(out.rowCount);
        for (uint32_t i = 0; i < out.rowCount; ++i)
            dst.emplace_back(pool.data() + offsets[i], offsets[i + 1] - offsets[i]);
    };

    readI64(out.ids);
    readUtf8(out.times);
    readUtf8(out.levels);
    readUtf8(out.sources);
    readUtf8(out.texts);
    readUtf8(out.codes);
    readUtf8(out.locations);
    readI64(out.counts);
    readUtf8(out.states);
    return out;
}

} // namespace

template<>
struct std::formatter<CountingArg> : std::formatter<int> {
    auto format(const CountingArg& arg, std::format_context& ctx) const {
        if (arg.calls) ++(*arg.calls);
        return std::formatter<int>::format(9, ctx);
    }
};

TEST(Journal_CaptureMaintainCountersAndLocation, Fixture,
     "Manager collects messages asynchronously, drains on maintain(), tracks counters, and keeps exception location.") {
    Journal::Manager journal;
    int notifyCallbacks = 0;
    journal.setOnChanged([&] { ++notifyCallbacks; });

    Message::info("Boot", "initialized");
    Message::warning("GPU", "fallback adapter");
    const Lattice::Exception<SampleOwner> err("device lost");
    const std::exception& base = err;
    Message::exception("Wgpu", base, "WGPU_LOST");

    // Drained only on maintain()
    REQUIRE(journal.totalCount() == 0);
    REQUIRE(notifyCallbacks == 0);

    journal.maintain();

    REQUIRE(notifyCallbacks == 1);
    REQUIRE(journal.totalCount() == 3);
    REQUIRE(journal.unreadCount() == 3);
    REQUIRE(journal.unreadWarnings() == 1);
    REQUIRE(journal.unreadErrors() == 1);
    REQUIRE(journal.activeCount() == 2); // warning + exception (default notifyLevels = "problems")

    REQUIRE(journal.entry(0).level == MessageLevel::Info);
    REQUIRE(journal.entry(0).source == "Boot");
    REQUIRE(journal.entry(0).time.size() == 8);
    REQUIRE(!journal.entry(0).active);

    REQUIRE(journal.entry(1).level == MessageLevel::Warning);
    REQUIRE(journal.entry(1).active);

    REQUIRE(journal.entry(2).level == MessageLevel::Exception);
    REQUIRE(journal.entry(2).source == err.tag());
    REQUIRE(journal.entry(2).code == "WGPU_LOST");
    REQUIRE(journal.entry(2).location.starts_with("Journal_tests.cpp:"));
    REQUIRE(journal.entry(2).active);
}

TEST(Journal_DeduplicationRingLimitAndToastReopen, Fixture,
     "Consecutive identical messages collapse cleanly, reopen dismissed toasts, and respect ring limit.") {
    Journal::Manager journal;
    REQUIRE(journal.setLimit(3));

    Message::emit(
        Message{.level = MessageLevel::Error, .source = "Shader", .text = "compile failed", .code = "E_COMP"});
    journal.maintain();

    REQUIRE(journal.totalCount() == 1);
    REQUIRE(journal.entry(0).count == 1);
    Message::emit(
        Message{.level = MessageLevel::Error, .source = "Shader", .text = "compile failed", .code = "E_COMP"});
    Message::emit(
        Message{.level = MessageLevel::Error, .source = "Shader", .text = "compile failed", .code = "E_COMP"});
    journal.maintain();

    REQUIRE(journal.totalCount() == 1);
    REQUIRE(journal.entry(0).count == 3);
    REQUIRE(journal.activeCount() == 1);

    const int64_t toastId = static_cast<int64_t>(journal.entry(0).id);
    REQUIRE(journal.dismiss(toastId));
    REQUIRE(journal.activeCount() == 0);
    REQUIRE(journal.unreadErrors() == 0);

    // Repeating the same error re-activates the toast in place with the same entry id
    Message::emit(
        Message{.level = MessageLevel::Error, .source = "Shader", .text = "compile failed", .code = "E_COMP"});
    journal.maintain();
    REQUIRE(journal.totalCount() == 1);
    REQUIRE(journal.entry(0).id == static_cast<uint64_t>(toastId));
    REQUIRE(journal.entry(0).count == 4);
    REQUIRE(journal.activeCount() == 1);
    REQUIRE(journal.unreadErrors() == 1);

    // Disabling deduplication keeps consecutive messages separate and trims oldest beyond limit=3
    journal.deduplicate = false;
    Message::info("S1", "one");
    Message::info("S2", "two");
    Message::info("S3", "three");
    journal.maintain();

    REQUIRE(journal.totalCount() == 3);
    REQUIRE(journal.entry(0).source == "S1");
    REQUIRE(journal.entry(2).source == "S3");
    REQUIRE(journal.unreadErrors() == 0);
    REQUIRE(journal.activeCount() == 0);
}

TEST(Journal_FiltersNarrowBusAndSourceWildcards, Fixture,
     "Stepped presets narrow MessageSubscription formatting, reject invalid presets, and filter sources.") {
    Journal::Manager journal;

    REQUIRE(!journal.setLogLevels("bogus_level"));
    REQUIRE(!journal.setNotifyLevels("error, exception"));
    REQUIRE(!journal.setSystemLevels("???"));
    REQUIRE(!journal.setLimit(0));
    REQUIRE(!journal.setLimit(200000));

    REQUIRE(journal.setLogLevels("info"));
    REQUIRE(journal.setNotifyLevels("errors"));
    REQUIRE(journal.setSystemLevels("exception"));
    REQUIRE(journal.setAllowedSources("Wgui*, Kernel"));
    REQUIRE(journal.setMutedSources("Wgui:Spam"));

    REQUIRE(journal.logLevels == "info");
    REQUIRE(journal.notifyLevels == "errors");
    REQUIRE(journal.systemLevels == "exception");

    // Verify Message bus skips std::format for Trace when preset is "info" (and no other subscriber wants Trace)
    int skippedFormatCalls = 0;
    Message::trace("Kernel", "value={}", CountingArg{&skippedFormatCalls});
    REQUIRE(skippedFormatCalls == 0);

    Message::info("Kernel", "kept info");
    Message::warning("Wgui:Bridge", "kept warn only");
    Message::warning("Wgui:Spam", "muted warn");
    Message::warning("Graphics", "not allowed warn");
    Message::error("Kernel", "err toast");
    Message::exception("Wgui:Layout", "exc toast+sys");
    journal.maintain();

    REQUIRE(journal.totalCount() == 4);
    REQUIRE(journal.entry(0).level == MessageLevel::Info);
    REQUIRE(!journal.entry(0).active);
    REQUIRE(!journal.entry(0).systemNotified);

    REQUIRE(journal.entry(1).source == "Wgui:Bridge");
    REQUIRE(!journal.entry(1).active);
    REQUIRE(!journal.entry(1).systemNotified);

    REQUIRE(journal.entry(2).source == "Kernel");
    REQUIRE(journal.entry(2).active);
    REQUIRE(!journal.entry(2).systemNotified);

    REQUIRE(journal.entry(3).source == "Wgui:Layout");
    REQUIRE(journal.entry(3).active);
    REQUIRE(journal.entry(3).systemNotified);
}

TEST(
    Journal_TableBinaryWindowReadOnlyAndActions, JournalFixture,
    "Journal table projection provides 9 read-only columns, binary window with stamp, and clear/markRead/dismissAll.") {
    auto journal = NodeBuild{fixture.root, fixture.run_ctx.nodes}.emplace<Journal::Manager>("journal");
    using Entry = Journal::Entry;
    const ExportId entriesId = journal.table("entries", &Journal::Manager::entries)
                                   .stamp(&Journal::Manager::stamp)
                                   .column("id", [](const Entry& e) { return static_cast<int64_t>(e.id); })
                                   .column("time", &Entry::time)
                                   .column("level", [](const Entry& e) { return Lattice::messageLevelName(e.level); })
                                   .column("source", &Entry::source)
                                   .column("text", &Entry::text)
                                   .column("code", &Entry::code)
                                   .column("location", &Entry::location)
                                   .column("count", [](const Entry& e) { return static_cast<int64_t>(e.count); })
                                   .column("state", [](const Entry& e) -> std::string_view {
                                       return e.active ? "active" : (e.unread ? "unread" : "read");
                                   });

    Message::info("App", "started");
    Message::warning("App", "slow io");
    journal->maintain();

    ExportsView view{fixture.run_ctx.nodes};
    const Table* table = view.table(entriesId);
    REQUIRE(table != nullptr);
    REQUIRE(table->rows() == 2);
    REQUIRE(table->columns() == 9);
    REQUIRE(table->column(0).name() == "id");
    REQUIRE(table->column(7).name() == "count");
    REQUIRE(table->column(8).name() == "state");

    for (size_t c = 0; c < table->columns(); ++c) REQUIRE(!table->columnEditable(c));

    bool threwWrite = false;
    try {
        const_cast<Table*>(table)->set(7, 0, Value{int64_t{99}});
    } catch (const std::exception&) { threwWrite = true; }
    REQUIRE(threwWrite);

    std::vector<std::byte> buf;
    uint64_t stamp = 0;
    REQUIRE(table->readBinaryWindow({.firstRow = 0, .rowCount = 10}, buf, stamp));
    REQUIRE(stamp != 0);
    const auto decoded = decodeWindow(buf);
    REQUIRE(decoded.totalRows == 2);
    REQUIRE(decoded.rowCount == 2);
    REQUIRE(decoded.levels[0] == "info");
    REQUIRE(decoded.levels[1] == "warning");
    REQUIRE(decoded.texts[0] == "started");
    REQUIRE(decoded.states[0] == "unread");
    REQUIRE(decoded.states[1] == "active");

    // Unchanged stamp returns empty buffer
    REQUIRE(table->readBinaryWindow({.firstRow = 0, .rowCount = 10}, buf, stamp));
    REQUIRE(buf.empty());

    journal->markRead();
    journal->dismissAll();
    REQUIRE(journal->unreadCount() == 0);
    REQUIRE(journal->activeCount() == 0);
    REQUIRE(table->cell(8, 0).get<std::string>() == "read");
    REQUIRE(table->cell(8, 1).get<std::string>() == "read");

    journal->clear();
    REQUIRE(journal->totalCount() == 0);
    REQUIRE(table->rows() == 0);
}

TEST(Journal_MultithreadedEmitDrain, Fixture,
     "Concurrent emissions across threads drain cleanly in maintain() without loss.") {
    Journal::Manager journal;
    journal.deduplicate = false;

    constexpr int kThreads = 4;
    constexpr int kPerThread = 25;
    std::vector<std::thread> workers;
    workers.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([t] {
            for (int i = 0; i < kPerThread; ++i) Message::info("Worker", "t{}:i{}", t, i);
        });
    }
    for (auto& w : workers) w.join();

    journal.maintain();
    REQUIRE(journal.totalCount() == static_cast<size_t>(kThreads * kPerThread));
}

TEST(Journal_PackageCompositionAndActions, JournalFixture,
     "Journal package exports parameters, locked counters, table actions, post/active/recent/dismiss/clear.") {
    auto& nodes = fixture.run_ctx.nodes;
    const std::filesystem::path pkgDir = std::filesystem::path(LAB_ROOT) / "packages" / "journal";
    fixture.packageManager.scanDirectory(pkgDir);
    fixture.packageManager.checkCandidates();
    fixture.packageManager.loadCandidates();

    const NodeId journalNode = nodes.builder.add(fixture.root, fixture.run_ctx.blueprints.resolve("Journal"));
    REQUIRE(journalNode != InvalidNodeId);

    const ExportId notifyLevels = nodes.exports.find(journalNode, "notifyLevels");
    const ExportId unreadErr = nodes.exports.find(journalNode, "unreadErrors");
    const ExportId activeCount = nodes.exports.find(journalNode, "activeCount");
    const ExportId postAct = nodes.exports.find(journalNode, "post");
    const ExportId activeAct = nodes.exports.find(journalNode, "active");
    const ExportId dismissAct = nodes.exports.find(journalNode, "dismiss");
    const ExportId clearAct = nodes.exports.find(journalNode, "clear");
    REQUIRE(notifyLevels != InvalidExportId && unreadErr != InvalidExportId && activeCount != InvalidExportId &&
            postAct != InvalidExportId && activeAct != InvalidExportId && dismissAct != InvalidExportId &&
            clearAct != InvalidExportId);
    REQUIRE(nodes.exports.find(journalNode, "rows") == InvalidExportId);
    const ExportId entriesId = ExportsView{nodes}.find(journalNode, "entries");
    REQUIRE(entriesId != InvalidExportId && ExportsView{nodes}.kind(entriesId) == ExportKind::Table);
    REQUIRE(nodes.exports.locked(unreadErr));
    REQUIRE(nodes.exports.rules(notifyLevels).choices.size() == Journal::LevelPresets.size());
    REQUIRE(static_cast<bool>(nodes.exports.set(notifyLevels, Value{"errors"})));
    REQUIRE(nodes.exports.value(notifyLevels).get<std::string>() == "errors");
    REQUIRE(!nodes.exports.set(notifyLevels, Value{"error, exception"}));

    // Post an error through the action and drain in maintain()
    {
        ActionContext ctx{journalNode};
        const std::vector<Value> args{Value{"error"}, Value{"disk full"}, Value{"Storage"}};
        nodes.exports.invoke(postAct, ctx, args);
    }
    nodes.ops.maintain();

    REQUIRE(nodes.exports.value(unreadErr).get<int64_t>() == 1);
    REQUIRE(nodes.exports.value(activeCount).get<int64_t>() == 1);

    // active() returns the posted toast
    Value activeResult;
    {
        ActionContext ctx{journalNode};
        nodes.exports.invoke(activeAct, ctx, {});
        REQUIRE(ctx.output().size() == 1);
        activeResult = std::get<Value>(ctx.output().front());
    }
    const auto& items = activeResult.require<Array>();
    REQUIRE(items.size() == 1);
    const auto& first = items.front().require<Object>();
    const int64_t toastId = first.at("id").get<int64_t>();
    REQUIRE(first.at("level").get<std::string>() == "error");
    REQUIRE(first.at("source").get<std::string>() == "Storage");
    REQUIRE(first.at("text").get<std::string>() == "disk full");

    // dismiss(id) hides the toast
    {
        ActionContext ctx{journalNode};
        const std::vector<Value> args{Value{toastId}};
        nodes.exports.invoke(dismissAct, ctx, args);
    }
    REQUIRE(nodes.exports.value(activeCount).get<int64_t>() == 0);
    REQUIRE(nodes.exports.value(unreadErr).get<int64_t>() == 0);

    // ExportsView::readTableRows exposes captured rows
    const auto tableWindow = ExportsView{nodes}.readTableRows(entriesId, {.firstRow = 0, .rowCount = 10});
    REQUIRE(tableWindow.rows.size() >= 1);

    // clear() empties everything
    {
        ActionContext ctx{journalNode};
        nodes.exports.invoke(clearAct, ctx, {});
    }
    REQUIRE(nodes.exports.value(nodes.exports.find(journalNode, "totalCount")).get<int64_t>() == 0);
}
