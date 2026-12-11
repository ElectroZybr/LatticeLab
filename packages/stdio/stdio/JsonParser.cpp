#include "JsonParser.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <json/ValueJson.hpp>
#include <lattice-tools/Exception.hpp>
#include <string>

namespace {
using Error = Lattice::Exception<JsonParser>;
constexpr int Indent = 2;
}

Lattice::Document JsonParser::parseFile(const std::filesystem::path& path) const {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw Error("Cannot read '{}'", path.string());
    nlohmann::json root;
    try {
        file >> root;
    } catch (const nlohmann::json::parse_error& error) {
        throw Error("Failed to parse '{}': {}", path.string(), error.what());
    }
    if (!root.is_object()) throw Error("'{}': the root must be an object", path.string());
    auto converted = Json::valueFromJson(root);
    if (!converted) throw Error("'{}': null inside an array is not supported", path.string());
    return Lattice::Document(converted->get<Lattice::Object>());
}

/// Build the complete text before opening the output; replace only after a successful write.
void JsonParser::writeFile(const std::filesystem::path& path, const Lattice::Document& document) const {
    const std::string text = Json::toJson(Lattice::Value(document.root())).dump(Indent);
    auto temporary = path;
    temporary += "." + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".tmp";
    try {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        if (!file) throw Error("Cannot write '{}'", path.string());
        file << text;
        file.close();
        if (!file) throw Error("Failed while writing '{}'", path.string());
        std::filesystem::rename(temporary, path);
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        throw;
    }
}
