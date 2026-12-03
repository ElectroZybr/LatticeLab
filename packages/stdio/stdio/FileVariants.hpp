#pragma once

#include "Document.hpp"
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
    struct Editing {
        std::function<Document()> capture;
        std::function<int64_t()> changes;
    };

    FileVariants(std::string name, std::vector<std::string> extensions, Receiver receive, Editing editing = {})
        : name(std::move(name)), extensions(std::move(extensions)), receive_(std::move(receive)),
          editing_(std::move(editing)) {}

    std::string name;                    ///< Choice name on the parent node.
    std::vector<std::string> extensions; ///< File extensions including the dot, for example `.css`.

    /// Deliver the path and publish it only after the receiver accepts it.
    Lattice::ParamResult select(const std::filesystem::path& file) {
        if (auto result = receive_(file); !result) return result;
        selected_ = file;
        return {};
    }

    const std::filesystem::path& selected() const noexcept { return selected_; }
    bool editable() const noexcept { return bool(editing_.capture); }
    int64_t changes() const { return editing_.changes ? editing_.changes() : 0; }
    Document capture() const { return editing_.capture(); }

private:
    Receiver receive_;
    Editing editing_;
    std::filesystem::path selected_;
};
