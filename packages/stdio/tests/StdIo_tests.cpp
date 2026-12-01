#include <lattice-test/Tests.hpp>
// No NodeSystem, builders, package loader or runtime registration in this executable.
#include <stdio/IOSubsystem.hpp>
#include <stdio/Json.hpp>
#include <stdio/JsonParser.hpp>
#include <stdio/LoaderAPI.hpp>
#include <stdio/YamlParser.hpp>
#include <stdio/TomlParser.hpp>
#include <stdio/TsvParser.hpp>
#include <chrono>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>

namespace {
template<class F>
void rejects(F&& fn) {
    bool failed = false;
    try {
        fn();
    } catch (const Lattice::ExceptionBase&) { failed = true; }
    REQUIRE((failed), "Expected an ordinary IO error");
}
struct Loader final : LoaderAPI {
    int count = 0;
    std::string_view section() const override { return "Example"; }
    void load(const Lattice::Value& data) override { count = data.require<Lattice::Object>().at("count").get<int>(); }
};
}

TEST(StdIo_contracts, Lattice::Fixture) {
    const auto directory =
        std::filesystem::temp_directory_path() /
        ("stdio-plain-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directory(directory);
    struct Cleanup {
        std::filesystem::path directory;
        ~Cleanup() {
            std::error_code ignored;
            std::filesystem::remove_all(directory, ignored);
        }
    } cleanup{directory};
    {
        YamlParser yaml;
        TomlParser toml;
        TsvParser tsv;
        IOSubsystem io{{&yaml, &toml, &tsv}};
        Document input{Lattice::Object{{"Example", Lattice::Object{{"count", int64_t(7)}, {"text", "true"}}}}};
        for (const auto* name : {"sample.yaml", "sample.yml", "sample.toml"}) {
            const auto path = directory / name;
            io.write(path, input);
            auto document = io.read(path);
            Loader loader;
            loader.load(*document.section(loader.section()));
            REQUIRE((loader.count == 7), "Standalone parser/loader round-trip failed");
            REQUIRE((document.section("Example")->require<Lattice::Object>().at("text").is<std::string>()),
                    "String type changed");
        }
        const auto table = directory / "data.tsv";
        {
            std::ofstream file(table);
            file << "[Dataset]\nname\tvalue\nrow\t2.5\n";
        }
        REQUIRE((io.read(table).get("Dataset") != nullptr), "Standalone TSV parser failed");
        rejects([&] { io.write(table, input); });
        rejects([&] { IOSubsystem invalid{{nullptr}}; });
        YamlParser second;
        IOSubsystem ambiguous{{&yaml, &second}};
        rejects([&] { ambiguous.read(directory / "sample.yaml"); });
        IOSubsystem empty{{}};
        rejects([&] { empty.read(directory / "sample.yaml"); });
        // A polymorphic parser can be owned by ordinary application code.
        std::unique_ptr<ParserAPI> owned = std::make_unique<YamlParser>();
        REQUIRE((owned->supportsExtension(".yml")), "Standalone parser interface failed");
        std::cout << "StdIo: standalone parsers, explicit loaders and ambiguity checks passed\n";
    }
}

TEST(StdIo_jsonRoundTripAndRefusals, Lattice::Fixture) {
    const auto directory =
        std::filesystem::temp_directory_path() /
        ("stdio-json-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directory(directory);
    struct Cleanup {
        std::filesystem::path directory;
        ~Cleanup() {
            std::error_code ignored;
            std::filesystem::remove_all(directory, ignored);
        }
    } cleanup{directory};
    JsonParser parser;

    Lattice::Object nested{{"count", int64_t{3}}, {"on", true}};
    Lattice::Object root{{"name", std::string("сцена")}, {"nested", nested}, {"list", Lattice::Array{1.5, int64_t{2}}}};
    parser.writeFile(directory / "a.json", Document(root));
    const Document loaded = parser.parseFile(directory / "a.json");
    REQUIRE(loaded.get("name")->get<std::string>() == "сцена");
    CHECK(loaded.get("nested")->get<Lattice::Object>().at("count").get<int64_t>() == 3);
    CHECK(loaded.get("list")->get<Lattice::Array>().at(0).get<double>() == 1.5);

    const auto write = [&](const char* name, const char* text) {
        std::ofstream(directory / name) << text;
        return directory / name;
    };
    CHECK(parser.parseFile(write("key.json", R"({"a": null, "b": 1})")).get("a") == nullptr);
    rejects([&] { parser.parseFile(write("array.json", R"({"a": [null]})")); });
    rejects([&] { parser.parseFile(write("root.json", "[1]")); });
    rejects([&] { parser.parseFile(write("broken.json", "{")); });
}

TEST(StdIo_yamlPreservesCommentsOnUpdate, Lattice::Fixture) {
    const auto directory =
        std::filesystem::temp_directory_path() /
        ("stdio-yaml-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directory(directory);
    struct Cleanup {
        std::filesystem::path directory;
        ~Cleanup() {
            std::error_code ignored;
            std::filesystem::remove_all(directory, ignored);
        }
    } cleanup{directory};

    const auto path = directory / "runtime.yml";
    const std::string unchanged = "Notes:\n  label: 'тим # retained as text' # visible note\n";
    std::ofstream(path) << "# header\nLattice: # branch\n  dt: 0.5 # increment\n"
                           "  remove: | # information\n    # part of the old value\n"
                           "# kept next to Notes\n"
                        << unchanged;
    YamlParser yaml;
    auto document = yaml.parseFile(path);
    auto& settings = *std::get<Lattice::ObjectPtr>(*document.get("Lattice"));
    settings.insert_or_assign("dt", 0.25);
    settings.erase("remove");
    settings.emplace("added", int64_t{2});
    yaml.writeFile(path, document);

    const auto read = [&] {
        std::ifstream file(path);
        return std::string{std::istreambuf_iterator<char>{file}, {}};
    };
    const auto saved = read();
    CHECK(saved.starts_with("# header\nLattice: # branch\n  dt: 0.25 # increment\n"));
    CHECK(saved.find("# information") != std::string::npos);
    CHECK(saved.find("# kept next to Notes") != std::string::npos);
    CHECK(saved.ends_with(unchanged));
    CHECK(saved.find("# part of the old value") == std::string::npos);
    const auto loaded = yaml.parseFile(path);
    CHECK(loaded.get("Lattice")->require<Lattice::Object>().at("added").get<int64_t>() == 2);
    yaml.writeFile(path, document);
    CHECK(read() == saved);
}
