#pragma once
#include "Document.hpp"
#include "ParserAPI.hpp"

/// Standalone C++ parser; has no builder/configure/registration hooks.
class JsonParser final : public ParserAPI {
public:
    std::string_view extension() const override { return ".json"; }

    Document parseFile(const std::filesystem::path& path) const override;
    void writeFile(const std::filesystem::path& path, const Document& document) const override;
};
