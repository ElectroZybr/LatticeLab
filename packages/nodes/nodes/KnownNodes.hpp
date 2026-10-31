#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <control/Endpoint.hpp>
#include <stdio/Document.hpp>
#include <stdio/IOSubsystem.hpp>

namespace Nodes {

/**
 @brief The nodes this machine knows, kept in `directory` (`user/nodes`).

 One node per machine. `self.key` holds the node's key pair, readable by its owner only; it is
 not configuration. `self.toml` configures this node (`name`, `listen`, `encrypt`); every other
 `<name>.toml` configures the child `Node:<name>`. Keys of a file are exports of its node,
 applied like any configuration; `name` is read before the node is built.
*/
class KnownNodes {
    IOSubsystem& io_;

public:
    const std::string directory = "user/nodes";

    explicit KnownNodes(IOSubsystem& io) : io_(io) {}

    /// The name of this node: `name` of `self.toml`, else the machine's name up to its first dot.
    std::string name(std::vector<std::string>& failures) const;

    /// The key pair from `self.key`; a new one is written there when it is missing.
    Control::Keys keys() const;

    struct Node {
        std::string name;
        std::filesystem::path file;
        Document document;
    };
    /// `self.toml`, when there is one; a file that cannot be read goes to `failures`.
    std::optional<Node> self(std::vector<std::string>& failures) const;
    /// Every other `<name>.toml`; a file that cannot be read goes to `failures` and is skipped.
    std::vector<Node> read(std::vector<std::string>& failures) const;

    void write(std::string_view name, Lattice::Object values) const;
    void remove(std::string_view name) const;
};

}
