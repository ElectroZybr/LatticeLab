#pragma once

#include <Lattice/kernel/ExportsView.hpp>
#include <Lattice/kernel/StatusView.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <exception>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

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
    void setLocked(Lattice::ExportId id, bool locked) const;
    void reset(Lattice::ExportId id) const;
    nlohmann::json invoke(Lattice::ExportId id, const nlohmann::json& arguments) const;
    /// A window of a table node (Lattice::exportTable): `{total, rows}`, cells as values.
    nlohmann::json rows(Lattice::NodeId id, int64_t first, int64_t count) const;
    /// One cell of a table node from a value in the form the cell has now.
    void setCell(Lattice::NodeId id, int64_t row, const std::string& column, const nlohmann::json& value) const;

private:
    ExportsView exports_;
    Lattice::TreeView tree_;
    Lattice::StatusView statuses_;
    Lattice::NodeId root_;

    nlohmann::json describe(Lattice::ExportId id) const;
    Lattice::ResolvedExport resolve(Lattice::ExportId id) const;
    /// The action `name` the node owns, or InvalidExportId.
    Lattice::ExportId ownedAction(Lattice::NodeId id, std::string_view name) const;
    /// The first value an action emits (null when none): table actions run where the table's exports run.
    Lattice::Value call(Lattice::ExportId id, std::vector<Lattice::Value> arguments) const;
    /// `{columns, actions}` of a table node, or null.
    nlohmann::json table(Lattice::NodeId id) const;
    /// Structured unit description from `/Units` by convention, or symbol fallback badge.
    nlohmann::json describeUnit(uint16_t id) const;
};

}
