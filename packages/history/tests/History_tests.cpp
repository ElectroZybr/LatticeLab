#include <lattice-test/Tests.hpp>

#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <Lattice/kernel/DLLoader.hpp>
#include <Lattice/kernel/PackageManager.hpp>
#include <history/History.hpp>
#include <lattice-tools/BasicTable.hpp>

using namespace Lattice;

namespace {

History::Runtime makeRuntime(NodeSystem& nodes, NodeId root) {
    return {TreeView{nodes}, ExportsView{nodes}, TreeControl{nodes, root}, MutationsView{nodes.mutations}};
}

struct ParamsFixture : Fixture {
    Context run_ctx;
    NodeId root = InvalidNodeId;
    DLLoader dlLoader;
    PackageManager packageManager;

    ParamsFixture() : packageManager(run_ctx.nodes, dlLoader) {
        run_ctx.nodes.packages = &packageManager;
        root = run_ctx.nodes.factory.folder(InvalidNodeId, "Root");
    }

    ~ParamsFixture() override { run_ctx.nodes.ops.destroyBranch(root); }

    Lattice::NodeBuild build(NodeId id) {
        run_ctx.nodes.registry.require(id);
        return Lattice::NodeBuild{id, run_ctx.nodes};
    }
};

struct Settings {
    double dt = 0.1;
    std::string bg = "#111111";
    std::string scene = "#222222";
    Array items{Value{"a"}};
};

struct Device {
    std::string name;
    explicit Device(std::string n) : name(std::move(n)) {}
};

struct Renderer {
    virtual ~Renderer() = default;
    virtual std::string kind() const = 0;
};

struct HardwareRenderer final : Renderer {
    double gain = 1.0;
    std::string kind() const override { return "Hardware"; }
};

struct SoftwareRenderer final : Renderer {
    double gain = 2.0;
    std::string kind() const override { return "Software"; }
};

auto composeHardware(NodeBuild& slot) {
    auto obj = slot.construct<HardwareRenderer, Renderer>();
    obj.param("gain", &HardwareRenderer::gain);
    return obj;
}

auto composeSoftware(NodeBuild& slot) {
    auto obj = slot.construct<SoftwareRenderer, Renderer>();
    obj.param("gain", &SoftwareRenderer::gain);
    return obj;
}

struct DecodedBinaryWindow {
    uint32_t totalRows = 0;
    uint32_t firstRow = 0;
    uint32_t rowCount = 0;
    uint32_t colCount = 0;
    std::vector<uint8_t> colTypes;
    std::vector<int64_t> ids;
    std::vector<std::string> states;
    std::vector<std::string> categories;
    std::vector<std::string> targets;
    std::vector<std::string> labels;
    std::vector<int64_t> steps;
};

size_t align8(size_t n) { return (n + 7u) & ~size_t{7u}; }

std::vector<std::string> decodeUtf8Col(const std::vector<std::byte>& buf, size_t& cursor, uint32_t rowCount) {
    if (rowCount == 0) return {};
    const size_t offsetsBytes = static_cast<size_t>(rowCount + 1) * sizeof(uint32_t);
    REQUIRE(cursor + offsetsBytes <= buf.size());
    std::vector<uint32_t> offsets(rowCount + 1);
    std::memcpy(offsets.data(), buf.data() + cursor, offsetsBytes);
    REQUIRE(offsets[0] == 0);
    const size_t bytesStart = cursor + offsetsBytes;
    const size_t totalBytes = offsets[rowCount];
    const size_t span = align8(offsetsBytes + totalBytes);
    REQUIRE(cursor + span <= buf.size());

    std::vector<std::string> out;
    out.reserve(rowCount);
    for (uint32_t r = 0; r < rowCount; ++r) {
        REQUIRE(offsets[r] <= offsets[r + 1]);
        const char* ptr = reinterpret_cast<const char*>(buf.data() + bytesStart + offsets[r]);
        out.emplace_back(ptr, offsets[r + 1] - offsets[r]);
    }
    cursor += span;
    return out;
}

DecodedBinaryWindow decodeBinaryWindow(const std::vector<std::byte>& buf) {
    REQUIRE(buf.size() >= 32);
    REQUIRE(buf.size() % 8 == 0);
    DecodedBinaryWindow w;
    uint32_t words[6]{};
    std::memcpy(words, buf.data(), sizeof(words));
    w.totalRows = words[0];
    w.firstRow = words[1];
    w.rowCount = words[2];
    REQUIRE(words[3] == 6);
    REQUIRE(words[4] == 0);
    w.colCount = words[5];
    REQUIRE(w.colCount == 6);

    w.colTypes.resize(w.colCount);
    std::memcpy(w.colTypes.data(), buf.data() + 24, w.colCount);
    size_t cursor = align8(24 + w.colCount);
    REQUIRE(cursor == 32);

    const auto readI64Col = [&] {
        const size_t span = align8(static_cast<size_t>(w.rowCount) * sizeof(int64_t));
        REQUIRE(cursor + span <= buf.size());
        std::vector<int64_t> vals(w.rowCount);
        if (w.rowCount > 0) std::memcpy(vals.data(), buf.data() + cursor, vals.size() * sizeof(int64_t));
        cursor += span;
        return vals;
    };

    w.ids = readI64Col();
    w.states = decodeUtf8Col(buf, cursor, w.rowCount);
    w.categories = decodeUtf8Col(buf, cursor, w.rowCount);
    w.targets = decodeUtf8Col(buf, cursor, w.rowCount);
    w.labels = decodeUtf8Col(buf, cursor, w.rowCount);
    w.steps = readI64Col();
    REQUIRE(cursor == buf.size());
    return w;
}

} // namespace

TEST(History_ParamsLinksRangesAndDeepCopy, ParamsFixture,
     "Отмена и повтор параметров, ссылок, диапазонов и глубокая изоляция вложенных значений.") {
    auto& nodes = fixture.run_ctx.nodes;
    History::Manager history(makeRuntime(nodes, fixture.root), fixture.root);
    Settings settings;
    auto node = fixture.build(fixture.root);
    const ExportId dt = node.param("dt", settings.dt).range(0.01, 1.0);
    const ExportId bg = node.param("bg", settings.bg);
    const ExportId scene = node.param("scene", settings.scene);
    const ExportId items = node.param("items", settings.items);

    std::vector<std::pair<ExportId, ParamChange>> observed;
    const auto token =
        nodes.exports.observeParameters([&](ExportId id, ParamChange change) { observed.emplace_back(id, change); });

    Lattice::ExportsView view{nodes};
    REQUIRE(nodes.exports.set(dt, Value{0.5}));
    REQUIRE(view.set(nodes.exports.resolve(scene), Value{"&bg"}));
    REQUIRE(settings.scene == "#111111");
    REQUIRE(view.setRange(dt, ParamRange{Value{0.05}, Value{2.0}}, Value{1.5}));
    REQUIRE(nodes.exports.set(items, Value{Array{Value{"x"}, Value{"y"}}}));

    // Deep-copy isolation: mutating C++ vector after set must not corrupt stored snapshot
    settings.items.push_back(Value{"mutated"});

    REQUIRE(history.undoCount() == 4);
    REQUIRE(history.findStack("default")->cursor() == 4);
    REQUIRE(history.undo());
    REQUIRE(settings.items.size() == 1 && settings.items[0].get<std::string>() == "a");
    REQUIRE(history.undo());
    REQUIRE(settings.dt == 0.5);
    REQUIRE(!view.rangeOverride(dt).has_value());
    REQUIRE(history.undo());
    REQUIRE(!view.link(scene));
    REQUIRE(settings.scene == "#222222");
    REQUIRE(history.undo());
    REQUIRE(settings.dt == 0.1);
    REQUIRE(history.undoCount() == 0 && history.redoCount() == 4);
    REQUIRE(history.findStack("default")->cursor() == 0);

    // Observer notifications still fired during undo so Serialization/UI stay synced
    REQUIRE(!observed.empty());

    REQUIRE(history.redo());
    REQUIRE(settings.dt == 0.5);
    REQUIRE(history.redo());
    REQUIRE(view.link(scene) && view.link(scene)->name == "bg");
    REQUIRE(history.redo());
    REQUIRE(settings.dt == 1.5 && view.rangeOverride(dt).has_value());
    REQUIRE(history.redo());
    REQUIRE(settings.items.size() == 2 && settings.items[1].get<std::string>() == "y");
    REQUIRE(history.findStack("default")->cursor() == 4);

    nodes.exports.unobserveParameters(token);
}

TEST(History_ChoicesFocusSlotAndPathFallback, ParamsFixture,
     "Focus, переключение слота и восстановление параметра по пути после пересборки слота.") {
    auto& nodes = fixture.run_ctx.nodes;
    nodes.blueprints.addImplementation(implementation<Renderer, composeHardware>("Hardware"));
    nodes.blueprints.addImplementation(implementation<Renderer, composeSoftware>("Software"));

    History::Manager history(makeRuntime(nodes, fixture.root), fixture.root);
    auto node = fixture.build(fixture.root);
    auto cpu = node.emplace<Device>("cpu", "cpu").share();
    auto gpu = node.emplace<Device>("gpu", "gpu").share();
    node.focus<Device>(cpu.ref());
    auto slot = node.addSlot<Renderer>("renderer");
    slot.select("Hardware");

    const ExportId deviceParam = nodes.exports.find(fixture.root, "device");
    const ExportId rendererParam = nodes.exports.find(fixture.root, "renderer");
    const ExportId gain1 = nodes.exports.find(slot.id(), "gain");
    REQUIRE(gain1 != InvalidExportId);

    REQUIRE(nodes.exports.set(deviceParam, Value{"gpu"}));
    REQUIRE(nodes.exports.set(gain1, Value{4.5}));
    REQUIRE(nodes.exports.set(rendererParam, Value{"Software"}));
    nodes.ops.maintain();

    // Undo slot switch -> returns to Hardware, then undo gain -> resolves by fallbackPath + exportName!
    REQUIRE(history.undo());
    nodes.ops.maintain();
    REQUIRE(nodes.exports.value(rendererParam).get<std::string>() == "Hardware");

    REQUIRE(history.undo());
    const ExportId gainRebuilt = nodes.exports.find(slot.id(), "gain");
    REQUIRE(gainRebuilt != InvalidExportId);
    REQUIRE(nodes.exports.value(gainRebuilt).get<double>() == 1.0);

    REQUIRE(history.undo());
    REQUIRE(nodes.exports.value(deviceParam).get<std::string>() == "cpu");
}

TEST(History_TreeMoveAndParamsSingleStack, ParamsFixture,
     "Перенос узлов Builder::move и правки параметров идут в едином строгом стеке default без дыр.") {
    auto& nodes = fixture.run_ctx.nodes;
    History::Manager history(makeRuntime(nodes, fixture.root), fixture.root);
    const NodeId g1 = nodes.factory.folder(fixture.root, "g1");
    const NodeId g2 = nodes.factory.folder(fixture.root, "g2");
    const NodeId a = nodes.factory.folder(g1, "a");
    const NodeId b = nodes.factory.folder(g1, "b");
    const NodeId c = nodes.factory.folder(g1, "c");

    Settings s;
    const ExportId dt = fixture.build(g1).param("dt", s.dt);

    nodes.builder.move(a, g1, InvalidNodeId); // g1: b, c, a
    REQUIRE(nodes.exports.set(dt, Value{0.25}));
    nodes.builder.move(c, g2, InvalidNodeId); // g1: b, a; g2: c

    REQUIRE(history.undoCount() == 3);
    REQUIRE(history.undo());
    REQUIRE(nodes.registry.require(c).parent == g1);
    auto g1Kids = nodes.registry.children(g1);
    REQUIRE(g1Kids.size() == 3 && g1Kids[0] == b && g1Kids[1] == c && g1Kids[2] == a);

    REQUIRE(history.undo());
    REQUIRE(s.dt == 0.1);

    REQUIRE(history.undo());
    g1Kids = nodes.registry.children(g1);
    REQUIRE(g1Kids.size() == 3 && g1Kids[0] == a && g1Kids[1] == b && g1Kids[2] == c);

    REQUIRE(history.redo());
    REQUIRE(history.redo());
    REQUIRE(s.dt == 0.25);
    REQUIRE(history.redo());
    REQUIRE(nodes.registry.require(c).parent == g2);
}

TEST(History_DomainStacksIsolation, ParamsFixture,
     "Домены param/tree/table делят default, а atoms и layout живут в независимых стеках без взаимной обрезки.") {
    auto& nodes = fixture.run_ctx.nodes;
    History::Manager history(makeRuntime(nodes, fixture.root), fixture.root);

    Settings s;
    const ExportId dt = fixture.build(fixture.root).param("dt", s.dt);

    std::vector<std::string> atoms;
    const auto addAtom = [&](std::string atom) {
        atoms.push_back(atom);
        nodes.mutations.record(CustomMutation{
            .owner = fixture.root,
            .generation = nodes.registry.generation(fixture.root),
            .category = "atoms",
            .label = "addAtom:" + atom,
            .undo =
                [&atoms, atom] {
                    std::erase(atoms, atom);
                    return true;
                },
            .redo =
                [&atoms, atom] {
                    atoms.push_back(atom);
                    return true;
                },
        });
    };

    double splitRatio = 0.5;
    const ExportId ratio = fixture.build(fixture.root).param("ratio", splitRatio);

    REQUIRE(nodes.exports.set(dt, Value{0.2}));
    addAtom("H1");
    {
        auto g = nodes.mutations.group("split", "layout");
        REQUIRE(nodes.exports.set(ratio, Value{0.7}));
    }
    addAtom("O1");
    REQUIRE(nodes.exports.set(dt, Value{0.3}));

    REQUIRE(history.undoCount("default") == 2);
    REQUIRE(history.undoCount("atoms") == 2);
    REQUIRE(history.undoCount("layout") == 1);

    // Undo in default does not touch atoms or layout; new edit in default trims only default's redo tail
    REQUIRE(history.undo("default"));
    REQUIRE(s.dt == 0.2);
    REQUIRE(history.redoCount("default") == 1);

    REQUIRE(history.undo("atoms"));
    REQUIRE((atoms == std::vector<std::string>{"H1"}));
    REQUIRE(history.redoCount("atoms") == 1);

    REQUIRE(nodes.exports.set(dt, Value{0.4}));
    REQUIRE(history.redoCount("default") == 0);
    REQUIRE(history.redoCount("atoms") == 1);
    REQUIRE(history.undoCount("layout") == 1);

    REQUIRE(history.redo("atoms"));
    REQUIRE((atoms == std::vector<std::string>{"H1", "O1"}));
    REQUIRE(history.undo("layout"));
    REQUIRE(splitRatio == 0.5);
}

TEST(History_JumpCoalesceCancelSuppressAndInvalidSkip, ParamsFixture,
     "jump, склейка, вложенный cancel, suppress, setLimit и пропуск мёртвых узлов.") {
    auto& nodes = fixture.run_ctx.nodes;
    History::Manager history(makeRuntime(nodes, fixture.root), fixture.root);
    const NodeId temp = nodes.factory.folder(fixture.root, "temp");
    Settings tempS, mainS;
    const ExportId tempDt = fixture.build(temp).param("dt", tempS.dt);
    const ExportId mainDt = fixture.build(fixture.root).param("dt", mainS.dt);

    // Suppressed write is ignored
    {
        auto suppress = nodes.mutations.suppress();
        REQUIRE(nodes.exports.set(mainDt, Value{0.9}));
    }
    REQUIRE(history.undoCount() == 0);

    // Coalescing inside group + nested cancel + cross-group coalesce to no-op
    {
        auto outer = nodes.mutations.group("drag", "param", "slider:dt");
        REQUIRE(nodes.exports.set(mainDt, Value{1.0}));
        {
            auto inner = nodes.mutations.group("inner", "param");
            REQUIRE(nodes.exports.set(mainDt, Value{2.0}));
            inner.cancel();
        }
        REQUIRE(mainS.dt == 1.0);
        REQUIRE(nodes.exports.set(mainDt, Value{1.5}));
    }
    {
        auto g2 = nodes.mutations.group("drag", "param", "slider:dt");
        REQUIRE(nodes.exports.set(mainDt, Value{0.9}));
    }
    REQUIRE(history.undoCount() == 0);

    // Build 4 entries, jump backward and forward, validate out-of-range jump
    REQUIRE(nodes.exports.set(mainDt, Value{1.0}));
    REQUIRE(nodes.exports.set(mainDt, Value{2.0}));
    REQUIRE(nodes.exports.set(mainDt, Value{3.0}));
    REQUIRE(nodes.exports.set(mainDt, Value{4.0}));
    REQUIRE(history.undoCount() == 4);

    bool threw = false;
    try {
        history.jump(5);
    } catch (const Lattice::ExceptionBase&) { threw = true; }
    REQUIRE(threw);

    history.jump(1);
    REQUIRE(mainS.dt == 1.0);
    REQUIRE(history.undoCount() == 1 && history.redoCount() == 3);

    history.jump(3);
    REQUIRE(mainS.dt == 3.0);
    REQUIRE(history.undoCount() == 3 && history.redoCount() == 1);

    // Dead node between live entries is skipped during jump without overshoot
    history.jump(4);
    REQUIRE(nodes.exports.set(tempDt, Value{5.0}));
    REQUIRE(nodes.exports.set(mainDt, Value{6.0}));
    nodes.ops.destroyBranch(temp);

    history.jump(3);
    REQUIRE(mainS.dt == 3.0);
    REQUIRE(history.undoCount() == 3);

    // setLimit trims oldest entries and adjusts cursor
    REQUIRE(!history.setLimit(-1));
    REQUIRE(history.setLimit(4));
    REQUIRE(history.undoCount() == 2);
    REQUIRE(history.redoCount() == 2);
    REQUIRE(history.setLimit(2));
    REQUIRE(history.undoCount() == 0);
    REQUIRE(history.redoCount() == 2);
}

TEST(History_TableCellUndoRedoAndObserverSync, ParamsFixture,
     "Изменения ячеек таблицы откатываются, склеиваются и уведомляют сторонних наблюдателей при replay.") {
    auto& nodes = fixture.run_ctx.nodes;
    History::Manager history(makeRuntime(nodes, fixture.root), fixture.root);

    auto branch = fixture.build(nodes.factory.folder(fixture.root, "branch"));
    auto table = branch.emplace<Lattice::BasicTable, Lattice::Table>("kinds");
    table->addColumn<std::string>("name");
    table->addColumn<float>("radius");
    table->addRows(2);
    table->set(0, 0, Lattice::Value{"H"});
    table->set(1, 0, Lattice::Value{1.0});
    const ExportId tableId = table.table("data");

    ExportsView exports{nodes};
    REQUIRE(tableId != InvalidExportId && exports.kind(tableId) == ExportKind::Table);
    const auto setCell = [&](int64_t row, const std::string& col, Lattice::Value val) {
        exports.setTableCell(tableId, static_cast<size_t>(row), col, val);
    };

    std::vector<double> observedAfter;
    const auto obs = nodes.mutations.observe([&](const MutationEvent& ev) {
        if (const auto* cell = std::get_if<TableCellMutation>(&ev)) observedAfter.push_back(cell->after.get<double>());
    });

    {
        auto g1 = nodes.mutations.group("radius", "table", "cell:0:radius");
        setCell(0, "radius", Lattice::Value{1.5});
    }
    {
        auto g2 = nodes.mutations.group("radius", "table", "cell:0:radius");
        setCell(0, "radius", Lattice::Value{2.25});
    }
    REQUIRE(history.undoCount("default") == 1);
    REQUIRE(table->cell(1, 0).get<double>() == 2.25);

    observedAfter.clear();
    REQUIRE(history.undo());
    REQUIRE(table->cell(1, 0).get<double>() == 1.0);
    REQUIRE((observedAfter == std::vector<double>{1.0}));

    REQUIRE(history.redo());
    REQUIRE(table->cell(1, 0).get<double>() == 2.25);
    REQUIRE((observedAfter == std::vector<double>{1.0, 2.25}));

    // Drag back to initial removes no-op coalesced entry.
    {
        auto g3 = nodes.mutations.group("radius", "table", "cell:0:radius");
        setCell(0, "radius", Lattice::Value{1.0});
    }
    REQUIRE(history.undoCount() == 0);
    nodes.mutations.unobserve(obs);
}

TEST(History_StackTableAndBinaryWindow, ParamsFixture,
     "StackTable: колонки, строки, запрет записи и бинарное окно readBinaryWindow со stamp.") {
    auto& nodes = fixture.run_ctx.nodes;
    const auto rt = makeRuntime(nodes, fixture.root);
    History::Manager history(rt, fixture.root);
    const NodeId branch = nodes.factory.folder(fixture.root, "sim");
    Settings s;
    const ExportId dt = fixture.build(branch).param("dt", s.dt);

    auto histNode = fixture.build(nodes.factory.folder(fixture.root, "hist"));
    auto stackBuild = histNode.emplace<History::Stack>("default");
    stackBuild->attach(rt, fixture.root, "default");
    const ExportId entriesId =
        stackBuild.table("entries", &History::Stack::entries)
            .stamp(&History::Stack::stamp)
            .column("id", [](const History::detail::Entry& e) { return static_cast<int64_t>(e.id); })
            .column("state",
                    [](const History::detail::Entry& e) -> std::string_view { return e.undone ? "undone" : "applied"; })
            .column("category", &History::detail::Entry::category)
            .column("target", &History::detail::Entry::target)
            .column("label", &History::detail::Entry::label)
            .column("steps", [](const History::detail::Entry& e) { return static_cast<int64_t>(e.steps.size()); });
    history.setStacks({stackBuild.get()});
    ExportsView exports{nodes};
    Lattice::Table* table = exports.table(entriesId);
    REQUIRE(table != nullptr);
    REQUIRE(table->columns() == 6);
    for (size_t c = 0; c < 6; ++c) {
        REQUIRE(table->columnReadable(c));
        REQUIRE(!table->columnEditable(c));
    }

    // Empty table binary window: 32-byte header (24 + 6 type bytes + 2 pad); empty columns emit 0 bytes
    std::vector<std::byte> bin;
    uint64_t stamp = 0;
    const TableWindow win{.firstRow = 0, .rowCount = 10};
    REQUIRE(table->readBinaryWindow(win, bin, stamp));
    REQUIRE(stamp != 0);
    REQUIRE(bin.size() == 32);
    {
        const auto decoded = decodeBinaryWindow(bin);
        REQUIRE(decoded.totalRows == 0 && decoded.rowCount == 0);
    }

    // Same stamp -> empty out
    REQUIRE(table->readBinaryWindow(win, bin, stamp));
    REQUIRE(bin.empty());

    // Push two entries and verify table cells + readRows + binary window
    REQUIRE(nodes.exports.set(dt, Value{0.2}));
    REQUIRE(nodes.exports.set(dt, Value{0.5}));
    REQUIRE(table->rows() == 2);
    REQUIRE(table->cell(1, 0).get<std::string>() == "applied");
    REQUIRE(table->cell(2, 0).get<std::string>() == "param");
    REQUIRE(table->cell(3, 0).get<std::string>() == "/sim/dt");
    REQUIRE(table->cell(4, 0).get<std::string>() == "dt");
    REQUIRE(table->cell(5, 0).get<int64_t>() == 1);

    // Read-only table refuses set and resize without recording mutations
    bool refusedSet = false;
    try {
        table->set(4, 0, Value{"hack"});
    } catch (const Lattice::ExceptionBase&) { refusedSet = true; }
    bool refusedResize = false;
    try {
        table->resize(0);
    } catch (const Lattice::ExceptionBase&) { refusedResize = true; }
    REQUIRE(refusedSet && refusedResize);
    REQUIRE(table->rows() == 2);

    REQUIRE(table->readBinaryWindow(win, bin, stamp));
    {
        const auto decoded = decodeBinaryWindow(bin);
        REQUIRE(decoded.totalRows == 2 && decoded.rowCount == 2);
        REQUIRE((decoded.states == std::vector<std::string>{"applied", "applied"}));
        REQUIRE((decoded.targets == std::vector<std::string>{"/sim/dt", "/sim/dt"}));
        REQUIRE((decoded.labels == std::vector<std::string>{"dt", "dt"}));
        REQUIRE((decoded.steps == std::vector<int64_t>{1, 1}));
    }

    // Undo updates stamp and flips row 1 state to "undone"
    REQUIRE(history.undo());
    REQUIRE(table->readBinaryWindow(win, bin, stamp));
    {
        const auto decoded = decodeBinaryWindow(bin);
        REQUIRE((decoded.states == std::vector<std::string>{"applied", "undone"}));
    }

    // Clear resets table to 0 rows and updates stamp
    history.clear("default");
    REQUIRE(table->rows() == 0);
    REQUIRE(table->readBinaryWindow(win, bin, stamp));
    REQUIRE(decodeBinaryWindow(bin).totalRows == 0);
}

TEST(History_DynamicPackageStacksAndActions, ParamsFixture,
     "Пакет History создаёт Stack:default, лениво материализует доменные стеки и экспортирует таблицу и действия.") {
    auto& nodes = fixture.run_ctx.nodes;
    const std::filesystem::path pkgDir = std::filesystem::path(LAB_ROOT) / "packages" / "history";
    fixture.packageManager.scanDirectory(pkgDir);
    fixture.packageManager.checkCandidates();
    fixture.packageManager.loadCandidates();

    const NodeId historyNode = nodes.builder.add(fixture.root, fixture.run_ctx.blueprints.resolve("History"));
    REQUIRE(historyNode != InvalidNodeId);

    const auto findChild = [&](std::string_view name) -> NodeId {
        for (const NodeId id : nodes.registry.children(historyNode))
            if (nodes.registry.require(id).name == name) return id;
        return InvalidNodeId;
    };
    const NodeId defaultStackNode = findChild("default");
    REQUIRE(defaultStackNode != InvalidNodeId);

    const NodeId branch = nodes.factory.folder(fixture.root, "branch");
    Settings s;
    const ExportId dt = fixture.build(branch).param("dt", s.dt);
    REQUIRE(nodes.exports.set(dt, Value{0.77}));

    // Lazy domain stack works immediately before maintain, then materializes into a child node on maintain()
    int atomCount = 0;
    ++atomCount;
    nodes.mutations.record(CustomMutation{
        .owner = branch,
        .generation = nodes.registry.generation(branch),
        .category = "atoms",
        .label = "addAtom",
        .undo =
            [&] {
                --atomCount;
                return true;
            },
        .redo =
            [&] {
                ++atomCount;
                return true;
            },
    });
    REQUIRE(findChild("atoms") == InvalidNodeId);

    Lattice::ExportsView view{nodes};
    const auto undoAct = view.resolve(view.role("undo"), fixture.root);
    const auto redoAct = view.resolve(view.role("redo"), fixture.root);
    const auto listAct = view.resolve(view.role("history"), fixture.root);
    REQUIRE(undoAct.invoke && redoAct.invoke && listAct.invoke);

    {
        ActionContext ctx{fixture.root};
        const std::vector<Value> args{Value{"atoms"}};
        undoAct.invoke(undoAct.object, ctx, args);
        REQUIRE(atomCount == 0);
    }

    nodes.ops.maintain();
    const NodeId atomsStackNode = findChild("atoms");
    REQUIRE(atomsStackNode != InvalidNodeId);

    // Direct stack actions and table view on Stack:atoms
    const ExportId atomRedo = nodes.exports.find(atomsStackNode, "redo");
    const ExportId atomJump = nodes.exports.find(atomsStackNode, "jump");
    const ExportId atomEntries = view.find(atomsStackNode, "entries");
    REQUIRE(atomRedo != InvalidExportId && atomJump != InvalidExportId && atomEntries != InvalidExportId &&
            view.kind(atomEntries) == ExportKind::Table);

    {
        ActionContext ctx{atomsStackNode};
        nodes.exports.invoke(atomRedo, ctx, {});
        REQUIRE(atomCount == 1);
    }
    {
        ActionContext ctx{atomsStackNode};
        const std::vector<Value> args{Value{int64_t{0}}};
        nodes.exports.invoke(atomJump, ctx, args);
        REQUIRE(atomCount == 0);
    }
    {
        const auto window = view.readTableRows(atomEntries, {.firstRow = 0, .rowCount = 10});
        REQUIRE(window.rows.size() == 1);
        REQUIRE(window.rows[0].require<Array>()[1].get<std::string>() == "undone");
        REQUIRE(window.rows[0].require<Array>()[2].get<std::string>() == "atoms");
    }

    // Global undo/redo/history default to "default" (re-resolve after maintain added Stack:atoms actions)
    const auto undoDefault = view.resolve(view.role("undo"), fixture.root);
    const auto redoDefault = view.resolve(view.role("redo"), fixture.root);
    const auto listDefault = view.resolve(view.role("history"), fixture.root);
    {
        ActionContext ctx{fixture.root};
        listDefault.invoke(listDefault.object, ctx, {});
        REQUIRE(ctx.output().size() == 1);
    }
    {
        ActionContext ctx{fixture.root};
        undoDefault.invoke(undoDefault.object, ctx, {});
        REQUIRE(s.dt == 0.1);
    }
    {
        ActionContext ctx{fixture.root};
        redoDefault.invoke(redoDefault.object, ctx, {});
        REQUIRE(s.dt == 0.77);
    }
    REQUIRE(nodes.exports.value(nodes.exports.find(historyNode, "undoCount")).get<int64_t>() == 1);
    REQUIRE(nodes.exports.value(nodes.exports.find(historyNode, "stacks")).get<int64_t>() == 2);

    // Removing "default" fails, removing "atoms" retires the node
    const ExportId removeAct = nodes.exports.find(historyNode, "remove");
    bool refusedDefault = false;
    try {
        ActionContext ctx{historyNode};
        const std::vector<Value> args{Value{"default"}};
        nodes.exports.invoke(removeAct, ctx, args);
    } catch (const Lattice::ExceptionBase&) { refusedDefault = true; }
    REQUIRE(refusedDefault);

    {
        ActionContext ctx{historyNode};
        const std::vector<Value> args{Value{"atoms"}};
        nodes.exports.invoke(removeAct, ctx, args);
    }
    nodes.ops.maintain();
    REQUIRE(findChild("atoms") == InvalidNodeId);
    REQUIRE(nodes.exports.value(nodes.exports.find(historyNode, "stacks")).get<int64_t>() == 1);
}

TEST(History_ActiveStackSelection, ParamsFixture,
     "Выбор активного стека selectStack/select направляет undo/redo/counts без записи мутаций.") {
    auto& nodes = fixture.run_ctx.nodes;
    const std::filesystem::path pkgDir = std::filesystem::path(LAB_ROOT) / "packages" / "history";
    fixture.packageManager.scanDirectory(pkgDir);
    fixture.packageManager.checkCandidates();
    fixture.packageManager.loadCandidates();

    const NodeId historyNode = nodes.builder.add(fixture.root, fixture.run_ctx.blueprints.resolve("History"));
    REQUIRE(historyNode != InvalidNodeId);
    auto* manager =
        static_cast<History::Manager*>(nodes.query.resolve(historyNode, nodes.blueprints.find<History::Manager>()));
    REQUIRE(manager != nullptr);
    REQUIRE(manager->activeStack() == "default");

    Settings s;
    double splitRatio = 0.4;
    auto branch = fixture.build(nodes.factory.folder(fixture.root, "ui"));
    const ExportId dt = branch.param("dt", s.dt);
    const ExportId ratio = branch.param("ratio", splitRatio);

    REQUIRE(nodes.exports.set(dt, Value{0.3}));
    {
        auto g = nodes.mutations.group("split", "layout");
        REQUIRE(nodes.exports.set(ratio, Value{0.75}));
    }
    nodes.ops.maintain();

    const ExportId activeExp = nodes.exports.find(historyNode, "active");
    const ExportId undoCountExp = nodes.exports.find(historyNode, "undoCount");
    const ExportId redoCountExp = nodes.exports.find(historyNode, "redoCount");
    const ExportId selectAct = nodes.exports.find(historyNode, "select");
    REQUIRE(activeExp != InvalidExportId && undoCountExp != InvalidExportId && redoCountExp != InvalidExportId &&
            selectAct != InvalidExportId);

    // Selecting an unpopulated domain ("scene") reports 0 counts and does not fall back to "default"
    {
        ActionContext ctx{historyNode};
        const std::vector<Value> args{Value{"scene"}};
        nodes.exports.invoke(selectAct, ctx, args);
    }
    REQUIRE(manager->activeStack() == "scene");
    REQUIRE(nodes.exports.value(activeExp).get<std::string>() == "scene");
    REQUIRE(nodes.exports.value(undoCountExp).get<int64_t>() == 0);
    REQUIRE(nodes.exports.value(redoCountExp).get<int64_t>() == 0);
    REQUIRE(!manager->undo());
    REQUIRE(s.dt == 0.3);

    // Selecting "layout" routes global undo/redo and counts to Stack:layout without recording selection into history
    {
        ActionContext ctx{historyNode};
        const std::vector<Value> args{Value{"layout"}};
        nodes.exports.invoke(selectAct, ctx, args);
    }
    REQUIRE(nodes.exports.value(activeExp).get<std::string>() == "layout");
    REQUIRE(nodes.exports.value(undoCountExp).get<int64_t>() == 1);

    Lattice::ExportsView view{nodes};
    const auto globalUndo = view.resolve(view.role("undo"), fixture.root);
    const auto globalRedo = view.resolve(view.role("redo"), fixture.root);
    {
        ActionContext ctx{fixture.root};
        globalUndo.invoke(globalUndo.object, ctx, {});
    }
    REQUIRE(splitRatio == 0.4);
    REQUIRE(s.dt == 0.3);
    REQUIRE(nodes.exports.value(undoCountExp).get<int64_t>() == 0);
    REQUIRE(nodes.exports.value(redoCountExp).get<int64_t>() == 1);

    {
        ActionContext ctx{fixture.root};
        globalRedo.invoke(globalRedo.object, ctx, {});
    }
    REQUIRE(splitRatio == 0.75);

    // Removing the active stack resets active back to "default"
    manager->removeStack("layout");
    REQUIRE(manager->activeStack() == "default");
    REQUIRE(nodes.exports.value(activeExp).get<std::string>() == "default");
    REQUIRE(nodes.exports.value(undoCountExp).get<int64_t>() == 1);
}
