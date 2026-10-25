#pragma once

#include <string>
#include <string_view>
#include <unordered_map>

#include <Lattice/kernel/Value.hpp>


class Document {
public:
    Document() = default;

    explicit Document(Lattice::Object root)
        : root_(std::move(root)) {}

    const Lattice::Value* get(std::string_view key) const {
        auto it = root_.find(std::string(key));

        if (it == root_.end())
            return nullptr;

        return &it->second;
    }

    Lattice::Value* get(std::string_view key) {
        auto it = root_.find(std::string(key));

        if (it == root_.end())
            return nullptr;

        return &it->second;
    }

    const Lattice::Value* section(std::string_view name) const {
        return get(name);
    }

    const Lattice::Object& root() const {
        return root_;
    }

    Lattice::Object& root() {
        return root_;
    }

    /// Where a key was written, by its dotted path ("ClassicMD.space.shape"): "line:column".
    /// Filled by parsers that know positions; empty for documents built in code.
    std::unordered_map<std::string, std::string> locations;

    std::string location(const std::string& path) const {
        const auto found = locations.find(path);
        return found == locations.end() ? std::string{} : found->second;
    }

private:
    Lattice::Object root_;
};