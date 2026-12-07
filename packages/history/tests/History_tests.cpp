#include <lattice-test/Tests.hpp>

#include <filesystem>
#include <string>
#include <vector>

#include <Lattice/Composition.hpp>
#include <Lattice/kernel/BasicTable.hpp>
#include <Lattice/kernel/Context.hpp>
#include <Lattice/kernel/DLLoader.hpp>
#include <Lattice/kernel/PackageManager.hpp>
#include <history/History.hpp>

using namespace Lattice;

namespace {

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

    ::NodeBuild build(NodeId id) {
        run_ctx.nodes.registry.require(id);
        return ::NodeBuild{id, run_ctx.nodes};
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

} // namespace

TEST(History_ParamsLinksRangesAndDeepCopy, ParamsFixture,
     "Отмена и повтор параметров, ссылок, диапазонов и глубокая изоляция вложенных значений.") {
    auto& nodes = fixture.run_ctx.nodes;
    History::Manager history(nodes, fixture.root);
    Settings settings;
    auto node = fixture.build(fixture.root);
    const ExportId dt = node.param("dt", settings.dt).range(0.01, 1.0);
    const ExportId bg = node.param("bg", settings.bg);
    const ExportId scene = node.param("scene", settings.scene);
    const ExportId items = node.param("items", settings.items);

    std::vector<std::pair<ExportId, ParamChange>> observed;
    const auto token =
        nodes.exports.observeParameters([&](ExportId id, ParamChange change) { observed.emplace_back(id, change); });

    ExportsView view{nodes};
    REQUIRE(nodes.exports.set(dt, Value{0.5}));
    REQUIRE(view.set(nodes.exports.resolve(scene), Value{"&bg"}));
    REQUIRE(settings.scene == "#111111");
    REQUIRE(view.setRange(dt, ParamRange{Value{0.05}, Value{2.0}}, Value{1.5}));
    REQUIRE(nodes.exports.set(items, Value{Array{Value{"x"}, Value{"y"}}}));

    // Deep-copy isolation: mutating C++ vector after set must not corrupt stored snapshot
    settings.items.push_back(Value{"mutated"});

    REQUIRE(history.undoCount() == 4);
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

    nodes.exports.unobserveParameters(token);
}

TEST(History_ChoicesFocusSlotAndPathFallback, ParamsFixture,
     "Focus, переключение слота и восстановление параметра по пути после пересборки слота.") {
    auto& nodes = fixture.run_ctx.nodes;
    nodes.blueprints.addImplementation(implementation<Renderer, composeHardware>("Hardware"));
    nodes.blueprints.addImplementation(implementation<Renderer, composeSoftware>("Software"));

    History::Manager history(nodes, fixture.root);
    auto node = fixture.build(fixture.root);
    auto cpu = node.emplaceShared<Device>("cpu", "cpu");
    auto gpu = node.emplaceShared<Device>("gpu", "gpu");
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

TEST(History_TreeMoveUndoRedo, ParamsFixture, "Отмена и повтор переноса и перестановки узлов через Builder::move.") {
    auto& nodes = fixture.run_ctx.nodes;
    History::Manager history(nodes, fixture.root);
    const NodeId g1 = nodes.factory.folder(fixture.root, "g1");
    const NodeId g2 = nodes.factory.folder(fixture.root, "g2");
    const NodeId a = nodes.factory.folder(g1, "a");
    const NodeId b = nodes.factory.folder(g1, "b");
    const NodeId c = nodes.factory.folder(g1, "c");

    nodes.builder.move(a, g1, InvalidNodeId); // b, c, a
    nodes.builder.move(c, g2, InvalidNodeId); // g1: b, a; g2: c

    REQUIRE(history.undo({.category = "tree"}));
    REQUIRE(nodes.registry.require(c).parent == g1);
    auto g1Kids = nodes.registry.children(g1);
    REQUIRE(g1Kids.size() == 3 && g1Kids[0] == b && g1Kids[1] == c && g1Kids[2] == a);

    REQUIRE(history.undo({.category = "tree"}));
    g1Kids = nodes.registry.children(g1);
    REQUIRE(g1Kids.size() == 3 && g1Kids[0] == a && g1Kids[1] == b && g1Kids[2] == c);

    REQUIRE(history.redo({.category = "tree"}));
    REQUIRE(history.redo({.category = "tree"}));
    REQUIRE(nodes.registry.require(c).parent == g2);
}

TEST(History_CategoriesSubtreeFilterAndCustomAtoms, ParamsFixture,
     "Единая история разделяет категории и поддеревья по NodeId, сохраняя чужие redo.") {
    auto& nodes = fixture.run_ctx.nodes;
    History::Manager history(nodes, fixture.root);

    const NodeId simA = nodes.factory.folder(fixture.root, "simA");
    const NodeId simB = nodes.factory.folder(fixture.root, "simB");
    Settings sA, sB;
    auto bA = fixture.build(simA);
    auto bB = fixture.build(simB);
    const ExportId dtA = bA.param("dt", sA.dt);
    const ExportId dtB = bB.param("dt", sB.dt);

    std::vector<std::string> atoms;
    const auto addAtom = [&](NodeId owner, std::string atom) {
        atoms.push_back(atom);
        nodes.mutations.record(CustomMutation{
            .owner = owner,
            .generation = nodes.registry.generation(owner),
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

    REQUIRE(nodes.exports.set(dtA, Value{0.2}));
    addAtom(simA, "H1");
    REQUIRE(nodes.exports.set(dtB, Value{0.8}));
    addAtom(simA, "O1");
    REQUIRE(nodes.exports.set(dtA, Value{0.3}));

    // Undo only "atoms"
    REQUIRE(history.undo(History::Filter{.category = "atoms"}));
    REQUIRE((atoms == std::vector<std::string>{"H1"}));
    REQUIRE(sA.dt == 0.3 && sB.dt == 0.8);

    // Undo only subtree simB (strictly by NodeId)
    REQUIRE(history.undo(History::Filter{.subtree = simB}));
    REQUIRE(sB.dt == 0.1);
    REQUIRE(sA.dt == 0.3);

    // Editing a param prunes undone "param" / overlapping redo, NOT undone "atoms"!
    REQUIRE(history.undo(History::Filter{.subtree = simA, .category = "param"}));
    REQUIRE(sA.dt == 0.2);
    REQUIRE(history.redoCount(History::Filter{.category = "atoms"}) == 1);
    REQUIRE(history.undoCount(History::Filter{.category = "atoms"}) == 1);

    REQUIRE(nodes.exports.set(dtA, Value{0.4}));
    REQUIRE(history.redoCount(History::Filter{.category = "param"}) == 0);
    REQUIRE(history.redoCount(History::Filter{.category = "atoms"}) == 1);

    // LIFO redo of atoms
    REQUIRE(history.redo(History::Filter{.category = "atoms"}));
    REQUIRE((atoms == std::vector<std::string>{"H1", "O1"}));
}

TEST(History_GroupsCoalesceCancelSuppressAndInvalidSkip, ParamsFixture,
     "Группы склеиваются, откат cancel восстанавливает до группы, мёртвые узлы пропускаются.") {
    auto& nodes = fixture.run_ctx.nodes;
    History::Manager history(nodes, fixture.root);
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

    // Coalescing inside group + nested cancel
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
    REQUIRE(history.undoCount() == 1);

    // Edit temp node, then destroy temp node -> undo skips dead entry and undoes mainDt!
    REQUIRE(nodes.exports.set(tempDt, Value{5.0}));
    REQUIRE(history.undoCount() == 2);
    nodes.ops.destroyBranch(temp);

    std::string report;
    REQUIRE(history.undo({}, &report));
    REQUIRE(report == "drag");
    REQUIRE(mainS.dt == 0.9);
    REQUIRE(history.undoCount() == 0);
}

TEST(History_DynamicPackageAndGlobalActions, ParamsFixture,
     "Пакет History загружается PackageManager и экспортирует undo/redo/history с фильтром.") {
    auto& nodes = fixture.run_ctx.nodes;
    const std::filesystem::path pkgDir = std::filesystem::path(LAB_ROOT) / "packages" / "history";
    fixture.packageManager.scanDirectory(pkgDir);
    fixture.packageManager.checkCandidates();
    fixture.packageManager.loadCandidates();

    const NodeId historyNode = nodes.builder.add(fixture.root, fixture.run_ctx.blueprints.resolve("History"));
    REQUIRE(historyNode != InvalidNodeId);

    const NodeId branch = nodes.factory.folder(fixture.root, "branch");
    Settings s;
    const ExportId dt = fixture.build(branch).param("dt", s.dt);

    REQUIRE(nodes.exports.set(dt, Value{0.77}));

    ExportsView view{nodes};
    const auto undoAct = view.resolve(view.role("undo"), fixture.root);
    const auto redoAct = view.resolve(view.role("redo"), fixture.root);
    const auto listAct = view.resolve(view.role("history"), fixture.root);
    REQUIRE(undoAct.invoke && redoAct.invoke && listAct.invoke);

    ActionContext ctx{fixture.root};
    const std::vector<Value> filterArgs{Value{std::string{}}, Value{static_cast<int64_t>(branch)}};
    listAct.invoke(listAct.object, ctx, filterArgs);
    REQUIRE(ctx.output().size() == 1);

    ActionContext undoCtx{fixture.root};
    undoAct.invoke(undoAct.object, undoCtx, filterArgs);
    REQUIRE(s.dt == 0.1);

    ActionContext redoCtx{fixture.root};
    const std::vector<Value> hashFilter{Value{std::format("#{}", branch)}};
    redoAct.invoke(redoAct.object, redoCtx, hashFilter);
    REQUIRE(s.dt == 0.77);

    const ExportId undoCountId = nodes.exports.find(historyNode, "undoCount");
    REQUIRE(nodes.exports.value(undoCountId).get<int64_t>() == 1);
}

TEST(History_CrossGroupCoalesceAndLimitValidation, ParamsFixture,
     "Склейка жестов по coalesceKey объединяет последовательные записи и удаляет пустой откат к началу.") {
    auto& nodes = fixture.run_ctx.nodes;
    History::Manager history(nodes, fixture.root);
    Settings s;
    auto node = fixture.build(fixture.root);
    const ExportId dt = node.param("dt", s.dt);

    // Unrelated undone entry in "atoms" sits at the tail of entries_.
    int atomCount = 0;
    ++atomCount;
    nodes.mutations.record(CustomMutation{
        .owner = fixture.root,
        .generation = nodes.registry.generation(fixture.root),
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
    REQUIRE(history.undo({.category = "atoms"}));
    REQUIRE(atomCount == 0);

    // Drag gesture: multiple separate groups sharing one coalesceKey merge into one entry.
    {
        auto g1 = nodes.mutations.group("dt", "param", "gesture:1");
        REQUIRE(nodes.exports.set(dt, Value{0.25}));
    }
    {
        auto g2 = nodes.mutations.group("dt", "param", "gesture:1");
        REQUIRE(nodes.exports.set(dt, Value{0.5}));
    }
    REQUIRE(history.undoCount() == 1);

    // Dragging back to initial value removes the no-op entry completely.
    {
        auto g3 = nodes.mutations.group("dt", "param", "gesture:1");
        REQUIRE(nodes.exports.set(dt, Value{0.1}));
    }
    REQUIRE(history.undoCount() == 0);

    // Non-empty coalesced drag + setLimit validation/trimming
    REQUIRE(nodes.exports.set(dt, Value{0.2}));
    REQUIRE(nodes.exports.set(dt, Value{0.3}));
    REQUIRE(nodes.exports.set(dt, Value{0.4}));
    REQUIRE(history.undoCount() == 3);
    REQUIRE(!history.setLimit(-1));
    REQUIRE(history.setLimit(2));
    REQUIRE(history.undoCount() == 2);
}

TEST(History_TableCellUndoRedoAndCoalesce, ParamsFixture,
     "Изменения ячеек таблицы откатываются и повторяются с категорией table, склейкой и фильтром поддерева.") {
    auto& nodes = fixture.run_ctx.nodes;
    History::Manager history(nodes, fixture.root);

    auto branch = fixture.build(nodes.factory.folder(fixture.root, "branch"));
    auto table = branch.emplace<Lattice::BasicTable, Lattice::Table>("kinds");
    table->addColumn<std::string>("name");
    table->addColumn<float>("radius");
    table->addRows(2);
    table->set(0, 0, Lattice::Value{"H"});
    table->set(1, 0, Lattice::Value{1.0});
    Lattice::exportTable(table);

    const auto setAction = nodes.exports.find(table.id(), "set");
    REQUIRE(setAction != Lattice::InvalidExportId);
    const auto setCell = [&](int64_t row, const std::string& col, Lattice::Value val) {
        Lattice::ActionContext ctx{table.id()};
        const std::vector<Lattice::Value> args{Lattice::Value{row}, Lattice::Value{col}, std::move(val)};
        nodes.exports.invoke(setAction, ctx, args);
    };

    {
        auto g1 = nodes.mutations.group("radius", "table", "cell:0:radius");
        setCell(0, "radius", Lattice::Value{1.5});
    }
    {
        auto g2 = nodes.mutations.group("radius", "table", "cell:0:radius");
        setCell(0, "radius", Lattice::Value{2.25});
    }
    REQUIRE(history.undoCount({.subtree = branch.id(), .category = "table"}) == 1);
    REQUIRE(table->cell(1, 0).get<double>() == 2.25);

    REQUIRE(history.undo({.subtree = branch.id(), .category = "table"}));
    REQUIRE(table->cell(1, 0).get<double>() == 1.0);
    REQUIRE(history.redo({.subtree = branch.id(), .category = "table"}));
    REQUIRE(table->cell(1, 0).get<double>() == 2.25);

    // Drag back to initial removes no-op coalesced entry.
    {
        auto g3 = nodes.mutations.group("radius", "table", "cell:0:radius");
        setCell(0, "radius", Lattice::Value{1.0});
    }
    REQUIRE(history.undoCount() == 0);
}
