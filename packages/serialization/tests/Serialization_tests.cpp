#include <lattice-test/Tests.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <iostream>
#include <iterator>
#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <Lattice/kernel/FileExports.hpp>
#include <Lattice/kernel/ObjectBlueprint.hpp>
#include <Lattice/kernel/PackageManager.hpp>
#include <lattice-tools/BasicTable.hpp>
#include <lattice-tools/FileSet.hpp>
#include <lattice-tools/FileVariants.hpp>
#include <serialization/Autosave.hpp>
#include <serialization/Serializer.hpp>
#include <stdio/IOSubsystem.hpp>
#include <stdio/YamlParser.hpp>
#include <lattice-tools/Color.hpp>
#include <type_traits>

using namespace Lattice;
namespace {
int constructions = 0;
struct Settings {
    Settings() { ++constructions; }
    double dt = 0.25;
    int iterations = 3;
    int untouched = 99;
    bool enabled = true;
    std::string label = "initial";
    glm::vec3 color{0};
    Array weights;
    Object metadata;
    void step() {}
};

void composeRun(NodeBuild root) {
    auto settings = root.emplace<Settings>("settings");
    settings.param("dt", &Settings::dt).range(0.0, 10.0);
    settings.param("iterations", &Settings::iterations);
    settings.param("untouched", &Settings::untouched);
    settings.param("enabled", &Settings::enabled);
    settings.param("label", &Settings::label);
    settings.param("color", &Settings::color);
    settings.param("weights", &Settings::weights);
    settings.param("metadata", &Settings::metadata);
    settings.action("step", &Settings::step);
}
struct Backend {
    virtual ~Backend() = default;
    virtual int kind() const = 0;
};

struct SlowBackend final : Backend {
    int kind() const override { return 1; }
};

struct FastBackend final : Backend {
    int speed = 1;
    int kind() const override { return 2; }
};

auto composeSlow(NodeBuild& slot) { return slot.construct<SlowBackend, Backend>(); }
auto composeFast(NodeBuild& slot) {
    auto backend = slot.construct<FastBackend, Backend>();
    backend.param("speed", &FastBackend::speed);
    return backend;
}
void composeSlotRun(NodeBuild root) { root.addSlot<Backend>("backend"); }
struct BackendUser { Backend* backend = nullptr; };

void composePendingRun(NodeBuild root) {
    root.addSlot<Backend>("backend");
    root.emplace<BackendUser>("user");
}
void configurePendingRun(NodeConfigure root) {
    if (auto* user = root.find<BackendUser>("user")) user->backend = root.find<Backend>("backend");
}
template<class F>
void rejects(F&& action) {
    bool failed = false;
    try {
        action();
    } catch (const std::exception&) { failed = true; }
    REQUIRE((failed), "Expected an error");
}
Object branch(Object params, bool blueprint = true) {
    Object run{{"run", Object{{"settings", std::move(params)}}}};
    return blueprint ? Object{{"TestRun", std::move(run)}} : run;
}
Document configuration(Object params, bool blueprint = true) {
    return Document{
        Object{{"Lattice", branch(std::move(params), blueprint)}, {"Unrelated", Object{{"keep", "preserved"}}}}};
}
Document tree(Object children) { return Document{Object{{"Lattice", std::move(children)}}}; }
Object& params(Document& document) {
    auto& root = *std::get<ObjectPtr>(*document.get("Lattice"));
    auto& run = *std::get<ObjectPtr>(std::get<ObjectPtr>(root.at("TestRun"))->at("run"));
    return *std::get<ObjectPtr>(run.at("settings"));
}

struct SerializerFixture {
    DLLoader libraries; // Unload only after destroying nodes and their blueprints.
    Context runtime;
    PackageManager packages{runtime.blueprints, libraries};
    NodeId root = InvalidNodeId;
    NodeId serializer = InvalidNodeId;
    NodeId ioBranch = InvalidNodeId;
    NodeId serBranch = InvalidNodeId;
    DocumentIO* io = nullptr;
    std::filesystem::path directory;
    explicit SerializerFixture(const std::filesystem::path& project, bool attachPackages = false) {
        packages.scanDirectory(project / "packages/stdio");
        packages.scanDirectory(project / "packages/serialization");
        packages.checkCandidates();
        REQUIRE((packages.loadCandidates() == 2), "Failed to load the real StdIo and Serialization packages");
        if (attachPackages) runtime.nodes.packages = &packages;
        runtime.blueprints.addComposition("TestRun", composeRun);
        root = runtime.nodes.factory.folder(InvalidNodeId, "root");
        ioBranch = runtime.nodes.builder.add(root, runtime.blueprints.resolve("StdIo"), "io-package");
        io = NodeBuild{root, runtime.nodes}.focus<DocumentIO>().get();
        REQUIRE((io != nullptr), "StdIo did not publish its service");
        serBranch = runtime.nodes.builder.add(root, runtime.blueprints.resolve("Serialization"), "serialization");
        serializer = findSerializer(serBranch);
        directory =
            std::filesystem::temp_directory_path() /
            ("latticelab-serialization-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directory(directory);
    }
    ~SerializerFixture() {
        runtime.nodes.ops.destroyBranch(root);
        std::error_code ignored;
        std::filesystem::remove_all(directory, ignored);
    }
    NodeId findSerializer(NodeId branch) {
        const auto id =
            runtime.nodes.registry.find("config", branch, runtime.blueprints.id<Serialization::Serializer>());
        REQUIRE((id != InvalidNodeId), "Serialization did not compose its serializer");
        return id;
    }
    // Startup and users call load/save on the Serialization branch root.
    void action(std::string_view name, std::optional<std::string> file = {}) {
        auto& nodes = runtime.nodes;
        const auto id = nodes.exports.find(serBranch, name);
        REQUIRE((id != InvalidExportId), "Package action is missing");
        ActionContext context{serBranch};
        if (file) {
            const Value value{*file};
            nodes.exports.invoke(id, context, std::span<const Value>{&value, 1});
        } else
            nodes.exports.invoke(id, context);
    }
    std::filesystem::path write(const Document& document, std::string_view name = "config.yaml") {
        const auto path = directory / name;
        io->write(path, document);
        return path;
    }
    void load(const Document& document) { action("load", write(document).string()); }
    const std::vector<std::string>& warnings() {
        return static_cast<Serialization::Serializer*>(runtime.nodes.registry.require(serializer).object.ptr)
            ->warnings();
    }
    Ref<Settings> settings() {
        const auto run = runtime.nodes.registry.find("run", root, runtime.blueprints.resolve("TestRun"));
        REQUIRE((run != InvalidNodeId), "Run branch was not created");
        return NodeBuild{run, runtime.nodes}.require<Settings>("settings");
    }
};

TEST(Serialization_restoresLinksToLaterInstances, Lattice::Fixture) {
    SerializerFixture f(LAB_ROOT);
    f.load(tree(Object{{"TestRun", Array{
                                       Object{{"run", Object{{"settings", Object{{"dt", "&/source/settings/dt"}}}}}},
                                       Object{{"source", Object{{"settings", Object{{"dt", 0.75}}}}}},
                                   }}}));
    auto& nodes = f.runtime.nodes;
    const auto id = nodes.exports.find(f.settings().id(), "dt");
    REQUIRE(nodes.exports.link(id));
    CHECK(nodes.exports.value<double>(id) == 0.75);
    CHECK(f.warnings().empty());
}

TEST(Serialization_roundTrip, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT; // the application root with the built packages
    SerializerFixture f(project);
    const auto before = constructions;
    auto document = configuration(Object{{"dt", 0.125},
                                         {"iterations", int64_t(7)},
                                         {"label", "quoted \"text\"\nnext line"},
                                         {"color", Array{int64_t(1), 0.5, int64_t(0)}},
                                         {"weights", Array{int64_t(1), 2.5}},
                                         {"metadata", Object{{"tags", Array{"a", "b"}}}}});
    f.load(document);
    auto settings = f.settings();
    REQUIRE((constructions == before + 1 && settings->dt == 0.125 && settings->iterations == 7),
            "Missing branch was not built");
    REQUIRE((settings->color == glm::vec3(1, .5, 0)), "Vector parameter was not restored");
    REQUIRE((settings->untouched == 99), "Unlisted parameter was changed");
    f.action("load");
    REQUIRE((constructions == before + 1), "Reload duplicated an existing branch");
    REQUIRE((f.runtime.nodes.exports.set(f.runtime.nodes.exports.find(settings.id(), "dt"), Value{0.5}).ok()),
            "dt write");
    settings->untouched = 123;
    REQUIRE((f.runtime.nodes.exports.set(f.runtime.nodes.exports.find(settings.id(), "label"), Value{"saved"}).ok()),
            "label write");
    f.action("save");
    auto saved = f.io->read(f.directory / "config.yaml");
    REQUIRE((params(saved).at("dt").get<double>() == 0.5), "Current parameter was not saved");
    REQUIRE((!params(saved).contains("untouched")), "Unlisted parameter leaked into config");
    REQUIRE((saved.get("Unrelated")->require<Object>().at("keep").get<std::string>() == "preserved"),
            "Unrelated section was lost");
    SerializerFixture second(project);
    second.action("load", (f.directory / "config.yaml").string());
    REQUIRE((second.settings()->dt == 0.5 && second.settings()->label == "saved"), "Saved file did not restore");
}

TEST(Serialization_explicitLayer, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT; // the application root with the built packages
    SerializerFixture f(project);
    f.load(tree({}));
    auto& nodes = f.runtime.nodes;
    nodes.builder.add(f.root, nodes.blueprints.resolve("TestRun"), "run");
    auto settings = f.settings();
    const auto dt = nodes.exports.find(settings.id(), "dt");
    const auto untouched = nodes.exports.find(settings.id(), "untouched");
    const auto metadata = nodes.exports.find(settings.id(), "metadata");
    nodes.exports.set(dt, Value{.25});
    nodes.exports.set(untouched, Value{int64_t(42)});
    nodes.exports.set(metadata, Value{Object{{"nested", Array{"user"}}}});
    settings->untouched = 456;
    auto& nested = *std::get<ArrayPtr>(settings->metadata.at("nested"));
    *std::get<StringPtr>(nested.front()) = "internal";
    REQUIRE((!nodes.exports.set(dt, Value{"wrong type"})), "A value of another type is refused");
    f.action("save");
    auto saved = f.io->read(f.directory / "config.yaml");
    auto& values = params(saved);
    REQUIRE((values.size() == 3 && values.at("dt").get<double>() == .25),
            "Explicit defaults or newly assigned params missing");
    REQUIRE((values.at("untouched").get<int64_t>() == 42), "Direct field mutation leaked into the layer");
    REQUIRE(
        (values.at("metadata").require<Object>().at("nested").require<Array>().front().get<std::string>() == "user"),
        "Nested layer values alias mutable object state");
    rejects([&] { f.action("save", (f.directory / "unsupported.tsv").string()); });
    SerializerFixture second(project);
    second.action("load", (f.directory / "config.yaml").string());
    REQUIRE((second.settings()->untouched == 42), "Newly discovered branch did not round-trip");
    nodes.exports.reset(untouched);
    nodes.exports.reset(metadata);
    f.action("save");
    saved = f.io->read(f.directory / "config.yaml");
    REQUIRE((params(saved).size() == 1 && settings->untouched == 456), "Reset must remove only the override");
    nodes.exports.reset(dt);
    f.action("save");
    REQUIRE((f.io->read(f.directory / "config.yaml").get("Lattice")->require<Object>().empty()),
            "Empty runtime layer was not pruned");
    nodes.ops.retireBranch(nodes.registry.require(settings.id()).parent);
    nodes.ops.maintain();
    nodes.builder.add(f.root, nodes.blueprints.resolve("TestRun"), "run");
    f.action("save");
    REQUIRE((f.io->read(f.directory / "config.yaml").get("Lattice")->require<Object>().empty()),
            "Reused node inherited old overrides");
}

TEST(Serialization_links, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT;
    SerializerFixture f(project);
    f.load(tree({}));
    auto& nodes = f.runtime.nodes;
    nodes.builder.add(f.root, nodes.blueprints.resolve("TestRun"), "run");
    auto settings = f.settings();
    const auto iterations = nodes.exports.find(settings.id(), "iterations");
    const auto untouched = nodes.exports.find(settings.id(), "untouched");
    ExportsView view{nodes};
    REQUIRE((view.set(nodes.exports.resolve(untouched), Value{"&iterations"})), "A link is refused");
    REQUIRE((nodes.exports.set(iterations, Value{int64_t(7)})), "The target is not writable");
    REQUIRE((settings->untouched == 7), "The value did not come by the link");
    f.action("save");
    auto saved = f.io->read(f.directory / "config.yaml");
    const auto& values = params(saved);
    REQUIRE((values.at("untouched").get<std::string>() == "&iterations"), "The layer keeps the value, not the link");
    REQUIRE((values.at("iterations").get<int64_t>() == 7), "The target's own value is lost");

    SerializerFixture second(project);
    second.action("load", (f.directory / "config.yaml").string());
    const auto again = second.settings();
    const auto* link =
        ExportsView{second.runtime.nodes}.link(second.runtime.nodes.exports.find(again.id(), "untouched"));
    REQUIRE((link && link->name == "iterations" && again->untouched == 7), "The link did not come back from the file");
}

TEST(Serialization_restoresLinkInsideSameNamedChild, Lattice::Fixture) {
    const auto declare = [](SerializerFixture& fixture) {
        auto& nodes = fixture.runtime.nodes;
        const auto instance = nodes.builder.add(fixture.root, nodes.blueprints.resolve("TestRun"), "settings");
        return NodeBuild{instance, nodes}.require<Settings>("settings");
    };
    SerializerFixture original(LAB_ROOT);
    const auto settings = declare(original);
    original.load(tree({}));
    auto& nodes = original.runtime.nodes;
    const auto source = nodes.exports.find(settings.id(), "iterations");
    const auto alias = nodes.exports.find(settings.id(), "untouched");
    REQUIRE(ExportsView{nodes}.set(nodes.exports.resolve(alias), Value{"&iterations"}));
    REQUIRE(nodes.exports.set(source, Value{int64_t(7)}));
    original.action("save");

    SerializerFixture restored(LAB_ROOT);
    const auto recovered = declare(restored);
    restored.action("load", (original.directory / "config.yaml").string());
    auto& loaded = restored.runtime.nodes.exports;
    const auto* link = loaded.link(loaded.find(recovered.id(), "untouched"));
    REQUIRE(link && link->target == loaded.find(recovered.id(), "iterations"));
    CHECK(recovered->untouched == 7);
    CHECK(restored.warnings().empty());
}

TEST(Serialization_unnamedBranches, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT; // the application root with the built packages
    SerializerFixture f(project);
    auto& nodes = f.runtime.nodes;
    nodes.blueprints.addComposition("OtherRun", composeRun);
    for (const auto* type : {"TestRun", "OtherRun"}) {
        const auto branch = nodes.builder.add(f.root, nodes.blueprints.resolve(type), "");
        const auto settings = NodeBuild{branch, nodes}.require<Settings>("settings");
        nodes.exports.set(nodes.exports.find(settings.id(), "iterations"), Value{int64_t(17)});
    }
    const auto file = f.directory / "unnamed.toml";
    f.action("save", file.string());
    auto saved = f.io->read(file);
    REQUIRE((saved.get("Lattice")->require<Object>().size() == 2), "Unnamed branches were merged");
    SerializerFixture second(project);
    second.runtime.blueprints.addComposition("OtherRun", composeRun);
    second.runtime.blueprints.addComposition("Namespace::TestRun", composeRun);
    second.action("load", file.string());
    for (const auto* type : {"TestRun", "OtherRun"}) {
        const auto branch = second.runtime.nodes.registry.find("", second.root, second.runtime.blueprints.find(type));
        const auto settings = NodeBuild{branch, second.runtime.nodes}.require<Settings>("settings");
        REQUIRE((settings->iterations == 17), "Typed unnamed branch failed to restore");
    }
}

TEST(Serialization_compactNamesAndAmbiguity, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT; // the application root with the built packages
    SerializerFixture f(project);
    f.load(configuration({}));
    auto& nodes = f.runtime.nodes;
    const auto first = f.settings();
    const auto run = nodes.registry.require(first.id()).parent;
    struct OtherSettings { double dt = .1; };
    auto other = NodeBuild{run, nodes}.emplace<OtherSettings>("settings");
    other.param("dt", &OtherSettings::dt);
    const auto run_ = [](Object config) { return tree(Object{{"TestRun", Object{{"run", std::move(config)}}}}); };
    rejects([&] { f.load(run_(Object{{"settings", Object{{"dt", .5}}}})); });
    const auto firstType = nodes.blueprints.require(nodes.registry.require(first.id()).bp).name;
    const auto otherType = nodes.blueprints.require(nodes.registry.require(other.id()).bp).name;
    f.load(run_(Object{{firstType, Object{{"settings", Object{{"dt", .5}}}}},
                       {otherType, Object{{"settings", Object{{"dt", .75}}}}}}));
    REQUIRE((first->dt == .5 && other->dt == .75), "Type.name keys did not resolve ambiguous siblings");
    f.action("save");
    auto saved = f.io->read(f.directory / "config.yaml");
    const auto& runConfig =
        saved.get("Lattice")->require<Object>().at("TestRun").require<Object>().at("run").require<Object>();
    const auto typed = [&](const std::string& type) {
        for (const auto& [key, value] : runConfig)
            if ((key == type || type.ends_with("::" + key)) && value.is<Object>() &&
                value.require<Object>().contains("settings"))
                return true;
        return false;
    };
    REQUIRE((typed(firstType) && typed(otherType) && !runConfig.contains("settings")),
            "Ambiguous siblings lost type qualification on save");

    // A parameter and a child may have the same name. Parameter identity wins
    // for plain keys; the child remains accessible through Type.name.
    auto build = NodeBuild{run, nodes};
    build.param("settings", first->untouched);
    f.load(run_(Object{{"settings", int64_t(123)}, {firstType, Object{{"settings", Object{{"dt", .625}}}}}}));
    REQUIRE((first->untouched == 123 && first->dt == .625), "Child/parameter collision was not resolved by Type.name");
    f.action("save");
    saved = f.io->read(f.directory / "config.yaml");
    REQUIRE((saved.get("Lattice")
                 ->require<Object>()
                 .at("TestRun")
                 .require<Object>()
                 .at("run")
                 .require<Object>()
                 .at("settings")
                 .get<int64_t>() == 123),
            "Parent parameter lost to a same-named child");
}

TEST(Serialization_existingAndTypes, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT; // the application root with the built packages
    SerializerFixture f(project);
    f.load(configuration(Object{{"dt", 1.0}}));
    f.load(configuration(Object{{"dt", int64_t(2)}, {"iterations", 8.0}}, false));
    REQUIRE((f.settings()->dt == 2 && f.settings()->iterations == 8), "Numeric conversion failed");
    // Values that do not fit and keys that name nothing are skipped with a warning.
    for (const auto& skipped :
         {Object{{"dt", "wrong"}}, Object{{"dt", 50.0}}, Object{{"enabled", int64_t(1)}}, Object{{"iterations", 1.25}},
          Object{{"color", Array{1.0, 2.0}}}, Object{{"missing", 1.0}}, Object{{"missing", Object{}}}}) {
        f.load(configuration(skipped, false));
        REQUIRE((f.warnings().size() == 1), "A skipped key is reported once");
    }
    REQUIRE((f.settings()->dt == 2 && f.settings()->iterations == 8 && f.settings()->enabled),
            "Skipped values were applied");
    f.load(configuration(Object{{"dt", 3.0}, {"missing", 1.0}}, false));
    REQUIRE((f.settings()->dt == 3 && f.warnings().size() == 1), "Valid values load next to skipped ones");
    f.load(configuration(Object{{"step", int64_t(1)}}));
    REQUIRE((f.warnings().size() == 1), "An action is not a parameter: skipped");
}

TEST(Serialization_treeErrors, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT; // the application root with the built packages
    SerializerFixture f(project);
    f.load(configuration({}, false));
    REQUIRE((f.warnings().size() == 1), "A plain key for a missing branch is skipped: it cannot be built");
    f.load(tree(Object{{"Missing", Object{{"x", Object{}}}}}));
    REQUIRE((f.warnings().size() == 1), "An unknown type is a warning");
    f.load(configuration({}));
    f.load(tree(
        Object{{f.runtime.blueprints.require(f.runtime.blueprints.id<Settings>()).name, Object{{"other", Object{}}}}}));
    REQUIRE((f.warnings().size() == 1), "A type without a composition cannot be built: a warning");
    f.load(Document{Object{{"Lattice", Object{{"typo", true}}}}});
    REQUIRE((f.warnings().size() == 1), "An unknown top-level key is a warning");
    const auto run = f.runtime.nodes.registry.find("run", f.root, f.runtime.blueprints.resolve("TestRun"));
    f.runtime.nodes.ops.retireBranch(run);
    f.load(configuration(Object{{"dt", .5}}));
    REQUIRE((f.warnings().size() == 1), "A retiring branch is not configured; its rebuild waits for maintain");
    f.runtime.nodes.ops.maintain();
    f.load(configuration(Object{{"dt", .75}}));
    REQUIRE((f.settings()->dt == .75), "Missing branch was not restored after retirement");
}

TEST(Serialization_saveErrorsAndSaveAs, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT; // the application root with the built packages
    SerializerFixture f(project);
    f.action("save", (f.directory / "empty.yaml").string());
    REQUIRE((f.io->read(f.directory / "empty.yaml").get("Lattice")->require<Object>().empty()),
            "Empty layer before load");
    f.load(configuration(Object{{"dt", .125}}));
    f.runtime.nodes.exports.set(f.runtime.nodes.exports.find(f.settings().id(), "dt"), Value{.5});
    const auto output = f.directory / "copy.yaml";
    f.action("save", output.string());
    auto original = f.io->read(f.directory / "config.yaml");
    REQUIRE((params(original).at("dt").get<double>() == .125), "Save-as changed its source");
    const auto run = f.runtime.nodes.registry.find("run", f.root, f.runtime.blueprints.resolve("TestRun"));
    f.runtime.nodes.ops.retireBranch(run);
    f.runtime.nodes.ops.maintain();
    f.action("save");
    auto retained = f.io->read(output);
    REQUIRE((retained.get("Lattice")->require<Object>().empty()), "Retired branch leaked into user layer");
}

TEST(Serialization_userDirectory, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT; // the application root with the built packages
    SerializerFixture f(project);
    std::filesystem::create_directory(f.directory / "config");
    const auto staticFile = f.directory / "config/runtime.yaml";
    std::ofstream(staticFile) << "Static: keep\n";
    std::filesystem::current_path(f.directory);
    try {
        f.action("load"); // user/ does not exist on a first launch.
        REQUIRE((!std::filesystem::exists("user")), "Load unexpectedly wrote user data");
        f.action("save");
        REQUIRE((std::filesystem::exists("user/runtime.yaml")), "Default save must create user/runtime.yaml");
        f.action("load");
        REQUIRE((f.io->read("user/runtime.yaml").get("Lattice")->require<Object>().empty()),
                "First-run layer round-trip");
        REQUIRE((f.io->read(staticFile).get("Static")->get<std::string>() == "keep"), "Static Config was modified");
    } catch (...) {
        std::filesystem::current_path(project);
        throw;
    }
    std::filesystem::current_path(project);
}

// A branch of a package comes from [Startup]: the project layer configures every instance and builds none, not even
// one to try whether a key names an instance (that built a whole Shell with its window).
TEST(Serialization_projectBuildsNoPackageBranch, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT; // the application root with the built packages
    SerializerFixture f(project);
    std::filesystem::create_directory(f.directory / "config");
    std::ofstream(f.directory / "config/Run.toml") << "[TestRun.settings]\ndt = 1.5\n";
    const auto before = constructions;
    std::filesystem::current_path(f.directory);
    try {
        f.action("load");
    } catch (...) {
        std::filesystem::current_path(project);
        throw;
    }
    std::filesystem::current_path(project);
    REQUIRE((constructions == before), "The project layer built a branch of a package");
    REQUIRE((std::ranges::any_of(
                f.warnings(), [](const std::string& w) { return w.find("no instance exists") != std::string::npos; })),
            "A key for an instance that does not exist is reported");
}

TEST(Serialization_ioErrors, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT; // the application root with the built packages
    SerializerFixture f(project);
    const auto malformed = f.directory / "bad.yaml";
    {
        std::ofstream file(malformed);
        file << "[broken\n";
    }
    rejects([&] { f.action("load", malformed.string()); });
    rejects([&] { f.action("load", (f.directory / "missing.yaml").string()); });
    rejects([&] { f.action("load", f.write(Document{Object{{"Other", true}}}).string()); });
    rejects([&] { f.io->read(f.directory / "unsupported.xyz"); });
    rejects([&] { f.io->write(f.directory / "readonly.tsv", Document{}); });
    const auto output = f.write(Document{Object{{"keep", true}}}, "preserved.yaml");
    rejects([&] { f.io->write(output, Document{Object{{"null", Value{}}}}); });
    REQUIRE((f.io->read(output).get("keep")->get<bool>()), "Writer failure damaged an existing file");
}
TEST(Serialization_yamlIO, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT; // the application root with the built packages
    SerializerFixture f(project);
    // Test the default relative path without reading or changing user settings.
    std::filesystem::create_directory(f.directory / "user");
    f.io->write(f.directory / "user/runtime.yaml", tree({}));
    std::filesystem::current_path(f.directory);
    try {
        f.action("load");
    } catch (...) {
        std::filesystem::current_path(project);
        throw;
    }
    std::filesystem::current_path(project);
    const auto input = f.directory / "manual.yml";
    {
        std::ofstream file(input);
        file << R"yaml(# Human-written YAML, not generated by the writer.
Lattice:
  TestRun:
    run:
      settings:
        dt: 0.2
        label: "true"
Extra:
  "null": "string key"
  quoted: ["true", "123", "1.0", "null", ""]
  native: [true, 123, 1.0, 1e2, 0x10, 0o10]
  forced: [!!str 123, !!float 1]
  min: -9223372036854775808
  max: 9223372036854775807
  message: |
    first line
    second line
  anchor: &pair {a: 1, b: 2}
  alias: *pair
)yaml";
    }
    f.action("load", input.string());
    REQUIRE((f.settings()->dt == .2 && f.settings()->label == "true"), "Human YAML configuration failed");
    auto document = f.io->read(input);
    const auto& extra = document.get("Extra")->require<Object>();
    for (const auto& item : extra.at("quoted").require<Array>())
        REQUIRE((item.is<std::string>()), "Quoted YAML scalar lost its string type");
    const auto& native = extra.at("native").require<Array>();
    REQUIRE((native[0].is<bool>() && native[1].is<int64_t>() && native[2].is<double>() &&
             native[3].get<double>() == 100 && native[4].get<int64_t>() == 16 && native[5].get<int64_t>() == 8),
            "YAML scalar types were not resolved");
    const auto& forced = extra.at("forced").require<Array>();
    REQUIRE((forced[0].is<std::string>() && forced[1].is<double>()), "Explicit YAML tags were ignored");
    f.action("save");
    auto saved = f.io->read(input);
    {
        std::ifstream file(input);
        const std::string output{std::istreambuf_iterator<char>(file), {}};
        REQUIRE((output.find("Lattice:") != std::string::npos && output.find("\"Lattice\":") == std::string::npos),
                "Ordinary YAML keys should not be quoted");
        REQUIRE((output.find("\"null\":") != std::string::npos), "Reserved YAML keys must stay quoted");
    }
    const auto& savedExtra = saved.get("Extra")->require<Object>();
    REQUIRE((savedExtra.at("null").get<std::string>() == "string key"), "YAML writer changed a reserved-word key");
    REQUIRE((savedExtra.at("native").require<Array>()[2].is<double>()), "Integral double lost its type on save");
    for (const auto& item : savedExtra.at("quoted").require<Array>())
        REQUIRE((item.is<std::string>()), "YAML writer did not quote strings");
    REQUIRE((savedExtra.at("message").get<std::string>() == "first line\nsecond line\n"), "Block string changed");
    REQUIRE((savedExtra.at("alias").require<Object>().at("b").get<int64_t>() == 2), "YAML alias did not round-trip");
    // Other existing formats remain available through the same IO API.
    const auto toml = f.write(configuration(Object{{"dt", .4}}), "other.toml");
    f.action("load", toml.string());
    REQUIRE((f.settings()->dt == .4), "TOML IO regressed");

    for (const auto* invalid : {"x: null\n", "x: 1\nx: 2\n", "x: 9223372036854775808\n", "x: &cycle [*cycle]\n",
                                "x: 1\n---\ny: 2\n", "[one, two]\n", "? [a, b]\n: 1\n"}) {
        std::ofstream file(input);
        file << invalid;
        file.close();
        rejects([&] { f.io->read(input); });
    }
}

TEST(Serialization_compositionLifetime, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT; // the application root with the built packages
    SerializerFixture f(project);
    f.load(configuration(Object{{"dt", .125}}));
    auto& nodes = f.runtime.nodes;
    const auto service = NodeBuild{f.root, nodes}.focus<DocumentIO>().ref();
    const auto yaml = nodes.registry.find("yaml", f.ioBranch, f.runtime.blueprints.id<YamlParser>());
    // Parsers are configured values of IO, not dependencies: removing one only shrinks the set.
    REQUIRE((!nodes.dependencies.retained(service.id(), yaml)), "IO retained a configured parser");
    REQUIRE((nodes.dependencies.retained(f.serializer, service.id())), "Serializer did not retain IO");
    nodes.ops.retireBranch(yaml);
    nodes.ops.maintain();
    REQUIRE((nodes.registry.require(service.id()).state == NodeState::Active), "IO retired with one of its parsers");
    rejects([&] { f.action("load"); });

    // IO itself is required: its removal retires the serializer built on it.
    nodes.ops.retireBranch(f.ioBranch);
    REQUIRE((nodes.registry.require(f.serializer).state == NodeState::Retiring), "Serializer survived removal of IO");
    REQUIRE((nodes.exports.find(f.serializer, "load") == InvalidExportId), "Retiring serializer still exports load");
    nodes.ops.maintain();
    REQUIRE((!nodes.registry.get(f.serializer)), "Serializer was not retired");
    REQUIRE((f.settings()->dt == .125), "Unrelated simulation branch was removed");
    f.ioBranch = nodes.builder.add(f.root, f.runtime.blueprints.resolve("StdIo"), "io-package");
    f.io = NodeBuild{f.root, nodes}.focus<DocumentIO>().get();
    f.serBranch = nodes.builder.add(f.root, f.runtime.blueprints.resolve("Serialization"), "serialization");
    f.serializer = f.findSerializer(f.serBranch);
    f.load(configuration(Object{{"dt", .75}}));
    REQUIRE((f.settings()->dt == .75), "Rebuilt IO/Serialization did not work");
}

TEST(Serialization_separateIOBranches, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT; // the application root with the built packages
    SerializerFixture f(project);
    auto& nodes = f.runtime.nodes;
    const auto first = detail::reference<DocumentIO>(nodes, f.ioBranch);
    const auto otherIo = nodes.builder.add(f.root, f.runtime.blueprints.resolve("StdIo"), "other-io");
    const auto second = detail::reference<DocumentIO>(nodes, otherIo);
    const auto secondHolder = nodes.factory.folder(f.root, "second-holder");
    NodeBuild{secondHolder, nodes}.focus<DocumentIO>(second);
    const auto otherSer = nodes.builder.add(secondHolder, f.runtime.blueprints.resolve("Serialization"), "other-ser");
    REQUIRE((nodes.dependencies.retained(f.findSerializer(otherSer), second.id())),
            "Serializer did not use its branch IO");
    REQUIRE((nodes.dependencies.retained(f.serializer, first.id())), "Existing serializer was rebound");
}

}

// A branch that needs a choice waits; the configuration makes it, maintain builds the branch.
TEST(Serialization_pendingChoice, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT; // the application root with the built packages
    SerializerFixture f(project);
    auto& nodes = f.runtime.nodes;
    nodes.blueprints.addImplementation(implementation<Backend, composeSlow>("Slow"), "Test");
    nodes.blueprints.addImplementation(implementation<Backend, composeFast>("Fast"), "Test");
    nodes.blueprints.addComposition("PendingRun", composePendingRun, configurePendingRun);
    f.load(tree(Object{{"PendingRun", Object{{"pending", Object{{"backend", "Fast"}}}}}}));
    REQUIRE((f.warnings().empty()), "A choice for a pending branch is not a skipped key");
    nodes.ops.maintain();
    const auto branch = nodes.registry.find("pending", f.root, nodes.blueprints.resolve("PendingRun"));
    REQUIRE((branch != InvalidNodeId), "Pending branch is missing");
    auto user = NodeBuild{branch, nodes}.require<BackendUser>("user");
    REQUIRE((user->backend != nullptr && user->backend->kind() == 2), "The loaded choice built the branch");
    f.action("save");
    auto saved = f.io->read(f.directory / "config.yaml");
    const auto& run =
        saved.get("Lattice")->require<Object>().at("PendingRun").require<Object>().at("pending").require<Object>();
    REQUIRE((run.at("backend").get<std::string>() == "Fast"), "The choice is saved as an explicit value");
}

// A named type outside the anonymous namespace: the configuration names it `Lens`.
struct Lens { int zoom = 1; };
namespace {
auto composeLens(NodeBuild& node) { return node.construct<Lens>(); }
void composeGallery(NodeBuild root) {
    root.candidates<Lens>();
    root.emplace<Lens>("front");
}
}

// The choice among children appears with the second one: the layer builds it first, then chooses.
TEST(Serialization_choiceAmongBuiltChildren, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT;
    SerializerFixture f(project);
    auto& nodes = f.runtime.nodes;
    nodes.blueprints.addImplementation(implementation<Lens, composeLens>("Lens"), "Gallery");
    nodes.blueprints.addComposition("Gallery", composeGallery);
    f.load(tree(Object{{"Gallery", Object{{"hall", Object{{"lens", "far"}, {"Lens", Object{{"far", Object{}}}}}}}}}));
    REQUIRE((f.warnings().empty()), "The choice waits for the child it names");
    const auto hall = nodes.registry.find("hall", f.root, nodes.blueprints.resolve("Gallery"));
    const auto lens = nodes.exports.find(hall, "lens");
    REQUIRE((lens != InvalidExportId && nodes.exports.value(lens).toString() == "far"), "The child was chosen");
}

namespace {
/// The project layer from `config/` of a directory: a default load there, as at startup.
void loadProject(SerializerFixture& f, const std::filesystem::path& project) {
    std::filesystem::current_path(f.directory);
    try {
        f.action("load");
    } catch (...) {
        std::filesystem::current_path(project);
        throw;
    }
    std::filesystem::current_path(project);
}
void writeFile(const std::filesystem::path& path, std::string_view text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path) << text;
}
bool warned(SerializerFixture& f, std::string_view text) {
    return std::ranges::any_of(f.warnings(),
                               [&](const auto& warning) { return warning.find(text) != std::string::npos; });
}
}

TEST(Serialization_keepsInactivePackageSettings, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT;
    SerializerFixture f(project);
    const auto path = f.directory / "user/runtime.yaml";
    const std::string disabled = "    disabled:\n      autosave:\n        interval: 9 # setting for another startup\n";
    writeFile(
        path,
        "# Profile selection\nLattice:\n  Serialization:\n    serialization:\n      autosave:\n        interval: 5\n" +
            disabled);
    loadProject(f, project);

    auto& nodes = f.runtime.nodes;
    const auto serialization = nodes.blueprints.resolve("Serialization");
    CHECK(nodes.registry.find("disabled", f.root, serialization) == InvalidNodeId);
    const auto autosave = nodes.registry.find("autosave", f.serBranch, nodes.blueprints.id<Serialization::Autosave>());
    const auto interval = nodes.exports.find(autosave, "interval");
    CHECK(nodes.exports.value(interval).get<double>() == 5);
    REQUIRE(nodes.exports.set(interval, Value{8.0}));
    f.action("save", path.string());

    std::ifstream saved(path);
    const std::string text{std::istreambuf_iterator<char>{saved}, {}};
    CHECK(text.starts_with("# Profile selection\n"));
    CHECK(text.find(disabled) != std::string::npos);
    CHECK(text.find("interval: 8.0") != std::string::npos);

    SerializerFixture enabled(project);
    auto& enabledNodes = enabled.runtime.nodes;
    const auto started =
        enabledNodes.builder.add(enabled.root, enabledNodes.blueprints.resolve("Serialization"), "disabled");
    enabled.action("load", path.string());
    const auto restored =
        enabledNodes.registry.find("autosave", started, enabledNodes.blueprints.id<Serialization::Autosave>());
    CHECK(enabledNodes.exports.value(enabledNodes.exports.find(restored, "interval")).get<double>() == 9);
}

// Type and instance: `[TestRun]` for every run, `[TestRun.second]` builds one and overrides.
TEST(Serialization_projectLayer, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT; // the application root with the built packages
    SerializerFixture f(project);
    auto& nodes = f.runtime.nodes;
    nodes.builder.add(f.root, nodes.blueprints.resolve("TestRun"), "first");
    writeFile(f.directory / "config/a.toml", R"toml(
[TestRun]
settings.dt = 1.5
settings.label = "project"

[TestRun.second]
settings.iterations = 9
)toml");
    writeFile(f.directory / "config/b.toml", "[TestRun]\nsettings.dt = 2.5\nsettings.missing = 1\n");
    writeFile(f.directory / "config/Atoms/data.tsv", "Element\tMass\nH\t1\n"); // data, not a layer
    loadProject(f, project);
    const auto settings = [&](std::string_view name) {
        const auto run = nodes.registry.find(name, f.root, nodes.blueprints.resolve("TestRun"));
        REQUIRE((run != InvalidNodeId), "Run is missing");
        return NodeBuild{run, nodes}.require<Settings>("settings");
    };
    REQUIRE((settings("first")->dt == 1.5 && settings("first")->label == "project"), "Type rule did not apply");
    REQUIRE((settings("second")->dt == 1.5 && settings("second")->iterations == 9),
            "Instance was not built over the type");
    REQUIRE((settings("first")->iterations == 3), "Instance values leaked to other instances");
    REQUIRE((!warned(f, "data.tsv")), "Data in a subfolder is not a layer");

    // A node built later gets the layer too.
    nodes.builder.add(f.root, nodes.blueprints.resolve("TestRun"), "third");
    REQUIRE((settings("third")->dt == 1.5), "A new instance did not get the type rule");

    // Project values are not the user's: only an explicit write is saved.
    f.action("save", (f.directory / "user.yaml").string());
    REQUIRE((f.io->read(f.directory / "user.yaml").get("Lattice")->require<Object>().empty()),
            "Project values leaked into the user layer");
    nodes.exports.set(nodes.exports.find(settings("first").id(), "dt"), Value{4.0});
    f.action("save", (f.directory / "user.yaml").string());
    const auto saved = f.io->read(f.directory / "user.yaml");
    REQUIRE((saved.get("Lattice")
                 ->require<Object>()
                 .at("TestRun")
                 .require<Object>()
                 .at("first")
                 .require<Object>()
                 .at("Settings")
                 .require<Object>()
                 .at("settings")
                 .require<Object>()
                 .at("dt")
                 .get<double>() == 4.0),
            "The user's write was not saved under Type.name (the choice of its section has the plain name)");

    // `[TestRun] settings` in two files: variants, the first by name chosen, the other not read until chosen.
    const auto config = nodes.exports.find(nodes.registry.require(settings("first").id()).parent, "settings");
    REQUIRE((config != InvalidExportId && nodes.exports.value(config).get<std::string>() == "a"),
            "A child's section of two files is a choice on its parent, the first variant chosen");
    REQUIRE((!warned(f, "settings.missing")), "A variant not chosen is not applied");
    REQUIRE(
        (nodes.exports.set(config, Value{"b"}).ok() && settings("third")->dt == 2.5 && settings("first")->dt == 4.0),
        "Choosing a variant writes its values in place, under the user's own");
    REQUIRE((warned(f, "settings.missing") && warned(f, "b.toml:3:")), "An unknown key names its file and line");
    REQUIRE((warned(f, "'TestRun.settings.label' of the variant 'a' has no default")),
            "A key of the previous variant with no default is reported");
    REQUIRE((!nodes.exports.set(config, Value{"c"}).ok()), "Only the variants found are choices");
    f.action("save", (f.directory / "user.yaml").string());
    REQUIRE((f.io->read(f.directory / "user.yaml")
                 .get("Lattice")
                 ->require<Object>()
                 .at("TestRun")
                 .require<Object>()
                 .at("first")
                 .require<Object>()
                 .at("settings")
                 .get<std::string>() == "b"),
            "The choice is saved on the parent, next to the section it chooses for");
}

// Variants of a section: the package's file is the default, others are chosen on the node, the user's values stay.
TEST(Serialization_variants, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT;
    SerializerFixture f(project);
    auto& nodes = f.runtime.nodes;
    nodes.builder.add(f.root, nodes.blueprints.resolve("TestRun"), "first");
    writeFile(f.directory / "packages/run/config/default.toml",
              "[TestRun]\nsettings.dt = 1.0\nsettings.label = \"default\"\nsettings.iterations = 5\n"
              "settings.metadata.units = \"steps\"\n");
    writeFile(f.directory / "config/fast.toml",
              "[TestRun]\nsettings.dt = 2.0\nsettings.iterations = 8\nsettings.untouched = 7\n"
              "settings.metadata.temporary = true\n");
    writeFile(f.directory / "user/config/precise.toml", "[TestRun]\nsettings.dt = 0.5\nsettings.label = \"precise\"\n");
    writeFile(f.directory / "config/Input/binds.toml", "[binds]\nquit = \"Control+KeyQ\"\n"); // data
    loadProject(f, project);
    const auto run = nodes.registry.find("first", f.root, nodes.blueprints.resolve("TestRun"));
    const auto settings = NodeBuild{run, nodes}.require<Settings>("settings");
    const auto config = nodes.exports.find(run, "settings");
    REQUIRE((config != InvalidExportId && nodes.exports.value(config).get<std::string>() == "default"),
            "The package's file is the default variant");
    REQUIRE((settings->dt == 1.0 && settings->label == "default" && settings->iterations == 5),
            "The default variant is applied");
    const auto choices = nodes.exports.rules(config).choices;
    REQUIRE((choices.size() == 3), "The variants of the packages, the project and the user are the choices");
    REQUIRE((!warned(f, "binds")), "A file whose top keys name no branch is data");

    nodes.exports.set(nodes.exports.find(settings.id(), "label"), Value{"mine"});
    REQUIRE((nodes.exports.set(config, Value{"precise"}).ok() && settings->dt == 0.5 && settings->label == "mine"),
            "A new variant is written in place; the user's value stays over it");
    REQUIRE((nodes.exports.set(config, Value{"fast"}).ok() && settings->dt == 2.0 && settings->iterations == 8 &&
             settings->label == "mine"),
            "Another variant");
    REQUIRE(settings->metadata.contains("temporary"), "The alternate variant adds an object member");
    REQUIRE((nodes.exports.set(config, Value{"precise"}).ok() && settings->iterations == 5),
            "A key the new variant leaves out goes back to the package's default");
    REQUIRE((!settings->metadata.contains("temporary") && !warned(f, "metadata.temporary")),
            "Replacing an object drops its missing members without claiming they were kept");
    REQUIRE((settings->untouched == 7 && warned(f, "settings.untouched")),
            "A missing standalone parameter still keeps its value and warns");

    // The choice is saved with the user's values and comes back with them.
    nodes.exports.set(config, Value{"fast"});
    f.action("save", (f.directory / "user.yaml").string());
    nodes.exports.set(config, Value{"default"});
    REQUIRE((settings->dt == 1.0), "Back to the default");
    f.action("load", (f.directory / "user.yaml").string());
    REQUIRE(
        (nodes.exports.value(config).get<std::string>() == "fast" && settings->dt == 2.0 && settings->label == "mine"),
        "Loading the user layer restores the choice and the user's values");
}

TEST(Serialization_subtreeVariants, Lattice::Fixture) {
    struct LayoutConfig {};
    const auto declare = [](SerializerFixture& f) {
        auto& nodes = f.runtime.nodes;
        nodes.blueprints.addComposition("LayoutHost", [](NodeBuild root) { root.emplace<LayoutConfig>("layout"); });
        nodes.blueprints.addImplementation(implementation<Backend, composeFast>("Fast"), "Layout");
        const auto host = nodes.builder.add(f.root, nodes.blueprints.resolve("LayoutHost"), "host");
        const auto layout = NodeBuild{host, nodes}.require<LayoutConfig>("layout").id();
        nodes.builder.add(layout, nodes.blueprints.resolve("TestRun"), "manual");
        return std::pair{host, layout};
    };
    const auto child = [](SerializerFixture& f, NodeId owner, std::string_view name) {
        auto& nodes = f.runtime.nodes;
        for (const auto id : nodes.registry.children(owner)) {
            const auto& node = nodes.registry.require(id);
            if (node.state == NodeState::Active && node.name == name) return id;
        }
        return InvalidNodeId;
    };

    const std::filesystem::path project = LAB_ROOT;
    SerializerFixture f(project);
    auto& nodes = f.runtime.nodes;
    const auto [host, layout] = declare(f);
    const auto manual = child(f, layout, "manual");
    const auto standard = f.directory / "packages/layout/config/layouthost/layout/standard.toml";
    const auto wide = f.directory / "config/layouthost/layout/wide.toml";
    writeFile(standard, R"toml(
[LayoutHost.layout.TestRun.shared.settings]
iterations = 5

[LayoutHost.layout.TestRun.shared.Fast.old_split]
[LayoutHost.layout.TestRun.left]
[LayoutHost.layout.TestRun.manual]
)toml");
    constexpr auto wideLayout = R"toml(
[LayoutHost.layout.TestRun.shared.Fast.new_split]
[LayoutHost.layout.TestRun.right]
)toml";
    writeFile(wide, wideLayout);
    loadProject(f, project);
    const auto choice = nodes.exports.find(host, "layout");
    REQUIRE((choice != InvalidExportId && nodes.exports.value(choice).get<std::string>() == "standard" &&
             nodes.exports.rules(choice).choices.size() == 2),
            "The directory addresses one section even when its root only contains tables");
    const auto shared = child(f, layout, "shared");
    const auto left = child(f, layout, "left");
    const auto oldSplit = child(f, shared, "old_split");
    REQUIRE((shared != InvalidNodeId && left != InvalidNodeId && oldSplit != InvalidNodeId),
            "The default declares children at both depths");

    const auto settings = NodeBuild{shared, nodes}.require<Settings>("settings");
    REQUIRE((nodes.exports.set(nodes.exports.find(settings.id(), "label"), Value{"mine"}).ok()),
            "A user override on a shared instance");
    writeFile(wide, "[LayoutHost.other]\nignored = true\n");
    REQUIRE((!nodes.exports.set(choice, Value{"wide"}).ok() && child(f, layout, "left") == left),
            "A missing section rejects the switch and leaves its previous children active");
    writeFile(wide, wideLayout);

    REQUIRE((nodes.exports.set(choice, Value{"wide"}).ok()), "Choose the other subtree");
    REQUIRE((child(f, layout, "left") == InvalidNodeId && child(f, shared, "old_split") == InvalidNodeId &&
             child(f, layout, "right") != InvalidNodeId && child(f, shared, "new_split") != InvalidNodeId),
            "Only the selected variant declares children, including children of retained branches");
    REQUIRE((child(f, layout, "shared") == shared && child(f, layout, "manual") == manual &&
             settings->label == "mine" && settings->iterations == 5),
            "Shared instances, existing siblings, user overrides and parameter defaults survive");
    const auto right = child(f, layout, "right");
    const auto rightSettings = NodeBuild{right, nodes}.require<Settings>("settings");
    REQUIRE((nodes.exports.set(nodes.exports.find(rightSettings.id(), "label"), Value{"wide override"}).ok()),
            "A user override on an instance of the selected variant");
    const auto profile = f.directory / "user/runtime.yaml";
    std::filesystem::create_directories(profile.parent_path());
    f.action("save", profile.string());

    SerializerFixture restored(project);
    std::filesystem::copy(f.directory, restored.directory, std::filesystem::copy_options::recursive);
    const auto [restoredHost, restoredLayout] = declare(restored);
    loadProject(restored, project);
    auto& restoredNodes = restored.runtime.nodes;
    const auto restoredChoice = restoredNodes.exports.find(restoredHost, "layout");
    const auto restoredRight = child(restored, restoredLayout, "right");
    REQUIRE((restoredNodes.exports.value(restoredChoice).get<std::string>() == "wide" &&
             restoredRight != InvalidNodeId && child(restored, restoredLayout, "left") == InvalidNodeId),
            "Restart restores the selected subtree");
    REQUIRE((NodeBuild{restoredRight, restoredNodes}.require<Settings>("settings")->label == "wide override"),
            "The saved selection is applied before the user values inside its subtree");
    REQUIRE((!restoredNodes.exports.set(restoredChoice, Value{"standard"}).ok() &&
             restoredNodes.exports.value(restoredChoice).get<std::string>() == "wide"),
            "Selecting a branch that is still retiring leaves the current choice in place");
    restoredNodes.ops.maintain();
    REQUIRE((restoredNodes.exports.set(restoredChoice, Value{"standard"}).ok() &&
             child(restored, restoredLayout, "right") == InvalidNodeId &&
             child(restored, restoredLayout, "left") != InvalidNodeId),
            "After restart the selected subtree still owns its children and the switch can be reversed");

    auto& serializer =
        *static_cast<Serialization::Serializer*>(restoredNodes.registry.require(restored.serializer).object.ptr);
    const auto restoredLeft = child(restored, restoredLayout, "left");
    serializer.saveVariant("LayoutHost.layout", "saved");
    REQUIRE((restoredNodes.exports.value(restoredChoice).get<std::string>() == "saved" &&
             child(restored, restoredLayout, "left") == restoredLeft),
            "Saving a subtree variant keeps its instance declarations and their types");
}

TEST(Serialization_fileVariants, Lattice::Fixture) {
    struct Receiver {
        std::string file;
        std::vector<std::string> received;
    };
    const auto declare = [](SerializerFixture& f) {
        auto& nodes = f.runtime.nodes;
        auto workspace = NodeBuild{f.root, nodes}.emplace<Receiver>("Workspace");
        auto styleNode = NodeBuild{workspace.id(), nodes}.emplace<FileVariants>(
            "style", std::vector<std::string>{".css", ".json"},
            [receiver = workspace.get()](const std::filesystem::path& file) -> ParamResult {
                if (file.filename() == "broken.css")
                    return reject(ParamError::Invalid, "The loader rejected this file");
                receiver->received.push_back(file.string());
                receiver->file = file.string();
                return {};
            });
        Lattice::exportFileVariants(styleNode);
        return std::tuple{workspace.id(), styleNode.id(), workspace.ref()};
    };

    const std::filesystem::path project = LAB_ROOT;
    SerializerFixture f(project);
    auto& nodes = f.runtime.nodes;
    const auto [workspace, styleNode, style] = declare(f);
    const auto standard = f.directory / "config/workspace/style/standard.css";
    const auto compact = f.directory / "user/config/workspace/style/compact.css";
    const auto data = f.directory / "config/workspace/style/data.json";
    writeFile(f.directory / "packages/workspace/config/workspace/style/standard.css", "/* package */");
    writeFile(standard, "/* project standard */");
    writeFile(f.directory / "config/workspace/style/compact.css", "/* project */");
    writeFile(compact, "/* user */");
    writeFile(data, "The recipient, not the JSON parser, interprets this file");
    writeFile(f.directory / "config/workspace/style/broken.css", "/* refused by the receiver */");
    writeFile(f.directory / "config/workspace/style/parts/controls.css", "/* referenced by a style */");
    writeFile(f.directory / "config/workspace/style/notes.txt", "Not a style");
    writeFile(f.directory / "config/workspace.toml", "[Workspace.style]\nselected = \"standard\"\n");
    loadProject(f, project);
    const auto choice = nodes.exports.find(styleNode, "selected");
    const auto pathExport = nodes.exports.find(styleNode, "path");
    REQUIRE(choice != InvalidExportId);
    REQUIRE(pathExport != InvalidExportId);
    auto& serializer = *static_cast<Serialization::Serializer*>(nodes.registry.require(f.serializer).object.ptr);
    const auto overridesDoc = serializer.overrides();
    const auto& choiceIds = overridesDoc.at("choices").require<Array>();
    REQUIRE(
        std::ranges::any_of(choiceIds, [choice](const Value& item) { return item.get<int64_t>() == int64_t(choice); }));
    CHECK(nodes.exports.find(workspace, "style") == InvalidExportId);
    CHECK(nodes.exports.value(choice).get<std::string>() == "standard");
    CHECK(nodes.exports.value(pathExport).get<std::string>() == standard.generic_string());
    CHECK(style->received == std::vector<std::string>{standard.string()});
    std::vector<std::string> names;
    for (const auto& option : nodes.exports.rules(choice).choices) names.push_back(option.get<std::string>());
    CHECK((names == std::vector<std::string>{"broken", "compact", "data", "standard"}));
    CHECK(!warned(f, "data.json"));

    REQUIRE(nodes.exports.set(choice, Value{"compact"}));
    CHECK(style->received.size() == 2);
    CHECK(style->file == compact.string());
    CHECK(nodes.exports.value(pathExport).get<std::string>() == compact.generic_string());
    const auto rejected = nodes.exports.set(choice, Value{"broken"});
    REQUIRE(!rejected);
    CHECK(rejected.rejection().message == "The loader rejected this file");
    CHECK(nodes.exports.value(choice).get<std::string>() == "compact");
    CHECK(style->received.size() == 2);
    CHECK(style->file == compact.string());

    REQUIRE(nodes.exports.set(choice, Value{"data"}));
    CHECK(style->received.size() == 3);
    CHECK(style->file == data.string());
    const auto profile = f.directory / "user/runtime.yaml";
    f.action("save", profile.string());
    const auto saved = f.io->read(profile);
    const auto& settings = saved.get("Lattice")->require<Object>().at("Workspace").require<Object>();
    CHECK(settings.size() == 1);
    CHECK(settings.at("style").require<Object>().at("selected").get<std::string>() == "data");

    SerializerFixture restored(project);
    const auto [restoredWorkspace, restoredStyleNode, restoredStyle] = declare(restored);
    std::filesystem::copy(f.directory, restored.directory, std::filesystem::copy_options::recursive);
    loadProject(restored, project);
    auto& exports = restored.runtime.nodes.exports;
    const auto restoredChoice = exports.find(restoredStyleNode, "selected");
    REQUIRE(restoredChoice != InvalidExportId);
    CHECK(exports.value(restoredChoice).get<std::string>() == "data");
    CHECK(restoredStyle->file == (restored.directory / "config/workspace/style/data.json").string());
    CHECK(restoredStyle->received == std::vector<std::string>{restoredStyle->file});
}

TEST(Serialization_editableFileVariants, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT;
    SerializerFixture f(project);
    auto& nodes = f.runtime.nodes;
    auto workspace = NodeBuild{f.root, nodes}.emplace<Settings>("Workspace");
    const auto* io = f.io;
    auto layoutNode = NodeBuild{workspace.id(), nodes}.emplace<FileVariants>(
        "layout", std::vector<std::string>{".toml"},
        [io, settings = workspace.get()](const std::filesystem::path& file) -> ParamResult {
            settings->dt = io->read(file).root().at("dt").get<double>();
            settings->iterations = 0;
            return {};
        },
        FileVariants::Editing{[settings = workspace.get()] { return Document{Object{{"dt", settings->dt}}}; },
                              [settings = workspace.get()] { return int64_t(settings->iterations); }});
    Lattice::exportFileVariants(layoutNode);
    writeFile(f.directory / "packages/workspace/config/workspace/layout/standard.toml", "dt = 1.0\n");
    loadProject(f, project);
    auto& serializer = *static_cast<Serialization::Serializer*>(nodes.registry.require(f.serializer).object.ptr);
    const auto choice = nodes.exports.find(layoutNode.id(), "selected");
    REQUIRE(choice != InvalidExportId);
    REQUIRE(workspace->dt == 1.0);
    workspace->dt = 3.0;
    workspace->iterations = 1;
    const auto overrides = serializer.overrides();
    CHECK(overrides.at("params").require<Object>().at(std::to_string(choice)).get<std::string>() == "standard");
    CHECK(overrides.at("sections").require<Object>().contains(std::to_string(workspace.id())));
    CHECK(overrides.at("sections").require<Object>().contains(std::to_string(layoutNode.id())));
    serializer.revert(choice);
    CHECK(workspace->dt == 1.0);
    CHECK(nodes.exports.value(choice).get<std::string>() == "standard");

    workspace->dt = 4.0;
    serializer.saveVariant("Workspace.layout", "mine");
    const auto saved = f.directory / "user/config/workspace/layout/mine.toml";
    CHECK(f.io->read(saved).root().at("dt").get<double>() == 4.0);
    CHECK(nodes.exports.value(choice).get<std::string>() == "mine");
    workspace->dt = 6.0;
    serializer.saveVariant("Workspace.layout", "mine");
    CHECK(f.io->read(saved).root().at("dt").get<double>() == 6.0);
    CHECK(workspace->dt == 6.0);
    CHECK(workspace->iterations == 0);
}

// The user's values against the configuration: what it gives them, the way back, and a variant made of them.
TEST(Serialization_overridesRevertAndSaveVariant, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT;
    SerializerFixture f(project);
    auto& nodes = f.runtime.nodes;
    nodes.builder.add(f.root, nodes.blueprints.resolve("TestRun"), "first");
    writeFile(f.directory / "packages/run/config/default.toml",
              "[TestRun]\nsettings.dt = 1.0\nsettings.label = \"default\"\nsettings.iterations = 5\n");
    writeFile(f.directory / "config/fast.toml", "[TestRun]\nsettings.dt = 2.0\nsettings.iterations = 8\n");
    // A variant named like a key of the section: the key is a value, not the choice of that variant.
    writeFile(f.directory / "config/label.toml", "[TestRun]\nsettings.label = \"from label\"\nsettings.dt = 1.0\n");
    loadProject(f, project);
    auto& serializer = *static_cast<Serialization::Serializer*>(nodes.registry.require(f.serializer).object.ptr);
    const auto run = nodes.registry.find("first", f.root, nodes.blueprints.resolve("TestRun"));
    const auto settings = NodeBuild{run, nodes}.require<Settings>("settings");
    const auto id = [&](std::string_view name) {
        return name == "settings" ? nodes.exports.find(run, name) : nodes.exports.find(settings.id(), name);
    };
    const auto params = [&] { return serializer.overrides().at("params").require<Object>(); };

    nodes.exports.set(id("dt"), Value{3.0});
    nodes.exports.set(id("label"), Value{"mine"});
    nodes.exports.set(id("iterations"), Value{int64_t(5)}); // the configuration's own value: no change
    REQUIRE((params().size() == 2 && params().at(std::to_string(id("dt"))).get<double>() == 1.0),
            "An override shows what the configuration gives");
    const auto sections = serializer.overrides().at("sections").require<Object>();
    REQUIRE((sections.size() == 1 && sections.begin()->second.require<Object>().at("count").get<int64_t>() == 2),
            "The section's node counts the user's values below it");

    const auto changes = serializer.changes();
    serializer.revert(id("dt"));
    REQUIRE((settings->dt == 1.0 && !params().contains(std::to_string(id("dt"))) && serializer.changes() > changes),
            "Revert writes the configured value and drops the override");

    REQUIRE((nodes.exports.set(id("settings"), Value{"label"}).ok() && settings->label == "mine"),
            "A variant named like a key applies; the user's label stays over it");
    nodes.exports.reset(id("label"));
    nodes.exports.set(id("settings"), Value{"default"});
    REQUIRE((nodes.exports.set(id("settings"), Value{"label"}).ok() && settings->label == "from label"),
            "The key `label` of the variant `label` is a value");
    nodes.exports.set(id("label"), Value{"mine"});
    REQUIRE((nodes.exports.set(id("settings"), Value{"fast"}).ok() && settings->dt == 2.0), "Another variant");
    REQUIRE((params().empty() || !params().contains(std::to_string(id("dt")))), "A variant's value is no override");
    nodes.exports.set(id("iterations"), Value{int64_t(11)});
    serializer.saveVariant("TestRun.settings", "mine-fast");
    REQUIRE((std::filesystem::exists(f.directory / "user/config/testrun/settings/mine-fast.toml")),
            "The variant is a file of the user's configuration");
    REQUIRE((nodes.exports.value(id("settings")).get<std::string>() == "mine-fast" && params().size() == 1 &&
             params().contains(std::to_string(id("settings")))),
            "The new variant is chosen (the user's choice), the values are its own now");
    REQUIRE((settings->dt == 2.0 && settings->iterations == 11 && settings->label == "mine"), "Values stay");

    nodes.exports.set(id("settings"), Value{"default"});
    REQUIRE((settings->iterations == 5 && settings->label == "default"), "Back to the default");
    nodes.exports.set(id("settings"), Value{"mine-fast"});
    REQUIRE((settings->dt == 2.0 && settings->iterations == 11 && settings->label == "mine"),
            "The saved variant has every value of the section");
    const auto file = f.io->read(f.directory / "user/config/testrun/settings/mine-fast.toml");
    REQUIRE((file.get("TestRun")->require<Object>().at("settings").require<Object>().contains("untouched")),
            "Self-contained: values nobody changed are in the file too");
    rejects([&] { serializer.saveVariant("TestRun.settings", "fast"); }); // a variant of the project
}

TEST(Serialization_rangeOverride, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT;
    SerializerFixture f(project);
    auto& nodes = f.runtime.nodes;
    const auto run = nodes.builder.add(f.root, nodes.blueprints.resolve("TestRun"), "run");
    const auto settings = NodeBuild{run, nodes}.require<Settings>("settings");
    const auto id = nodes.exports.find(settings.id(), "dt");
    auto& serializer = *static_cast<Serialization::Serializer*>(nodes.registry.require(f.serializer).object.ptr);
    writeFile(f.directory / "config/range.toml", "[TestRun]\nsettings.dt = { range = [2, 5], value = 3 }\n");
    loadProject(f, project);
    ExportsView exports{nodes};
    const auto key = std::to_string(id);
    const auto modified = [&](const char* part) { return serializer.overrides().at(part).require<Object>(); };
    const Value paramId{int64_t(id)};
    const auto rangeAction = nodes.exports.find(f.serializer, "revertRange");
    REQUIRE(rangeAction != InvalidExportId);
    const auto revertRange = [&] {
        ActionContext context{f.serializer};
        nodes.exports.invoke(rangeAction, context, std::span<const Value>{&paramId, 1});
    };
    CHECK(settings->dt == 3);
    CHECK(exports.rules(id).min == 2);
    REQUIRE(exports.setRange(id, {Value{1.0}, Value{4.0}}));
    CHECK(modified("params").empty());
    CHECK(modified("ranges").at(key).toString() == "[2, 5]");
    const auto user = f.directory / "range.yaml";
    f.action("save", user.string());
    auto saved = f.io->read(user);
    CHECK(!params(saved).at("dt").require<Object>().contains("value"));
    serializer.revert(id);
    CHECK(exports.rules(id).min == 1);
    revertRange();
    CHECK(exports.rules(id).min == 2);
    CHECK(modified("ranges").empty());
    f.action("load", user.string());
    CHECK(exports.rules(id).min == 1);
    CHECK(settings->dt == 3);

    REQUIRE(nodes.exports.set(id, Value{3.5}));
    CHECK(modified("params").at(key).get<double>() == 3);
    CHECK(modified("ranges").contains(key));
    const auto both = f.directory / "both.yaml";
    f.action("save", both.string());
    serializer.revert(id);
    CHECK(settings->dt == 3);
    CHECK(exports.rules(id).min == 1);
    CHECK(modified("params").empty());
    f.action("save", user.string());
    saved = f.io->read(user);
    CHECK(!params(saved).at("dt").require<Object>().contains("value"));

    f.action("load", both.string());
    revertRange();
    CHECK(settings->dt == 3.5);
    CHECK(exports.rules(id).min == 2);
    CHECK(modified("params").contains(key));
    CHECK(modified("ranges").empty());
    f.action("save", user.string());
    saved = f.io->read(user);
    CHECK(params(saved).at("dt").get<double>() == 3.5);

    REQUIRE(exports.setRange(id, {Value{6.0}, Value{8.0}}, Value{7.0}));
    const auto revision = serializer.changes();
    rejects([&] { serializer.revert(id); });
    CHECK(settings->dt == 7);
    CHECK(exports.rules(id).min == 6);
    CHECK(serializer.changes() == revision);
    revertRange();
    CHECK(settings->dt == 5);
    CHECK(exports.rules(id).min == 2);
    CHECK(exports.rules(id).max == 5);
    CHECK(modified("params").contains(key));
    CHECK(modified("ranges").empty());
    f.action("save", user.string());
    saved = f.io->read(user);
    CHECK(params(saved).at("dt").get<double>() == 5);

    REQUIRE(exports.setRange(id, {Value{0.0}, Value{4.0}}, Value{1.0}));
    revertRange();
    CHECK(settings->dt == 2);
}

TEST(Serialization_revertOnUserBuiltInstance, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT;
    SerializerFixture f(project);
    std::filesystem::create_directories(f.directory / "user");
    f.io->write(f.directory / "user/runtime.yaml", configuration(Object{{"dt", 0.125}, {"label", "user"}}));
    loadProject(f, project);

    auto& nodes = f.runtime.nodes;
    const auto settings = f.settings();
    const auto dt = nodes.exports.find(settings.id(), "dt");
    const auto label = nodes.exports.find(settings.id(), "label");
    const auto iterations = nodes.exports.find(settings.id(), "iterations");
    auto& serializer = *static_cast<Serialization::Serializer*>(nodes.registry.require(f.serializer).object.ptr);
    const auto configured = [&] { return serializer.overrides().at("params").require<Object>(); };
    CHECK(settings->dt == 0.125);
    CHECK(configured().at(std::to_string(dt)).get<double>() == 0.25);
    CHECK(configured().at(std::to_string(label)).get<std::string>() == "initial");
    REQUIRE(nodes.exports.set(iterations, Value{int64_t(8)}));
    CHECK(configured().at(std::to_string(iterations)).get<int64_t>() == 3);

    serializer.revert(dt);
    serializer.revert(label);
    serializer.revert(iterations);
    CHECK(configured().empty());
    CHECK(settings->dt == 0.25);
    CHECK(settings->label == "initial");
    CHECK(settings->iterations == 3);

    const ExportsView exports{nodes};
    REQUIRE(exports.setRange(dt, {Value{0.0}, Value{12.0}}, Value{12.0}));
    serializer.revertRange(dt);
    CHECK(!exports.rangeOverride(dt));
    CHECK(settings->dt == 10);
    CHECK(configured().at(std::to_string(dt)).get<double>() == 0.25);
}

// `slot.Implementation.param`: the choice now, the params when the implementation is built.
TEST(Serialization_projectSlot, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT; // the application root with the built packages
    SerializerFixture f(project);
    auto& nodes = f.runtime.nodes;
    nodes.blueprints.addImplementation(implementation<Backend, composeSlow>("Slow"), "Test");
    nodes.blueprints.addImplementation(implementation<Backend, composeFast>("Fast"), "Test");
    nodes.blueprints.addComposition("SlotRun", composeSlotRun);
    const auto run = nodes.builder.add(f.root, nodes.blueprints.resolve("SlotRun"), "run");
    writeFile(f.directory / "config/slot.toml", "[SlotRun]\nbackend.Fast.speed = 7\n");
    loadProject(f, project);
    REQUIRE((f.warnings().empty()), "A slot key is not a skipped key");
    nodes.ops.maintain();
    const auto slot = nodes.registry.find("backend", run, nodes.blueprints.id<Backend>());
    REQUIRE((slot != InvalidNodeId), "Slot is missing");
    const auto* backend = static_cast<const Backend*>(nodes.registry.require(slot).object.ptr);
    REQUIRE((backend && backend->kind() == 2), "The choice was not made");
    REQUIRE((static_cast<const FastBackend*>(backend)->speed == 7),
            "The implementation's param was not applied after it was built");
}

namespace {
struct Element {};
struct Mass {};
struct Valence {};
struct Tint {};

/// A plain C++ table of named rows, exported declaratively via `.table("...", ...)`.
struct Elements final {
    struct Entry {
        std::string element;
        float mass = 0.0f;
        int32_t valence = 0;
        Lattice::Rgba8 tint{};
    };

    std::vector<Entry> entries;
    uint64_t stamp = 1;

    size_t rows() const noexcept { return entries.size(); }
    void resize(size_t n) {
        entries.resize(n);
        ++stamp;
    }
    std::optional<size_t> findRow(std::string_view key) const noexcept {
        for (size_t i = 0; i < entries.size(); ++i)
            if (entries[i].element == key) return i;
        return std::nullopt;
    }
    size_t requireRow(std::string_view key) const {
        if (const auto row = findRow(key)) return *row;
        throw Lattice::Exception<Elements>("unknown element '{}'", key);
    }
    void setElement(size_t r, const std::string& v) {
        if (const auto found = findRow(v); found && *found != r)
            throw Lattice::Exception<Elements>("element '{}' already exists", v);
        entries.at(r).element = v;
        ++stamp;
    }
    void setMass(size_t r, float v) {
        entries.at(r).mass = v;
        ++stamp;
    }
    void setValence(size_t r, int32_t v) {
        entries.at(r).valence = v;
        ++stamp;
    }
    void setTint(size_t r, Lattice::Rgba8 v) {
        entries.at(r).tint = v;
        ++stamp;
    }

    template<class Tag>
    auto at(size_t r) const {
        const auto& e = entries.at(r);
        if constexpr (std::is_same_v<Tag, Element>)
            return e.element;
        else if constexpr (std::is_same_v<Tag, Mass>)
            return e.mass;
        else if constexpr (std::is_same_v<Tag, Valence>)
            return e.valence;
        else if constexpr (std::is_same_v<Tag, Tint>)
            return e.tint;
    }
};

template<class Obj>
void exportElements(const Obj& obj, std::string_view name) {
    obj.table(name, &Elements::entries)
        .stamp(&Elements::stamp)
        .resize(&Elements::resize)
        .findRow(&Elements::findRow)
        .column("Element", &Elements::Entry::element, &Elements::setElement)
        .column("Mass", &Elements::Entry::mass, &Elements::setMass)
        .column("Valence", &Elements::Entry::valence, &Elements::setValence)
        .column("Tint", &Elements::Entry::tint, &Elements::setTint);
}

void composeTableRun(NodeBuild root) {
    auto data = root.construct<Elements>();
    exportElements(data, "Elements");
}
}

// `Elements = "file.tsv"`, a list of files, or the rows in place; the user layer keeps the path.
TEST(Serialization_tableValue, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT; // the application root with the built packages
    SerializerFixture f(project);
    auto& nodes = f.runtime.nodes;
    nodes.blueprints.addComposition("TableRun", composeTableRun);
    const auto first = nodes.builder.add(f.root, nodes.blueprints.resolve("TableRun"), "first");
    const auto second = nodes.builder.add(f.root, nodes.blueprints.resolve("TableRun"), "second");
    const auto data = [&](NodeId run) { return static_cast<Elements*>(nodes.registry.require(run).object.ptr); };
    writeFile(f.directory / "config/Data/a.tsv", "[Rows]\n#target\tElements\n\nElement\tMass\nH\t1.008\nHe\t4\n");
    writeFile(f.directory / "config/Data/b.tsv", "Element\tValence\nH\t1\nLi\t1\n");
    writeFile(f.directory / "config/Data/bad.tsv", "Element\tCharge\nH\t1\n");
    writeFile(f.directory / "config/tables.toml", R"toml(
[TableRun]
Elements = "config/Data/a.tsv"

[TableRun.second]
Elements = ["config/Data/a.tsv", "config/Data/b.tsv", "config/Data/bad.tsv"]

[TableRun.third.Elements]
columns = ["Element", "Mass", "Tint"]
rows = [["Li", 6.94, "#FF8000"], ["Na", 23.0, [0.0, 0.5, 1.0]]]
)toml");
    loadProject(f, project);
    REQUIRE((data(first)->rows() == 2 && data(first)->at<Mass>(data(first)->requireRow("He")) == 4.0f),
            "Rows from a file, an integer into a float");
    const auto both = data(second);
    REQUIRE((both->rows() == 3 && both->at<Valence>(both->requireRow("H")) == 1),
            "A second file updates rows by key and adds others");
    REQUIRE((both->at<Mass>(both->requireRow("H")) == 1.008f), "A column the file lacks keeps its value");
    REQUIRE((warned(f, "TableRun.second") && warned(f, "Charge")), "A column the table lacks is reported");
    const auto third = nodes.registry.find("third", f.root, nodes.blueprints.resolve("TableRun"));
    REQUIRE((third != InvalidNodeId && data(third)->rows() == 4 &&
             data(third)->at<Mass>(data(third)->requireRow("Li")) == 6.94f),
            "Rows in place, after the type's file");
    REQUIRE((data(third)->at<Tint>(data(third)->requireRow("Li")) == Lattice::Rgba8{255, 128, 0, 255} &&
             data(third)->at<Tint>(data(third)->requireRow("Na")) == Lattice::Rgba8{0, 128, 255, 255}),
            "A color cell from #RRGGBB or channels in 0..1");

    // The user layer saves what it was given: the path.
    const auto user =
        f.write(tree(Object{{"TableRun", Object{{"first", Object{{"Elements", "config/Data/b.tsv"}}}}}}), "user.yaml");
    const auto inProject = [&](auto&& action) {
        std::filesystem::current_path(f.directory);
        try {
            action();
        } catch (...) {
            std::filesystem::current_path(project);
            throw;
        }
        std::filesystem::current_path(project);
    };
    inProject([&] { f.action("load", user.string()); });
    REQUIRE((data(first)->rows() == 3), "The user's file was not loaded");
    f.action("save", user.string());
    const auto saved = f.io->read(user);
    REQUIRE((saved.get("Lattice")
                 ->require<Object>()
                 .at("TableRun")
                 .require<Object>()
                 .at("first")
                 .require<Object>()
                 .at("Elements")
                 .get<std::string>() == "config/Data/b.tsv"),
            "The path was not kept as the table's value");
    inProject([&] { f.action("load", user.string()); });
    REQUIRE((f.warnings().empty()), "The saved value loads back");
}

// `Type.name` with an implementation from the catalog: a child, the same object a slot would hold.
TEST(Serialization_childFromImplementation, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT; // the application root with the built packages
    SerializerFixture f(project);
    auto& nodes = f.runtime.nodes;
    nodes.blueprints.addImplementation(implementation<Backend, composeFast>("Fast"), "Test");
    nodes.blueprints.addComposition("Scene", [](NodeBuild) {});
    const auto scene = nodes.builder.add(f.root, nodes.blueprints.resolve("Scene"), "scene");
    writeFile(f.directory / "config/scene.toml", R"toml(
[Scene.scene.Fast.near]
speed = 3

[Scene.scene.Fast.far]
speed = 9

[Scene.scene.Slow.none]
)toml");
    loadProject(f, project);
    const auto speed = [&](std::string_view name) {
        const auto child = nodes.registry.find(name, scene, nodes.blueprints.id<Backend>());
        REQUIRE((child != InvalidNodeId), "Child was not built");
        return static_cast<const FastBackend*>(nodes.factory.resolve(child, nodes.blueprints.id<Backend>()))->speed;
    };
    REQUIRE((speed("near") == 3 && speed("far") == 9), "Children from the catalog with their params");
    REQUIRE((nodes.exports.find(scene, "fast") == InvalidExportId &&
             nodes.exports.find(scene, "backend") == InvalidExportId),
            "Parts of a scene are not a choice");
    REQUIRE((warned(f, "Scene.scene.Slow")), "A type with no implementation of that name is reported");

    nodes.blueprints.add("Other::Fast");
    const auto nearNode = nodes.registry.find("near", scene, nodes.blueprints.id<Backend>());
    REQUIRE(nodes.exports.set(nodes.exports.find(nearNode, "speed"), Value{int64_t{7}}).ok());
    const auto file = f.directory / "qualified.yaml";
    f.action("save", file.string());
    const auto saved = f.io->read(file);
    const auto& sceneConfig = saved.get("Lattice")->require<Object>().at("Scene").require<Object>();
    CHECK(sceneConfig.at("scene").require<Object>().contains("Test::Fast"));
}

TEST(Serialization_autosavesChildOrder, Lattice::Fixture) {
    const auto project = std::filesystem::current_path();
    SerializerFixture f(project);
    f.load(tree(Object{{"TestRun", Object{{"first", Object{}}, {"second", Object{}}}}}));
    auto& nodes = f.runtime.nodes;
    const auto type = nodes.blueprints.resolve("TestRun");
    const auto first = nodes.registry.find("first", f.root, type);
    const auto second = nodes.registry.find("second", f.root, type);
    REQUIRE(first != InvalidNodeId);
    REQUIRE(second != InvalidNodeId);
    auto* serializer = static_cast<Serialization::Serializer*>(nodes.registry.require(f.serializer).object.ptr);
    Serialization::Autosave autosave(*serializer);
    autosave.interval = 0.0;

    nodes.builder.move(second, f.root, first);
    autosave.tick();
    const auto file = f.directory / "config.yaml";
    const auto saved = f.io->read(file);
    const auto& instances = saved.get("Lattice")->require<Object>().at("TestRun").require<Array>();
    REQUIRE(instances.size() == 2);
    CHECK(instances[0].require<Object>().contains("second"));
    CHECK(instances[1].require<Object>().contains("first"));

    SerializerFixture recovered(project);
    recovered.action("load", file.string());
    auto& registry = recovered.runtime.nodes.registry;
    const auto siblings = registry.children(recovered.root);
    const auto recoveredType = recovered.runtime.blueprints.resolve("TestRun");
    const auto firstRestored = registry.find("first", recovered.root, recoveredType);
    const auto secondRestored = registry.find("second", recovered.root, recoveredType);
    REQUIRE(firstRestored != InvalidNodeId);
    REQUIRE(secondRestored != InvalidNodeId);
    CHECK(std::ranges::find(siblings, secondRestored) < std::ranges::find(siblings, firstRestored));
    CHECK(recovered.warnings().empty());
}

TEST(Serialization_autosaveWritesOnlyChanges, Lattice::Fixture) {
    SerializerFixture f(std::filesystem::current_path());
    f.load(configuration(Object{{"dt", 0.125}}));
    const auto file = f.directory / "config.yaml";
    auto* serializer =
        static_cast<Serialization::Serializer*>(f.runtime.nodes.registry.require(f.serializer).object.ptr);
    Serialization::Autosave autosave(*serializer);
    autosave.interval = 0.0;
    const auto dt = f.runtime.nodes.exports.find(f.settings().id(), "dt");

    std::filesystem::remove(file);
    autosave.tick();
    CHECK((!std::filesystem::exists(file)), "Loading a file is not a change");

    REQUIRE((f.runtime.nodes.exports.set(dt, Value{0.5}).ok()), "dt write");
    autosave.tick();
    REQUIRE((std::filesystem::exists(file)), "A change was not saved");
    auto first = f.io->read(file);
    CHECK((params(first).at("dt").get<double>() == 0.5), "The saved value is stale");

    std::filesystem::remove(file);
    autosave.tick();
    CHECK((!std::filesystem::exists(file)), "Nothing changed, nothing to write");

    REQUIRE((f.runtime.nodes.exports.set(dt, Value{0.25}).ok()), "dt write");
    autosave.interval = 3600.0;
    std::filesystem::remove(file);
    REQUIRE((f.runtime.nodes.exports.set(dt, Value{0.75}).ok()), "dt write");
    autosave.tick();
    CHECK((!std::filesystem::exists(file)), "Written before the interval");
    autosave.requestStop();
    REQUIRE((std::filesystem::exists(file)), "A clean exit did not save");
    auto last = f.io->read(file);
    CHECK((params(last).at("dt").get<double>() == 0.75), "The exit saved a stale value");
}

TEST(Serialization_mutationsSuppressLoadAndGroupRevert, Lattice::Fixture) {
    SerializerFixture f(std::filesystem::current_path());
    std::vector<Lattice::MutationEvent> events;
    const auto token =
        f.runtime.nodes.mutations.observe([&](const Lattice::MutationEvent& ev) { events.push_back(ev); });

    f.load(configuration(Object{{"dt", 0.5}}));
    CHECK(events.empty(), "Serializer::load must suppress mutation recording");

    auto* serializer =
        static_cast<Serialization::Serializer*>(f.runtime.nodes.registry.require(f.serializer).object.ptr);
    const auto dt = f.runtime.nodes.exports.find(f.settings().id(), "dt");
    ExportsView view{f.runtime.nodes};
    REQUIRE(view.setRange(dt, ParamRange{Value{0.1}, Value{5.0}}, Value{2.0}).ok());
    CHECK(events.size() == 1);
    events.clear();

    serializer->revertRange(static_cast<int64_t>(dt));
    REQUIRE(events.size() == 3);
    CHECK(std::holds_alternative<GroupBegin>(events[0]));
    CHECK(std::get<GroupBegin>(events[0]).label == "revertRange");
    CHECK(std::holds_alternative<ParamMutation>(events[1]));
    CHECK(std::holds_alternative<GroupCommit>(events[2]));
    events.clear();

    serializer->revert(static_cast<int64_t>(dt));
    REQUIRE(events.size() == 3);
    CHECK(std::holds_alternative<GroupBegin>(events[0]));
    CHECK(std::get<GroupBegin>(events[0]).label == "revert");
    CHECK(std::holds_alternative<ParamMutation>(events[1]));
    CHECK(std::holds_alternative<GroupCommit>(events[2]));

    f.runtime.nodes.mutations.unobserve(token);
}

TEST(Serialization_saveConfigSubtreeAndRoot, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT;
    SerializerFixture f(project);
    auto& nodes = f.runtime.nodes;
    const auto run = nodes.builder.add(f.root, nodes.blueprints.resolve("TestRun"), "first");
    auto unnamed = NodeBuild{f.root, nodes}.emplace<Settings>("");
    unnamed.param("dt", &Settings::dt);
    unnamed->dt = 4.5;
    writeFile(f.directory / "packages/run/config/default.toml", "[TestRun]\nsettings.dt = 1.0\n");
    loadProject(f, project);

    auto& serializer = *static_cast<Serialization::Serializer*>(nodes.registry.require(f.serializer).object.ptr);
    const auto settings = NodeBuild{run, nodes}.require<Settings>("settings");
    const auto dtId = nodes.exports.find(settings.id(), "dt");
    REQUIRE(nodes.exports.set(dtId, Value{2.25}).ok());

    // External subtree export leaves overrides untouched.
    const auto exportedYaml = f.directory / "exports/settings.yaml";
    serializer.saveConfig(static_cast<int64_t>(settings.id()), exportedYaml.string());
    const auto exportedDoc = f.io->read(exportedYaml);
    CHECK(exportedDoc.get("TestRun")
              ->require<Object>()
              .at("first")
              .require<Object>()
              .at("settings")
              .require<Object>()
              .at("dt")
              .require<Object>()
              .at("value")
              .get<double>() == 2.25);
    CHECK(serializer.overrides().at("params").require<Object>().contains(std::to_string(dtId)));

    // Full Root export writes `[Lattice]` including nameless children and round-trips via load.
    const auto rootYaml = f.directory / "exports/full-root.yaml";
    serializer.saveConfig(static_cast<int64_t>(f.root), rootYaml.string());
    const auto rootDoc = f.io->read(rootYaml);
    const auto* lattice = rootDoc.get("Lattice");
    REQUIRE(lattice != nullptr);
    const auto& rootObj = lattice->require<Object>();
    CHECK(rootObj.at("Settings").require<Object>().at("dt").get<double>() == 4.5);
    CHECK(rootObj.at("TestRun")
              .require<Object>()
              .at("first")
              .require<Object>()
              .at("settings")
              .require<Object>()
              .at("dt")
              .require<Object>()
              .at("value")
              .get<double>() == 2.25);

    SerializerFixture clean(project);
    auto& cleanNodes = clean.runtime.nodes;
    cleanNodes.builder.add(clean.root, cleanNodes.blueprints.resolve("TestRun"), "first");
    auto cleanUnnamed = NodeBuild{clean.root, cleanNodes}.emplace<Settings>("");
    cleanUnnamed.param("dt", &Settings::dt);
    clean.load(rootDoc);
    CHECK(cleanUnnamed->dt == 4.5);
    const auto cleanRun = cleanNodes.registry.find("first", clean.root, cleanNodes.blueprints.resolve("TestRun"));
    const auto cleanSettings = NodeBuild{cleanRun, cleanNodes}.require<Settings>("settings");
    CHECK(cleanSettings->dt == 2.25);

    // Saving a subtree into user/config/ indexes it as a variant and clears matching overrides.
    const auto variantFile = f.directory / "user/config/testrun/settings/custom.toml";
    serializer.saveConfig(static_cast<int64_t>(settings.id()), variantFile.string(), "TestRun.settings");
    REQUIRE(std::filesystem::exists(variantFile));
    CHECK(nodes.exports.value(nodes.exports.find(run, "settings")).get<std::string>() == "custom");
    CHECK(!serializer.overrides().at("params").require<Object>().contains(std::to_string(dtId)));
}

TEST(Serialization_saveConfigMultipleFileVariantsAndAggregatedModified, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT;
    SerializerFixture f(project);
    auto& nodes = f.runtime.nodes;
    auto workspace = NodeBuild{f.root, nodes}.emplace<Settings>("Workspace");
    const auto* io = f.io;
    auto layoutNode = NodeBuild{workspace.id(), nodes}.emplace<FileVariants>(
        "layout", std::vector<std::string>{".toml"},
        [io, settings = workspace.get()](const std::filesystem::path& file) -> ParamResult {
            settings->dt = io->read(file).root().at("dt").get<double>();
            settings->iterations = 0;
            return {};
        },
        FileVariants::Editing{[settings = workspace.get()] { return Document{Object{{"dt", settings->dt}}}; },
                              [settings = workspace.get()] { return int64_t(settings->iterations); }});
    Lattice::exportFileVariants(layoutNode);
    auto bindsNode = NodeBuild{workspace.id(), nodes}.emplace<FileVariants>(
        "binds", std::vector<std::string>{".toml"},
        [io, settings = workspace.get()](const std::filesystem::path& file) -> ParamResult {
            settings->untouched = int(io->read(file).root().at("binds").get<int64_t>());
            return {};
        },
        FileVariants::Editing{
            [settings = workspace.get()] { return Document{Object{{"binds", int64_t(settings->untouched)}}}; },
            [settings = workspace.get()] { return settings->enabled ? int64_t(1) : int64_t(0); }});
    Lattice::exportFileVariants(bindsNode);
    workspace->enabled = false;

    writeFile(f.directory / "packages/workspace/config/workspace/layout/standard.toml", "dt = 1.0\n");
    writeFile(f.directory / "packages/workspace/config/workspace/binds/standard.toml", "binds = 7\n");
    loadProject(f, project);

    auto& serializer = *static_cast<Serialization::Serializer*>(nodes.registry.require(f.serializer).object.ptr);
    const auto initialTargets =
        serializer.overrides().at("targets").require<Object>().at(std::to_string(workspace.id())).require<Array>();
    REQUIRE(initialTargets.size() == 2);
    CHECK(initialTargets[0].require<Object>().at("name").get<std::string>() == "binds");
    CHECK(initialTargets[0].require<Object>().at("count").get<int64_t>() == 0);
    CHECK(initialTargets[1].require<Object>().at("name").get<std::string>() == "layout");
    CHECK(initialTargets[1].require<Object>().at("count").get<int64_t>() == 0);

    workspace->dt = 3.5;
    workspace->iterations = 2;
    workspace->enabled = true;
    const auto modified = serializer.overrides().at("modified").require<Object>();
    CHECK(modified.at(std::to_string(workspace.id())).get<int64_t>() == 3);
    CHECK(modified.at(std::to_string(f.root)).get<int64_t>() == 3);

    const auto externalLayout = f.directory / "exports/my-layout.toml";
    serializer.saveConfig(static_cast<int64_t>(workspace.id()), externalLayout.string(), "Workspace.layout");
    CHECK(f.io->read(externalLayout).root().at("dt").get<double>() == 3.5);
    CHECK(nodes.exports.value(nodes.exports.find(layoutNode.id(), "selected")).get<std::string>() == "standard");

    const auto userLayout = f.directory / "user/config/workspace/layout/mine.toml";
    serializer.saveConfig(static_cast<int64_t>(workspace.id()), userLayout.string(), "Workspace.layout");
    CHECK(nodes.exports.value(nodes.exports.find(layoutNode.id(), "selected")).get<std::string>() == "mine");
    CHECK(workspace->iterations == 0);
    CHECK(workspace->dt == 3.5);
    CHECK(serializer.overrides().at("modified").require<Object>().at(std::to_string(workspace.id())).get<int64_t>() ==
          1);
}

namespace {

void composeExportedTableRun(NodeBuild root) {
    auto data = root.construct<Elements>();
    exportElements(data, "data");
}

void composePlainBasicTableRun(NodeBuild root) {
    auto data = root.construct<Lattice::BasicTable>();
    data->addColumn<std::string>("tag");
    data->addColumn<int32_t>("weight");
    data->addRows(2);
    data->set(0, 0, Value{"dup"});
    data->set(1, 0, Value{int64_t{10}});
    data->set(0, 1, Value{"dup"});
    data->set(1, 1, Value{int64_t{20}});
    data.table("data");
}

} // namespace

TEST(Serialization_tableOverridesSaveReloadAndRevertRow, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT;
    SerializerFixture f(project);
    auto& nodes = f.runtime.nodes;
    nodes.blueprints.addComposition("ExportedTableRun", composeExportedTableRun);
    const auto run = nodes.builder.add(f.root, nodes.blueprints.resolve("ExportedTableRun"), "first");
    auto* data = static_cast<Elements*>(nodes.registry.require(run).object.ptr);
    const ExportId dataId = nodes.exports.find(run, "data");
    REQUIRE(dataId != InvalidExportId && ExportsView{nodes}.kind(dataId) == ExportKind::Table);

    writeFile(f.directory / "config/Data/elements.tsv", "Element\tMass\tTint\nH\t1.008\t#ffffff\nHe\t4\t#d9ffff\n");
    writeFile(f.directory / "config/tables.toml", "[ExportedTableRun]\ndata = \"config/Data/elements.tsv\"\n");
    loadProject(f, project);
    REQUIRE(data->rows() == 2);

    auto& serializer = *static_cast<Serialization::Serializer*>(nodes.registry.require(f.serializer).object.ptr);
    const auto setCell = [&](int64_t row, const std::string& col, Value val) {
        nodes.exports.setTableCell(dataId, size_t(row), col, val);
    };

    // 1. Edit cells -> overrides().tables & modified, and saved YAML has only edited cells by configured key.
    setCell(0, "Mass", Value{2.5});
    setCell(0, "Tint", Value{"#ff8000"});
    setCell(1, "Element", Value{"Hex"});

    const auto ov1 = serializer.overrides();
    const auto& tables1 = ov1.at("tables").require<Object>();
    REQUIRE(tables1.contains(std::to_string(dataId)));
    const auto& rows1 = tables1.at(std::to_string(dataId)).require<Object>();
    CHECK(rows1.at("0").require<Object>().at("Mass").get<double>() == 1.008);
    CHECK(rows1.at("0").require<Object>().at("Tint").get<std::string>() == "#ffffff");
    CHECK(rows1.at("1").require<Object>().at("Element").get<std::string>() == "He");
    CHECK(ov1.at("modified").require<Object>().at(std::to_string(run)).get<int64_t>() == 2);

    const auto userYaml = f.directory / "user/runtime.yaml";
    serializer.save(userYaml.string());
    const auto savedDoc = f.io->read(userYaml);
    const auto& savedTable = savedDoc.get("Lattice")
                                 ->require<Object>()
                                 .at("ExportedTableRun")
                                 .require<Object>()
                                 .at("first")
                                 .require<Object>()
                                 .at("data")
                                 .require<Object>();
    REQUIRE(savedTable.contains("H"));
    REQUIRE(savedTable.contains("He"));
    CHECK(savedTable.at("H").require<Object>().size() == 2);
    CHECK(savedTable.at("H").require<Object>().at("Mass").get<double>() == 2.5);
    CHECK(savedTable.at("H").require<Object>().at("Tint").get<std::string>() == "#ff8000");
    CHECK(savedTable.at("He").require<Object>().at("Element").get<std::string>() == "Hex");

    // 2. Reload into fresh runtime -> applied + still reported in overrides().tables with project baseline.
    {
        SerializerFixture f2(project);
        f2.runtime.nodes.blueprints.addComposition("ExportedTableRun", composeExportedTableRun);
        const auto run2 =
            f2.runtime.nodes.builder.add(f2.root, f2.runtime.blueprints.resolve("ExportedTableRun"), "first");
        auto* data2 = static_cast<Elements*>(f2.runtime.nodes.registry.require(run2).object.ptr);
        const ExportId dataId2 = f2.runtime.nodes.exports.find(run2, "data");
        writeFile(f2.directory / "config/Data/elements.tsv",
                  "Element\tMass\tTint\nH\t1.008\t#ffffff\nHe\t4\t#d9ffff\n");
        writeFile(f2.directory / "config/tables.toml", "[ExportedTableRun]\ndata = \"config/Data/elements.tsv\"\n");
        loadProject(f2, project);
        f2.action("load", userYaml.string());
        REQUIRE(f2.warnings().empty());
        CHECK(data2->at<Mass>(0) == 2.5f);
        CHECK((data2->at<Tint>(0) == Lattice::Rgba8{255, 128, 0, 255}));
        CHECK(data2->at<Element>(1) == "Hex");
        auto& s2 =
            *static_cast<Serialization::Serializer*>(f2.runtime.nodes.registry.require(f2.serializer).object.ptr);
        const auto ov2 = s2.overrides();
        const auto& rows2 = ov2.at("tables").require<Object>().at(std::to_string(dataId2)).require<Object>();
        CHECK(rows2.at("0").require<Object>().at("Mass").get<double>() == 1.008);
        CHECK(rows2.at("1").require<Object>().at("Element").get<std::string>() == "He");

        // 3. revertRow restores baseline and removes from overrides + YAML; emits revertRow mutation group.
        std::vector<std::string> groupCategories;
        const auto tok = f2.runtime.nodes.mutations.observe([&](const MutationEvent& ev) {
            if (const auto* gb = std::get_if<GroupBegin>(&ev)) groupCategories.push_back(gb->category);
        });
        s2.revertRow(static_cast<int64_t>(dataId2), 0);
        s2.revertRow(static_cast<int64_t>(dataId2), 1);
        f2.runtime.nodes.mutations.unobserve(tok);
        CHECK(std::ranges::contains(groupCategories, std::string("table")));
        CHECK(data2->at<Mass>(0) == 1.008f);
        CHECK(data2->at<Element>(1) == "He");
        CHECK(s2.overrides().at("tables").require<Object>().empty());
        s2.save(userYaml.string());
        const auto afterRevert = f2.io->read(userYaml);
        CHECK(!afterRevert.get("Lattice")->require<Object>().contains("ExportedTableRun"));
    }
}

TEST(Serialization_tableUnappliedPreservedAndIndexKeyFallback, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT;
    SerializerFixture f(project);
    auto& nodes = f.runtime.nodes;
    nodes.blueprints.addComposition("ExportedTableRun", composeExportedTableRun);
    nodes.blueprints.addComposition("PlainTableRun", composePlainBasicTableRun);
    const auto run = nodes.builder.add(f.root, nodes.blueprints.resolve("ExportedTableRun"), "first");
    const auto plain = nodes.builder.add(f.root, nodes.blueprints.resolve("PlainTableRun"), "plain");
    const ExportId plainDataId = nodes.exports.find(plain, "data");
    auto* data = static_cast<Elements*>(nodes.registry.require(run).object.ptr);

    writeFile(f.directory / "config/Data/elements.tsv", "Element\tMass\nH\t1.008\nHe\t4\n");
    writeFile(f.directory / "config/tables.toml", "[ExportedTableRun]\ndata = \"config/Data/elements.tsv\"\n");
    loadProject(f, project);

    const auto userDoc = tree(Object{
        {"ExportedTableRun", Object{{"first", Object{{"data", Object{{"H", Object{{"Mass", 3.25}, {"UnknownCol", 9}}},
                                                                     {"MissingKey", Object{{"Mass", 5.0}}}}}}}}},
    });
    const auto userYaml = f.write(userDoc, "unapplied.yaml");
    f.action("load", userYaml.string());

    CHECK(data->at<Mass>(0) == 3.25f);
    CHECK(warned(f, "UnknownCol"));
    CHECK(warned(f, "MissingKey"));

    auto& serializer = *static_cast<Serialization::Serializer*>(nodes.registry.require(f.serializer).object.ptr);
    // Duplicate col 0 values in PlainTableRun -> saved as "#1".
    nodes.exports.setTableCell(plainDataId, 1, "weight", Value{int64_t{77}});

    serializer.save(userYaml.string());
    const auto resaved = f.io->read(userYaml);
    const auto& rootObj = resaved.get("Lattice")->require<Object>();
    const auto& expTable =
        rootObj.at("ExportedTableRun").require<Object>().at("first").require<Object>().at("data").require<Object>();
    CHECK(expTable.at("H").require<Object>().at("Mass").get<double>() == 3.25);
    CHECK(expTable.at("H").require<Object>().at("UnknownCol").get<int64_t>() == 9);
    CHECK(expTable.at("MissingKey").require<Object>().at("Mass").get<double>() == 5.0);

    const auto& plainTable =
        rootObj.at("PlainTableRun").require<Object>().at("plain").require<Object>().at("data").require<Object>();
    REQUIRE(plainTable.contains("#1"));
    CHECK(plainTable.at("#1").require<Object>().at("weight").get<int64_t>() == 77);
}

TEST(Serialization_tableWithFileVariantsDefersAndClearsOnSwitch, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT;
    SerializerFixture f(project);
    auto& nodes = f.runtime.nodes;
    auto panel = NodeBuild{f.root, nodes}.emplace<Lattice::BasicTable>("Panel");
    panel.ref()->addColumn<std::string>("verb");
    panel.ref()->addColumn<std::string>("triggers");
    const ExportId tableId = panel.table("rows");
    const auto* io = f.io;
    auto bindsNode = NodeBuild{f.root, nodes}.emplace<FileVariants>(
        "binds", std::vector<std::string>{".toml"},
        [io, table = panel.ref().get()](const std::filesystem::path& file) -> ParamResult {
            const auto doc = io->read(file);
            table->resize(0);
            const auto& rows = doc.root().at("rows").require<Array>();
            table->addRows(rows.size());
            for (size_t i = 0; i < rows.size(); ++i) {
                const auto& r = rows[i].require<Array>();
                table->set(0, i, r[0]);
                table->set(1, i, r[1]);
            }
            return {};
        },
        FileVariants::Editing{[table = panel.ref().get()] {
                                  Array rows;
                                  for (size_t i = 0; i < table->rows(); ++i)
                                      rows.push_back(Array{table->cell(0, i), table->cell(1, i)});
                                  return Document{Object{{"rows", std::move(rows)}}};
                              },
                              [table = panel.get()] { return int64_t(0); }});
    Lattice::exportFileVariants(bindsNode);

    writeFile(f.directory / "packages/panel/config/binds/default.toml", "rows = [[\"save\", \"Ctrl+S\"]]\n");
    writeFile(f.directory / "packages/panel/config/binds/vim.toml", "rows = [[\"save\", \"F2\"]]\n");
    const auto userYaml =
        f.write(tree(Object{{"Panel", Object{{"rows", Object{{"save", Object{{"triggers", "Ctrl+Shift+S"}}}}}}}}),
                "binds-user.yaml");
    loadProject(f, project);
    f.action("load", userYaml.string());

    REQUIRE(f.warnings().empty());
    REQUIRE(panel->rows() == 1);
    CHECK(panel->cell(1, 0).get<std::string>() == "Ctrl+Shift+S");

    auto& serializer = *static_cast<Serialization::Serializer*>(nodes.registry.require(f.serializer).object.ptr);
    CHECK(serializer.overrides().at("tables").require<Object>().contains(std::to_string(tableId)));
    CHECK(serializer.overrides().at("modified").require<Object>().at(std::to_string(f.root)).get<int64_t>() == 1);

    const auto bindsExport = nodes.exports.find(bindsNode.id(), "selected");
    REQUIRE(bindsExport != InvalidExportId);
    REQUIRE(nodes.exports.set(bindsExport, Value{"vim"}).ok());
    CHECK(panel->cell(1, 0).get<std::string>() == "F2");
    CHECK(serializer.overrides().at("tables").require<Object>().empty());
}

TEST(Serialization_fileSet, Lattice::Fixture) {
    struct Receiver { std::vector<std::pair<std::string, bool>> events; };
    const auto declare = [](SerializerFixture& f) {
        auto& nodes = f.runtime.nodes;
        auto theme = NodeBuild{f.root, nodes}.emplace<Receiver>("Theme");
        auto snippets = NodeBuild{theme.id(), nodes}.emplace<FileSet>(
            "snippets", std::vector<std::string>{".css"},
            [receiver = theme.get()](const std::filesystem::path& file, bool enabled) -> ParamResult {
                if (file.filename() == "broken.css")
                    return reject(ParamError::Invalid, "The loader rejected this snippet");
                receiver->events.emplace_back(file.generic_string(), enabled);
                return {};
            });
        Lattice::exportFileSet(snippets);
        return std::tuple{theme.id(), snippets.id(), theme.ref()};
    };

    const std::filesystem::path project = LAB_ROOT;
    SerializerFixture f(project);
    auto& nodes = f.runtime.nodes;
    const auto [themeId, snippetsId, receiver] = declare(f);
    const auto pkgAlpha = f.directory / "packages/theme/config/theme/snippets/alpha.css";
    const auto projBeta = f.directory / "config/theme/snippets/beta.css";
    const auto userAlpha = f.directory / "user/config/theme/snippets/alpha.css";
    const auto broken = f.directory / "config/theme/snippets/broken.css";
    writeFile(pkgAlpha, "/* pkg alpha */");
    writeFile(f.directory / "config/theme/snippets/alpha.css", "/* proj alpha */");
    writeFile(userAlpha, "/* user alpha */");
    writeFile(projBeta, "/* proj beta */");
    writeFile(broken, "/* broken */");
    writeFile(f.directory / "config/theme.toml", "[Theme.snippets]\nbeta = true\n");
    loadProject(f, project);

    const auto alphaId = nodes.exports.find(snippetsId, "alpha");
    const auto betaId = nodes.exports.find(snippetsId, "beta");
    const auto brokenId = nodes.exports.find(snippetsId, "broken");
    const auto pathsId = nodes.exports.find(snippetsId, "paths");
    REQUIRE(alphaId != InvalidExportId);
    REQUIRE(betaId != InvalidExportId);
    REQUIRE(brokenId != InvalidExportId);
    REQUIRE(pathsId != InvalidExportId);
    CHECK(nodes.exports.value(alphaId).get<bool>() == false);
    CHECK(nodes.exports.value(betaId).get<bool>() == true);
    CHECK(nodes.exports.value(brokenId).get<bool>() == false);
    const auto initialPaths = nodes.exports.value(pathsId).require<Array>();
    REQUIRE(initialPaths.size() == 1);
    CHECK(initialPaths[0].get<std::string>() == projBeta.generic_string());

    REQUIRE(!nodes.exports.set(brokenId, Value{true}));
    CHECK(nodes.exports.value(brokenId).get<bool>() == false);

    REQUIRE(nodes.exports.set(alphaId, Value{true}));
    REQUIRE(nodes.exports.set(betaId, Value{false}));
    auto& serializer = *static_cast<Serialization::Serializer*>(nodes.registry.require(f.serializer).object.ptr);
    const auto ov = serializer.overrides().at("params").require<Object>();
    CHECK(ov.at(std::to_string(alphaId)).get<bool>() == false);
    CHECK(ov.at(std::to_string(betaId)).get<bool>() == true);

    serializer.revert(betaId);
    CHECK(nodes.exports.value(betaId).get<bool>() == true);

    const auto profile = f.directory / "user/runtime.yaml";
    f.action("save", profile.string());
    const auto saved = f.io->read(profile);
    const auto& themeCfg = saved.get("Lattice")->require<Object>().at("Theme").require<Object>();
    const auto& snippetsCfg = themeCfg.at("snippets").require<Object>();
    CHECK(snippetsCfg.at("alpha").get<bool>() == true);
    CHECK(!snippetsCfg.contains("beta"));

    // Restore into a fresh fixture and check both layers + user runtime.yaml.
    SerializerFixture restored(project);
    const auto [restoredTheme, restoredSnippets, restoredReceiver] = declare(restored);
    std::filesystem::copy(f.directory, restored.directory, std::filesystem::copy_options::recursive);
    loadProject(restored, project);
    auto& rExports = restored.runtime.nodes.exports;
    CHECK(rExports.value(rExports.find(restoredSnippets, "alpha")).get<bool>() == true);
    CHECK(rExports.value(rExports.find(restoredSnippets, "beta")).get<bool>() == true);
    const auto restoredPaths = rExports.value(rExports.find(restoredSnippets, "paths")).require<Array>();
    REQUIRE(restoredPaths.size() == 2);
    CHECK(restoredPaths[0].get<std::string>() ==
          (restored.directory / "user/config/theme/snippets/alpha.css").generic_string());
    CHECK(restoredPaths[1].get<std::string>() ==
          (restored.directory / "config/theme/snippets/beta.css").generic_string());

    // Reindex: remove beta.css, add gamma.css, keep alpha enabled.
    std::filesystem::remove(restored.directory / "config/theme/snippets/beta.css");
    writeFile(restored.directory / "user/config/theme/snippets/gamma.css", "/* user gamma */");
    auto& rSerializer = *static_cast<Serialization::Serializer*>(
        restored.runtime.nodes.registry.require(restored.serializer).object.ptr);
    rSerializer.saveConfig(static_cast<int64_t>(restoredTheme), (restored.directory / "exports/theme.toml").string());
    // Trigger reindex via saveConfig inside user/config.
    rSerializer.saveConfig(static_cast<int64_t>(restoredTheme),
                           (restored.directory / "user/config/theme-copy.toml").string());
    CHECK(rExports.find(restoredSnippets, "beta") == InvalidExportId);
    CHECK(rExports.find(restoredSnippets, "gamma") != InvalidExportId);
    CHECK(rExports.value(rExports.find(restoredSnippets, "alpha")).get<bool>() == true);
}

TEST(Serialization_tracksBoundAdapterTable, Lattice::Fixture) {
    SerializerFixture f(LAB_ROOT);
    auto& nodes = f.runtime.nodes;
    struct StateOwner { int tag = 0; };
    auto backing = std::make_shared<Lattice::BasicTable>();
    backing->addColumn<float>("x");
    backing->addRows(2);
    auto stateNode = NodeBuild{f.root, nodes}.emplace<StateOwner>("atoms");
    const ExportId part0Id = stateNode.table("part0", backing);

    loadProject(f, LAB_ROOT);
    nodes.exports.setTableCell(part0Id, 0, "x", Value{3.5});

    auto& serializer = *static_cast<Serialization::Serializer*>(nodes.registry.require(f.serializer).object.ptr);
    CHECK(backing->cell(0, 0).get<double>() == 3.5);
    CHECK(serializer.overrides().at("tables").require<Object>().contains(std::to_string(part0Id)));
    CHECK(serializer.overrides().at("modified").require<Object>().contains(std::to_string(stateNode.id())));
}

TEST(Serialization_bootProfileAndOverrideValue, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT;
    SerializerFixture f(project);
    auto& nodes = f.runtime.nodes;
    const auto previousCwd = std::filesystem::current_path();
    struct RestoreCwd {
        std::filesystem::path path;
        ~RestoreCwd() { std::filesystem::current_path(path); }
    } restoreCwd{previousCwd};
    std::filesystem::current_path(f.directory);

    const auto testRunBp = nodes.blueprints.resolve("TestRun");
    const NodeId preAlpha = nodes.builder.add(f.root, testRunBp, "alpha");
    REQUIRE(preAlpha != InvalidNodeId);

    // 1. Short profile name "agent" -> user/agent.yaml; missing file starts clean.
    f.action("boot", std::string("agent"));
    REQUIRE(f.warnings().empty());

    const auto settingsBp = nodes.blueprints.id<Settings>();
    const NodeId alpha = nodes.registry.find("alpha", f.root, testRunBp);
    REQUIRE(alpha != InvalidNodeId);
    const NodeId settings = nodes.registry.find("settings", alpha, settingsBp);
    REQUIRE(settings != InvalidNodeId);

    const ExportId dt = nodes.exports.find(settings, "dt");
    const ExportId iterations = nodes.exports.find(settings, "iterations");
    REQUIRE(dt != InvalidExportId);
    REQUIRE(iterations != InvalidExportId);

    // `profile` accessor on Serialization/config reflects user/agent.yaml and is read-only.
    const ExportId profileExport = nodes.exports.find(f.serializer, "profile");
    REQUIRE(profileExport != InvalidExportId);
    CHECK(nodes.exports.value(profileExport).get<std::string>() == "user/agent.yaml");
    CHECK(!nodes.exports.set(profileExport, Value{"other.yaml"}));

    // Explicit edit goes to user/agent.yaml.
    REQUIRE(nodes.exports.set(dt, Value{0.75}));

    // Ephemeral ParamChange::Override updates runtime value without persisting in overrides or YAML.
    auto& serializer = *static_cast<Serialization::Serializer*>(nodes.registry.require(f.serializer).object.ptr);
    REQUIRE(nodes.exports.overrideValue(iterations, Value{int64_t{42}}));
    CHECK(nodes.exports.value(iterations).get<int64_t>() == 42);
    CHECK(!serializer.overrides().at("params").require<Object>().contains(std::to_string(iterations)));

    f.action("save");
    const auto savedPath = f.directory / "user/agent.yaml";
    REQUIRE(std::filesystem::exists(savedPath));
    std::ifstream savedStream(savedPath);
    const std::string savedText{std::istreambuf_iterator<char>{savedStream}, {}};
    CHECK(savedText.find("dt: 0.75") != std::string::npos);
    CHECK(savedText.find("iterations:") == std::string::npos);
    CHECK(savedText.find("profile:") == std::string::npos);

    // 2. Existing profile builds declared named branches cleanly and preserves user settings.
    const auto customYaml = f.directory / "custom.yaml";
    writeFile(customYaml, R"yaml(
Lattice:
  TestRun:
    beta:
      settings:
        dt: 1.25
)yaml");

    SerializerFixture second(project);
    auto& nodes2 = second.runtime.nodes;
    second.action("boot", customYaml.string());
    REQUIRE(second.warnings().empty());
    CHECK(nodes2.registry.find("alpha", second.root, nodes2.blueprints.resolve("TestRun")) == InvalidNodeId);
    const NodeId beta = nodes2.registry.find("beta", second.root, nodes2.blueprints.resolve("TestRun"));
    REQUIRE(beta != InvalidNodeId);
    const NodeId betaSettings = nodes2.registry.find("settings", beta, nodes2.blueprints.id<Settings>());
    CHECK(nodes2.exports.value(nodes2.exports.find(betaSettings, "dt")).get<double>() == 1.25);

    second.action("save");
    std::ifstream resavedStream(customYaml);
    const std::string resavedText{std::istreambuf_iterator<char>{resavedStream}, {}};
    CHECK(resavedText.find("beta:") != std::string::npos);
    CHECK(resavedText.find("dt: 1.25") != std::string::npos);
}

TEST(Serialization_bootDoesNotUnloadProfileEnabledPackage, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT;
    SerializerFixture f(project);
    auto& nodes = f.runtime.nodes;
    const auto previousCwd = std::filesystem::current_path();
    struct RestoreCwd {
        std::filesystem::path path;
        ~RestoreCwd() { std::filesystem::current_path(path); }
    } restoreCwd{previousCwd};
    std::filesystem::current_path(f.directory);

    bool disabledDuringBoot = false;
    auto packagesSet = NodeBuild{f.root, nodes}.emplace<FileSet>(
        "Packages", std::vector<std::string>{".so"},
        [&](const std::filesystem::path&, bool value) {
            if (!value) disabledDuringBoot = true;
            return ParamResult{};
        },
        false);
    Lattice::exportFileSet(packagesSet);
    packagesSet->setSources({{"TestRun", f.directory / "libTestRun.so"}});
    const NodeId packagesNode = packagesSet.id();

    writeFile(f.directory / "config/Startup.toml", R"toml(
[Packages]
TestRun = false
)toml");
    writeFile(f.directory / "user/override.yaml", R"yaml(
Lattice:
  Packages:
    TestRun: true
  TestRun:
    alpha: {}
)yaml");

    f.action("boot", std::string("override"));
    REQUIRE(f.warnings().empty());
    CHECK(!disabledDuringBoot);
    CHECK(packagesSet->entries().at("TestRun").enabled);

    const NodeId alpha = nodes.registry.find("alpha", f.root, nodes.blueprints.resolve("TestRun"));
    CHECK(alpha != InvalidNodeId);

    const ExportId enabledId = nodes.exports.find(packagesNode, "TestRun");
    REQUIRE(enabledId != InvalidExportId);
    auto& serializer = *static_cast<Serialization::Serializer*>(nodes.registry.require(f.serializer).object.ptr);
    CHECK(serializer.overrides().at("params").require<Object>().contains(std::to_string(enabledId)));

    f.action("save");
    std::ifstream savedStream(f.directory / "user/override.yaml");
    const std::string savedText{std::istreambuf_iterator<char>{savedStream}, {}};
    CHECK(savedText.find("Packages:") != std::string::npos);
    CHECK(savedText.find("TestRun: true") != std::string::npos);
}

TEST(Serialization_dynamicAliases, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT;
    SerializerFixture f(project);
    auto& nodes = f.runtime.nodes;
    const NodeId run = nodes.builder.add(f.root, nodes.blueprints.resolve("TestRun"), "run");
    auto menu = NodeBuild{run, nodes}.branch("menu");
    menu.allowAliases();
    auto strict = NodeBuild{run, nodes}.branch("strict");

    int invoked = 0;
    NodeBuild{run, nodes}.action("bump", [&](ActionContext&, int64_t n) { invoked += int(n); }, {"n"});

    f.load(tree(Object{
        {"TestRun",
         Object{
             {"run",
              Object{
                  {"menu",
                   Object{
                       {"dt_alias", std::string("&/run/settings/dt")},
                       {"bump5", Array{std::string("&/run/bump"), int64_t(5)}},
                   }},
                  {"strict", Object{{"bad_alias", std::string("&/run/settings/dt")}}},
              }},
         }},
    }));
    // `strict` has no allowAliases() -> 1 warning, no alias created; `menu` -> 2 aliases created.
    CHECK(f.warnings().size() == 1);
    ExportsView exports{nodes};
    CHECK(exports.find(strict.id(), "bad_alias") == InvalidExportId);
    const ExportId dtAlias = exports.find(menu.id(), "dt_alias");
    const ExportId bumpAlias = exports.find(menu.id(), "bump5");
    REQUIRE(dtAlias != InvalidExportId);
    REQUIRE(bumpAlias != InvalidExportId);
    CHECK(exports.isAlias(dtAlias));
    CHECK(exports.value(dtAlias) == Value{f.settings()->dt});
    ActionContext ctx{menu.id()};
    exports.invoke(bumpAlias, ctx);
    CHECK(invoked == 5);

    const auto savedPath = f.directory / "user/aliases.yaml";
    f.action("save", savedPath.string());
    std::ifstream savedStream(savedPath);
    const std::string savedText{std::istreambuf_iterator<char>{savedStream}, {}};
    CHECK(savedText.find("dt_alias: \"&/run/settings/dt\"") != std::string::npos);
    CHECK(savedText.find("\"&/run/bump\"") != std::string::npos);

    SerializerFixture reloaded(project);
    auto& reloadedNodes = reloaded.runtime.nodes;
    const NodeId reloadedRun =
        reloadedNodes.builder.add(reloaded.root, reloadedNodes.blueprints.resolve("TestRun"), "run");
    auto reloadedMenu = NodeBuild{reloadedRun, reloadedNodes}.branch("menu");
    reloadedMenu.allowAliases();
    int reloadedInvoked = 0;
    NodeBuild{reloadedRun, reloadedNodes}.action("bump", [&](ActionContext&, int64_t n) { reloadedInvoked += int(n); },
                                                 {"n"});

    reloaded.action("load", savedPath.string());
    REQUIRE(reloaded.warnings().empty());
    const ExportId reloadedBump = reloadedNodes.exports.find(reloadedMenu.id(), "bump5");
    REQUIRE(reloadedBump != InvalidExportId);
    ActionContext reloadedCtx{reloadedMenu.id()};
    ExportsView{reloadedNodes}.invoke(reloadedBump, reloadedCtx);
    CHECK(reloadedInvoked == 5);
}

TEST(Serialization_orderedAliasesRoundTrip, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT;
    SerializerFixture f(project);
    auto& nodes = f.runtime.nodes;
    const NodeId run = nodes.builder.add(f.root, nodes.blueprints.resolve("TestRun"), "run");
    auto menu = NodeBuild{run, nodes}.branch("menu");
    menu.allowAliases();
    NodeBuild{run, nodes}.action("z_target", [](ActionContext&) {});
    NodeBuild{run, nodes}.action("a_target", [](ActionContext&) {});

    f.load(tree(Object{
        {"TestRun",
         Object{
             {"run",
              Object{
                  {"menu",
                   Array{
                       Object{{"z_act", std::string("&/run/z_target")}},
                       Object{{"a_act", std::string("&/run/a_target")}},
                       Object{{"m_param", std::string("&/run/settings/dt")}},
                   }},
              }},
         }},
    }));
    REQUIRE(f.warnings().empty());
    auto ownedNames = [](const NodeSystem& ns, NodeId owner) {
        std::vector<std::string> out;
        for (ExportId id : ns.exports.owned(owner)) out.emplace_back(ns.exports.get(id)->name);
        return out;
    };
    CHECK((ownedNames(nodes, menu.id()) == std::vector<std::string>{"z_act", "a_act", "m_param"}));

    const auto savedPath = f.directory / "user/ordered_aliases.yaml";
    f.action("save", savedPath.string());

    SerializerFixture reloaded(project);
    auto& rn = reloaded.runtime.nodes;
    const NodeId rr = rn.builder.add(reloaded.root, rn.blueprints.resolve("TestRun"), "run");
    auto rm = NodeBuild{rr, rn}.branch("menu");
    rm.allowAliases();
    NodeBuild{rr, rn}.action("z_target", [](ActionContext&) {});
    NodeBuild{rr, rn}.action("a_target", [](ActionContext&) {});

    reloaded.action("load", savedPath.string());
    REQUIRE(reloaded.warnings().empty());
    CHECK((ownedNames(rn, rm.id()) == std::vector<std::string>{"z_act", "a_act", "m_param"}));
}

TEST(Serialization_namedRootNodeSurvivesAmbiguousShortBlueprint, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT;
    SerializerFixture f(project);
    auto& nodes = f.runtime.nodes;
    const auto previousCwd = std::filesystem::current_path();
    struct RestoreCwd {
        std::filesystem::path path;
        ~RestoreCwd() { std::filesystem::current_path(path); }
    } restoreCwd{previousCwd};
    std::filesystem::current_path(f.directory);

    auto packagesSet = NodeBuild{f.root, nodes}.emplace<FileSet>(
        "Packages", std::vector<std::string>{".so"}, [](const std::filesystem::path&, bool) { return ParamResult{}; },
        false);
    Lattice::exportFileSet(packagesSet);
    packagesSet->setSources({{"Alpha", f.directory / "libAlpha.so"}});

    // Two distinct packages exporting blueprints with the same short name ("Packages") must not break
    // variant indexing or serialization for the named Root/Packages FileSet node.
    f.runtime.blueprints.addComposition("Alpha::Packages", composeRun);
    f.runtime.blueprints.addComposition("Beta::Packages", composeRun);

    writeFile(f.directory / "config/Startup.toml", R"toml(
[Packages]
Alpha = false
)toml");
    writeFile(f.directory / "user/override.yaml", R"yaml(
Lattice:
  Packages:
    Alpha: true
)yaml");

    f.action("boot", std::string("override"));
    REQUIRE(f.warnings().empty());
    CHECK(packagesSet->entries().at("Alpha").enabled);

    f.action("save");
    std::ifstream savedStream(f.directory / "user/override.yaml");
    const std::string savedText{std::istreambuf_iterator<char>{savedStream}, {}};
    CHECK(savedText.find("Packages:") != std::string::npos);
    CHECK(savedText.find("Alpha: true") != std::string::npos);
}

TEST(Serialization_namedRootNodeDoesNotBreakOnSingleSlotImplementationBlueprint, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT;
    SerializerFixture f(project);
    auto& nodes = f.runtime.nodes;
    const auto previousCwd = std::filesystem::current_path();
    struct RestoreCwd {
        std::filesystem::path path;
        ~RestoreCwd() { std::filesystem::current_path(path); }
    } restoreCwd{previousCwd};
    std::filesystem::current_path(f.directory);

    auto packagesSet = NodeBuild{f.root, nodes}.emplace<FileSet>(
        "Packages", std::vector<std::string>{".so"}, [](const std::filesystem::path&, bool) { return ParamResult{}; },
        false);
    Lattice::exportFileSet(packagesSet);
    packagesSet->setSources({{"Alpha", f.directory / "libAlpha.so"}});

    // A single slot implementation blueprint sharing short name "Packages" must not cause Serializer::key
    // to nest FileSet:Packages under `FileSet:\n  Packages:`.
    f.runtime.blueprints.addImplementation(Lattice::implementation<Backend, composeSlow>("Packages"), "Alpha");

    writeFile(f.directory / "config/Startup.toml", R"toml(
[Packages]
Alpha = false
)toml");
    writeFile(f.directory / "user/override.yaml", R"yaml(
Lattice:
  Packages:
    Alpha: true
)yaml");

    f.action("boot", std::string("override"));
    REQUIRE(f.warnings().empty());
    f.action("save");

    std::ifstream savedStream(f.directory / "user/override.yaml");
    const std::string savedText{std::istreambuf_iterator<char>{savedStream}, {}};
    CHECK(savedText.find("FileSet:") == std::string::npos);
    CHECK(savedText.find("Packages:") != std::string::npos);
    CHECK(savedText.find("Alpha: true") != std::string::npos);

    SerializerFixture reloaded(project);
    reloaded.runtime.blueprints.addImplementation(Lattice::implementation<Backend, composeSlow>("Packages"), "Alpha");
    auto reloadedSet = NodeBuild{reloaded.root, reloaded.runtime.nodes}.emplace<FileSet>(
        "Packages", std::vector<std::string>{".so"}, [](const std::filesystem::path&, bool) { return ParamResult{}; },
        false);
    Lattice::exportFileSet(reloadedSet);
    reloadedSet->setSources({{"Alpha", f.directory / "libAlpha.so"}});
    reloaded.action("boot", std::string("override"));
    REQUIRE(reloaded.warnings().empty());
    CHECK(reloadedSet->entries().at("Alpha").enabled);
}

TEST(Serialization_hotEnableBuildsDeclaredBranchAndAppliesSavedConfig, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT;
    SerializerFixture f(project, true);
    auto& nodes = f.runtime.nodes;
    const auto previousCwd = std::filesystem::current_path();
    struct RestoreCwd {
        std::filesystem::path path;
        ~RestoreCwd() { std::filesystem::current_path(path); }
    } restoreCwd{previousCwd};
    std::filesystem::current_path(f.directory);

    writeFile(f.directory / "pkgs/HotPkg/package.toml", "id = \"HotPkg\"\nversion = \"1.0.0\"\n");
    writeFile(f.directory / "pkgs/ImplOnly/package.toml", "id = \"ImplOnly\"\nversion = \"1.0.0\"\n");
    f.packages.discover(f.directory / "pkgs");

    auto packagesSet = NodeBuild{f.root, nodes}.emplace<FileSet>(
        "Packages", std::vector<std::string>{".so"},
        [&](const std::filesystem::path& file, bool on) {
            if (on && file.filename() == "libHotPkg.so" && nodes.blueprints.find("HotPkg") == InvalidBlueprintId)
                f.runtime.blueprints.addComposition("HotPkg", composeRun);
            return ParamResult{};
        },
        false);
    Lattice::exportFileSet(packagesSet);
    packagesSet->setSources({{"HotPkg", f.directory / "libHotPkg.so"}, {"ImplOnly", f.directory / "libImplOnly.so"}});

    writeFile(f.directory / "config/Startup.toml", R"toml(
[Packages]
HotPkg = false
ImplOnly = false
)toml");
    writeFile(f.directory / "user/hot.yaml", R"yaml(
Lattice:
  HotPkg:
    settings:
      iterations: 42
)yaml");

    f.action("boot", std::string("hot"));
    REQUIRE(f.warnings().empty());
    CHECK(nodes.blueprints.find("HotPkg") == InvalidBlueprintId);

    ExportsView ev{nodes};
    const ExportId hotToggle = nodes.exports.find(packagesSet.id(), "HotPkg");
    const ExportId implOnlyToggle = nodes.exports.find(packagesSet.id(), "ImplOnly");
    REQUIRE(ev.set(ev.resolveExport(hotToggle), Value{true}));
    REQUIRE(ev.set(ev.resolveExport(implOnlyToggle), Value{true}));

    // Auto-start branch is built on hot-enable and receives retained user config; ImplOnly creates no branch.
    const BlueprintId hotBp = nodes.blueprints.resolve("HotPkg");
    REQUIRE(hotBp != InvalidBlueprintId);
    const NodeId branch = nodes.registry.find("", f.root, hotBp);
    REQUIRE(branch != InvalidNodeId);
    const NodeId settings = nodes.registry.find("settings", branch, nodes.blueprints.id<Settings>());
    REQUIRE(settings != InvalidNodeId);
    CHECK(ev.value(nodes.exports.find(settings, "iterations")) == Value{int64_t(42)});
    CHECK(nodes.registry.find("", f.root, nodes.blueprints.find("ImplOnly")) == InvalidNodeId);
}

TEST(Serialization_bootAutoStartWithoutStartupSection, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT;
    SerializerFixture f(project, true);
    auto& nodes = f.runtime.nodes;
    const auto previousCwd = std::filesystem::current_path();
    struct RestoreCwd {
        std::filesystem::path path;
        ~RestoreCwd() { std::filesystem::current_path(path); }
    } restoreCwd{previousCwd};
    std::filesystem::current_path(f.directory);

    writeFile(f.directory / "config/Startup.toml", R"toml(
[Packages]
StdIo = true
Serialization = true
)toml");

    const BlueprintId stdioBp = nodes.blueprints.resolve("StdIo");
    REQUIRE(nodes.registry.find("", f.root, stdioBp) == InvalidNodeId);

    f.action("boot", std::string("auto"));
    REQUIRE(f.warnings().empty());

    // autoStart = true package builds its unnamed root branch solely from [Packages] without [Startup].
    CHECK(nodes.registry.find("", f.root, stdioBp) != InvalidNodeId);
}
