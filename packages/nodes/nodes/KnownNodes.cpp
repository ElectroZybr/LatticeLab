#include "KnownNodes.hpp"

#include <format>
#include <fstream>

#include <lattice-tools/Exception.hpp>

#include "platform/Platform.hpp"

namespace Nodes {

namespace {
using Error = Lattice::Exception<KnownNodes>;
}

Control::Keys KnownNodes::keys() const {
    const auto file = std::filesystem::path{directory} / "self.key";
    if (std::ifstream in{file}; in) {
        Control::Keys keys;
        std::getline(in, keys.publicKey);
        std::getline(in, keys.secretKey);
        if (keys.publicKey.size() != 40 || keys.secretKey.size() != 40)
            throw Error("{}: not a key pair (public and secret Z85 lines)", file.string());
        return keys;
    }
    auto keys = Control::Keys::generate();
    std::filesystem::create_directories(directory);
    // Created empty and closed to others before the secret goes in.
    std::ofstream{file}.close();
    std::filesystem::permissions(file, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
    std::ofstream out{file};
    out << keys.publicKey << '\n' << keys.secretKey << '\n';
    if (!out) throw Error("cannot write {}", file.string());
    return keys;
}

std::string KnownNodes::name(std::vector<std::string>& failures) const {
    if (auto node = self(failures))
        for (const auto& [key, value] : node->document.root())
            if (key == "name" && value.is<std::string>() && !value.get<std::string>().empty())
                return value.get<std::string>();
    try {
        auto name = Platform::hostname();
        name = name.substr(0, name.find('.'));
        if (!name.empty()) return name;
    } catch (const std::exception& failure) { failures.push_back(failure.what()); }
    return "node";
}

std::vector<KnownNodes::Node> KnownNodes::read(std::vector<std::string>& failures) const {
    std::vector<Node> nodes;
    std::error_code error;
    if (!std::filesystem::is_directory(directory, error)) return nodes;
    for (const auto& entry : std::filesystem::directory_iterator(directory, error)) {
        if (!entry.is_regular_file() || entry.path().extension() != ".toml" || entry.path().stem() == "self") continue;
        try {
            nodes.push_back({entry.path().stem().string(), entry.path(), io_.read(entry.path())});
        } catch (const std::exception& failure) {
            failures.push_back(std::format("{}: {}", entry.path().string(), failure.what()));
        }
    }
    return nodes;
}

std::optional<KnownNodes::Node> KnownNodes::self(std::vector<std::string>& failures) const {
    const auto file = std::filesystem::path{directory} / "self.toml";
    std::error_code error;
    if (!std::filesystem::is_regular_file(file, error)) return std::nullopt;
    try {
        return Node{"self", file, io_.read(file)};
    } catch (const std::exception& failure) {
        failures.push_back(std::format("{}: {}", file.string(), failure.what()));
        return std::nullopt;
    }
}

void KnownNodes::write(std::string_view name, Lattice::Object values) const {
    std::filesystem::create_directories(directory);
    io_.write(std::filesystem::path{directory} / std::format("{}.toml", name), Document{std::move(values)});
}

void KnownNodes::remove(std::string_view name) const {
    std::error_code error;
    std::filesystem::remove(std::filesystem::path{directory} / std::format("{}.toml", name), error);
}

}
