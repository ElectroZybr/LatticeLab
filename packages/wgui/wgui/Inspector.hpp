#pragma once

#include <Lattice/kernel/NodeViews.hpp>
#include <Lattice/kernel/StatusView.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <exception>
#include <nlohmann/json.hpp>
#include <string>

namespace Wgui {

// A refused request; `error` goes to the client as it is.
struct Failure final : std::exception {
    nlohmann::json error;
    explicit Failure(nlohmann::json details) : error(std::move(details)) {}
    const char* what() const noexcept override { return "request refused"; }
};

// The runtime as structured data for the panels. Host thread only.
class Inspector final {
public:
    Inspector(ExportsView exports, Lattice::TreeView tree, Lattice::StatusView statuses, Lattice::NodeId root);

    nlohmann::json tree() const;
    nlohmann::json pending() const;
    nlohmann::json node(Lattice::NodeId id) const;
    nlohmann::json value(Lattice::ExportId id) const;
    /// The export it follows, `{"name", "broken"}`, or null (ExportsView::link).
    nlohmann::json link(Lattice::ExportId id) const;
    void set(Lattice::ExportId id, const nlohmann::json& value) const;
    void reset(Lattice::ExportId id) const;
    nlohmann::json invoke(Lattice::ExportId id, const nlohmann::json& arguments) const;

private:
    ExportsView exports_;
    Lattice::TreeView tree_;
    Lattice::StatusView statuses_;
    Lattice::NodeId root_;

    nlohmann::json describe(Lattice::ExportId id) const;
    Lattice::ResolvedExport resolve(Lattice::ExportId id) const;
};

}
