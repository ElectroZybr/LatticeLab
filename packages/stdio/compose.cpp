#include <Lattice/Composition.hpp>
#include <stdio/IOSubsystem.hpp>
#include <stdio/JsonParser.hpp>
#include <stdio/TomlParser.hpp>
#include <stdio/TsvParser.hpp>
#include <stdio/YamlParser.hpp>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "StdIo",
    .name = "Standard input/output",
    .description = "Document IO (YAML, TOML, TSV, JSON) and extensible file parsers",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {1, 0, 0},
    .lifecycle = Lattice::PackageLifecycle::RestartRequired,
};

// The branch object is the shared IO over its parsers.
extern "C" void compose(NodeBuild root) {
    root.emplace<YamlParser, ParserAPI>("yaml");
    root.emplace<TomlParser, ParserAPI>("toml");
    root.emplace<TsvParser, ParserAPI>("tsv");
    root.emplace<JsonParser, ParserAPI>("json");
    // Parsers are assigned by configure: they follow the children of the branch.
    root.constructShared<IOSubsystem, Lattice::DocumentIO>();
}

// The IO reads with the parsers currently below the branch.
extern "C" void configure(NodeConfigure root) { root.self<IOSubsystem>()->setParsers(root.children<ParserAPI>()); }
