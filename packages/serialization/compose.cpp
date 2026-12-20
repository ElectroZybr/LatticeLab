#include <optional>
#include <string>

#include <Lattice/Composition.hpp>
#include <lattice-tools/Document.hpp>
#include <serialization/Autosave.hpp>
#include <serialization/Serializer.hpp>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Serialization",
    .name = "Serialization",
    .description = "Runtime configuration serializer, project/user layers, variants, and autosave",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {1, 0, 0},
    .dependencies = {{.id = "StdIo", .min = {1, 0, 0}}},
    .lifecycle = Lattice::PackageLifecycle::RestartRequired,
};

extern "C" void compose(Lattice::NodeBuild root) {
    Lattice::Ref<Lattice::DocumentIO> io;
    try {
        io = root.mount<Lattice::DocumentIO>();
    } catch (const Lattice::ExceptionBase&) {
        root.compose("StdIo", "io");
        io = root.mount<Lattice::DocumentIO>();
    }

    auto tree = root.tree();
    auto exports = root.exports();
    const Serialization::Runtime rt{tree, exports, root.treeControl(), root.mutations(), root.packages()};
    auto serializer = root.emplace<Serialization::Serializer>("config", rt, tree.root(root.id()), io);

    auto autosave = root.emplace<Serialization::Autosave>("autosave", serializer.ref());
    autosave.service(&Serialization::Autosave::run, &Serialization::Autosave::requestStop);
    autosave.onMaintain(&Serialization::Autosave::tick);
    autosave.param("interval", &Serialization::Autosave::interval).range(1.0, 3600.0).unit("s");
    autosave.param("enabled", &Serialization::Autosave::enabled);

    serializer.param("profile", [](const Serialization::Serializer& self) { return self.profile(); });
    serializer.param("changes", [](const Serialization::Serializer& self) { return int64_t(self.changes()); })
        .unit("count");

    // Startup calls load/boot on the composition root. Forward through Exports so a
    // retired serializer rejects the call instead of using a stale pointer.
    const auto forward = [&](std::string_view name, Lattice::ExportId target) {
        root.action(name,
                    [exports, target](Lattice::ActionContext& context, std::optional<std::string> path) {
                        if (path) {
                            const Lattice::Value argument{*path};
                            exports.invoke(target, context, {&argument, 1});
                        } else
                            exports.invoke(target, context);
                    },
                    {"path"});
    };
    forward("boot", serializer.action("boot", &Serialization::Serializer::boot, {"profile"}));
    forward("load", serializer.action("load", &Serialization::Serializer::load, {"path"}));
    forward("save", serializer.action("save", &Serialization::Serializer::save, {"path"}));
    serializer.action("status", [](Serialization::Serializer& self, Lattice::ActionContext& context) {
        context.emit(self.status());
    });
    // The user's values against the configuration: interfaces show a way back (revert) and keep them as a variant.
    serializer.action("overrides", [](Serialization::Serializer& self, Lattice::ActionContext& context) {
        context.emit(Lattice::Value{self.overrides()});
    });
    serializer.action("revert", &Serialization::Serializer::revert, {"param"});
    serializer.action("revertRange", &Serialization::Serializer::revertRange, {"param"});
    serializer.action("revertRow", &Serialization::Serializer::revertRow, {"node", "row"});
    serializer.action("saveVariant", &Serialization::Serializer::saveVariant, {"section", "name"});
    serializer.action("saveConfig", &Serialization::Serializer::saveConfig, {"node", "path", "section"});
}
