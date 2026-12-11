#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <control/Endpoint.hpp>
#include <lattice-tools/Document.hpp>

namespace Nodes {

/**
 @brief The nodes this machine knows, kept in `directory` (`user/nodes`).

 One node per machine by default; another instance of the branch keeps its own directory, so that
 several programs of one machine are separate nodes. `self.key` holds the node's key pair, readable by its owner only;
 it is not configuration. `self.toml` configures this node (`name`, `listen`, `encrypt`); every other
 `<name>.toml` configures the child `Node:<name>`. Keys of a file are exports of its node,
 applied like any configuration; `name` is read before the node is built.
*/
class KnownNodes {
    Lattice::DocumentIO& io_;

public:
    /// `user/nodes` for the node of the machine, `user/nodes/<instance>` for another instance.
    const std::string directory;
    /// Where a new node listens: the node of the machine on one fixed port; another instance on any
    /// free one — its beacon tells where.
    const std::string defaultListen;
    /// A new node's name; empty — the machine's.
    const std::string defaultName;

    static constexpr std::string_view MachineListen = "tcp://*:7401";

    explicit KnownNodes(Lattice::DocumentIO& io, std::string directory = "user/nodes",
                        std::string defaultListen = std::string{MachineListen}, std::string defaultName = {})
        : io_(io), directory(std::move(directory)), defaultListen(std::move(defaultListen)),
          defaultName(std::move(defaultName)) {}

    /// The name of this node: `name` of `self.toml`, else defaultName, else the machine's name up to
    /// its first dot.
    std::string name(std::vector<std::string>& failures) const;

    /// Ready before anything uses the node: the key pair, and `name` and `listen` written into
    /// `self.toml` when missing there. What cannot be read or written goes to `failures`.
    void prepare(std::vector<std::string>& failures) const;

    /// The key pair from `self.key`; a new one is written there when it is missing.
    Control::Keys keys() const;

    struct Node {
        std::string name;
        std::filesystem::path file;
        Lattice::Document document;
    };
    /// `self.toml`, when there is one; a file that cannot be read goes to `failures`.
    std::optional<Node> self(std::vector<std::string>& failures) const;
    /// Every other `<name>.toml`; a file that cannot be read goes to `failures` and is skipped.
    std::vector<Node> read(std::vector<std::string>& failures) const;

    void write(std::string_view name, Lattice::Object values) const;
    /// The file of the node with `key` gets `address`; false when no file holds the key.
    bool relocate(const std::string& key, const std::string& address, std::vector<std::string>& failures) const;
    void remove(std::string_view name) const;
};

}
