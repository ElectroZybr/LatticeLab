#pragma once
#include "ParserAPI.hpp"

/// Standalone C++ parser; has no builder/configure/registration hooks.
class TomlParser final : public ParserAPI {
public:
    std::string_view extension() const override { return ".toml"; }

    Lattice::Document parseFile(const std::filesystem::path& path) const override;
    void writeFile(const std::filesystem::path& path, const Lattice::Document& document) const override;
};
