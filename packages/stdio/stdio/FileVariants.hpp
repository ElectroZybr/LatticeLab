#pragma once

#include <filesystem>
#include <functional>
#include <lattice-tools/Param.hpp>
#include <string>
#include <utility>
#include <vector>

/// Declared as a child of the node that owns the generated choice.
class FileVariants {
public:
    using Receiver = std::function<Lattice::ParamResult(const std::filesystem::path&)>;

    FileVariants(std::string name, std::vector<std::string> extensions, Receiver receive)
        : name(std::move(name)), extensions(std::move(extensions)), receive_(std::move(receive)) {}

    std::string name;                    ///< Choice name on the parent node.
    std::vector<std::string> extensions; ///< File extensions including the dot, for example `.css`.

    /// Deliver the path and publish it only after the receiver accepts it.
    Lattice::ParamResult select(const std::filesystem::path& file) {
        if (auto result = receive_(file); !result) return result;
        selected_ = file;
        return {};
    }

    const std::filesystem::path& selected() const noexcept { return selected_; }

private:
    Receiver receive_;
    std::filesystem::path selected_;
};
