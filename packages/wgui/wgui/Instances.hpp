#pragma once

#include <Lattice/kernel/ExportsView.hpp>
#include <Lattice/kernel/Mutations.hpp>
#include <Lattice/kernel/NodeViews.hpp>
#include <Lattice/kernel/StatusView.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <algorithm>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>

namespace Wgui {

struct Runtime {
    Lattice::TreeView tree;
    Lattice::ExportsView exports;
    Lattice::StatusView statuses;
    Lattice::TreeControl control;
    Lattice::MutationsView mutations;
};

// Children of the Wgui node that the interface opens and closes: panels and windows. Host thread only.
class Instances final {
public:
    Instances(Runtime rt, Lattice::NodeId owner) : rt_(std::move(rt)), owner_(owner) {}

    nlohmann::json list(std::string_view type) const; // [{name, params...}]
    void add(std::string_view type, const std::string& name) const;
    // One child of every catalog implementation of `API` that has none yet, named after its canonical blueprint.
    template<class API>
    void addEach(std::string_view type) const {
        for (const auto bpId : rt_.control.implementationIds<API>()) {
            const auto name = rt_.control.blueprintName(bpId);
            if (name && !has(type, *name)) rt_.control.add(owner_, bpId, *name);
        }
    }
    // Whether every catalog implementation of `API` has its child.
    template<class API>
    bool hasEach(std::string_view type) const {
        return std::ranges::all_of(rt_.control.implementationIds<API>(), [&](Lattice::BlueprintId bpId) {
            const auto name = rt_.control.blueprintName(bpId);
            return name && has(type, *name);
        });
    }
    // A child built from a catalog implementation.
    void addImplementation(std::string_view blueprint, const std::string& name) const;
    void addImplementation(Lattice::BlueprintId blueprint, const std::string& name) const {
        rt_.control.add(owner_, blueprint, name);
    }
    // The object of a child as `API`; null while it is not built.
    template<class API>
    API* object(std::string_view type, const std::string& name) const {
        const auto node = child(type, name);
        return node ? rt_.control.resolve<API>(*node).get() : nullptr;
    }
    void remove(std::string_view type, const std::string& name) const;
    void set(std::string_view type, const std::string& name, const nlohmann::json& params) const;
    bool has(std::string_view type, const std::string& name) const { return child(type, name).has_value(); }
    // The children of a child, e.g. of a panel; none while it is not there.
    std::optional<Instances> under(std::string_view type, const std::string& name) const;
    Lattice::NodeId id() const noexcept { return owner_; }
    std::optional<Lattice::NodeId> child(std::string_view type, std::string_view name) const;

    static std::string implShortName(std::string_view full) {
        const auto colon = full.rfind("::");
        return std::string{colon == std::string_view::npos ? full : full.substr(colon + 2)};
    }

private:
    Runtime rt_;
    Lattice::NodeId owner_;
};

} // namespace Wgui
