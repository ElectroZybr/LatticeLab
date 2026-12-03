#pragma once

#include <Lattice/kernel/NodeSystem.hpp>
#include <Lattice/kernel/NodeViews.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>

namespace Wgui {

// Children of the Wgui node that the interface opens and closes: panels and windows. Host thread only.
class Instances final {
public:
    Instances(Lattice::NodeSystem& nodes, Lattice::NodeId owner)
        : nodes_(nodes), exports_(nodes), tree_(nodes), owner_(owner) {}

    nlohmann::json list(std::string_view type) const; // [{name, params...}]
    void add(std::string_view type, const std::string& name) const;
    // One child of every catalog implementation of `api` that has none yet, named after its package.
    void addEach(std::string_view type, Lattice::BlueprintId api) const;
    // Whether every catalog implementation of `api` has its child.
    bool hasEach(std::string_view type, Lattice::BlueprintId api) const;
    // A child built from a catalog implementation.
    void addImplementation(Lattice::BlueprintId implementation, const std::string& name) const;
    // The object of a child as `api`; null while it is not built.
    void* object(std::string_view type, const std::string& name, Lattice::BlueprintId api) const;
    void remove(std::string_view type, const std::string& name) const;
    void set(std::string_view type, const std::string& name, const nlohmann::json& params) const;
    bool has(std::string_view type, const std::string& name) const { return child(type, name).has_value(); }
    // The children of a child, e.g. of a panel; none while it is not there.
    std::optional<Instances> under(std::string_view type, const std::string& name) const;
    Lattice::NodeId id() const noexcept { return owner_; }
    std::optional<Lattice::NodeId> child(std::string_view type, std::string_view name) const;

private:
    Lattice::NodeSystem& nodes_;
    ExportsView exports_;
    Lattice::TreeView tree_;
    Lattice::NodeId owner_;
};

}
