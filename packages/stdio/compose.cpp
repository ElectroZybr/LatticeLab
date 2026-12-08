#include <optional>
#include <string>

#include <Lattice/Composition.hpp>
#include <serialization/Autosave.hpp>
#include <serialization/Serializer.hpp>
#include <stdio/IOSubsystem.hpp>
#include <stdio/JsonParser.hpp>
#include <stdio/YamlParser.hpp>
#include <stdio/TomlParser.hpp>
#include <stdio/TsvParser.hpp>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "StdIo",
    .name = "Standard input/output",
    .description = "Document IO (YAML, TOML, TSV, JSON), runtime configuration serializer, and autosave",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {1, 0, 0},
    .lifecycle = Lattice::PackageLifecycle::RestartRequired,
};

// The branch object is the shared IO over its parsers; the serializer is built on it.
extern "C" void compose(NodeBuild root) {
    root.emplace<YamlParser, ParserAPI>("yaml");
    root.emplace<TomlParser, ParserAPI>("toml");
    root.emplace<TsvParser, ParserAPI>("tsv");
    root.emplace<JsonParser, ParserAPI>("json");
    // Parsers are assigned by configure: they follow the children of the branch.
    auto io = root.constructShared<IOSubsystem>();

    auto& nodes = *io.ref().runtime();
    auto serializer = root.emplace<Serialization::Serializer>("config", nodes, nodes.ops.root(root.id()), io);

    auto autosave = root.emplace<Serialization::Autosave>("autosave", serializer);
    autosave.param("interval", &Serialization::Autosave::interval).range(1.0, 3600.0).unit("s");
    autosave.param("enabled", &Serialization::Autosave::enabled);
    autosave.onMaintain(&Serialization::Autosave::tick);
    autosave.service(&Serialization::Autosave::run, &Serialization::Autosave::requestStop);

    // Startup calls load on the composition root. Forward through Exports so a
    // retired serializer rejects the call instead of using a stale pointer.
    const auto forward = [&](std::string_view name, Lattice::ExportId target) {
        root.action<std::optional<std::string>>(
            name,
            [exports = &nodes.exports, target](Lattice::ActionContext& context, std::optional<std::string> path) {
                if (path) {
                    const Lattice::Value argument{*path};
                    exports->invoke(target, context, {&argument, 1});
                } else
                    exports->invoke(target, context);
            },
            {"path"});
    };
    forward("boot", serializer.action("boot", &Serialization::Serializer::boot, {"profile"}));
    forward("load", serializer.action("load", &Serialization::Serializer::load, {"path"}));
    forward("save", serializer.action("save", &Serialization::Serializer::save, {"path"}));
    const Lattice::ExportId profileId = nodes.exports.accessor<std::string>(
        serializer.id(), "profile", [self = serializer.get()] { return self->profile(); },
        [](const std::string&) {
            return Lattice::reject(Lattice::ParamError::Invalid, "profile path is selected at startup");
        });
    nodes.exports.lock(profileId, true);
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
    const Lattice::ExportId changesId = nodes.exports.accessor<int64_t>(
        serializer.id(), "changes", [self = serializer.get()] { return int64_t(self->changes()); },
        [](const int64_t&) {
            return Lattice::reject(Lattice::ParamError::Invalid, "changes are counted, not written");
        });
    nodes.exports.setUnit(changesId, "count");
}

// The IO reads with the parsers currently below the branch.
extern "C" void configure(NodeConfigure root) { root.self<IOSubsystem>()->setParsers(root.children<ParserAPI>()); }
