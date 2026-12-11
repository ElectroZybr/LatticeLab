#pragma once
#include "ParserAPI.hpp"

/// Standalone C++ parser; has no builder/configure/registration hooks.
class TsvParser final : public ParserAPI {
public:
    std::string_view extension() const override { return ".tsv"; }

    Lattice::Document parseFile(const std::filesystem::path& path) const override;
};
