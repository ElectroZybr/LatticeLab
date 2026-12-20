#pragma once

#include <Lattice/kernel/ExportsView.hpp>
#include <Lattice/kernel/StatusView.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <exception>
#include <lattice-tools/Value.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Wgui {

// A refused request; converted to JSON at the protocol transport boundary.
struct Failure final : std::exception {
    std::string code;
    std::string message;
    size_t begin = 0;
    size_t end = 0;
    std::vector<std::string> expected;
    bool hasRejectionDetails = false;

    Failure(std::string code, std::string message) : code(std::move(code)), message(std::move(message)) {}
    Failure(std::string code, std::string message, size_t begin, size_t end, std::vector<std::string> expected)
        : code(std::move(code)), message(std::move(message)), begin(begin), end(end), expected(std::move(expected)),
          hasRejectionDetails(true) {}
    const char* what() const noexcept override { return message.c_str(); }
};

// Converts `input` to the type of `shape`, as a param or action argument expects it; empty when it does not fit.
std::optional<Lattice::Value> coerceValue(const Lattice::Value& input, const Lattice::Value& shape);

std::string_view typeName(const Lattice::Value& value);

// The runtime as structured data for clients. Host thread only.
class Inspector final {
public:
    Inspector(Lattice::ExportsView exports, Lattice::TreeView tree, Lattice::StatusView statuses, Lattice::NodeId root);

    Lattice::Value tree() const;
    Lattice::Value pending() const;
    Lattice::Value node(Lattice::NodeId id) const;
    std::optional<Lattice::Value> value(Lattice::ExportId id) const;
    /// The export it follows, `{"name", "broken"}`, or nullopt (ExportsView::link).
    std::optional<Lattice::Value> link(Lattice::ExportId id) const;
    void set(Lattice::ExportId id, const Lattice::Value& value) const;
    void setLocked(Lattice::ExportId id, bool locked) const;
    void reset(Lattice::ExportId id) const;
    Lattice::Value invoke(Lattice::ExportId id, const Lattice::Array& arguments) const;
    /// A window of a table export (`obj.table("name", ...)`): `{total, first, rows, types}`, cells as values.
    Lattice::Value rows(Lattice::ExportId id, int64_t first, int64_t count) const;
    /// One cell of a table export from a value in the form the cell has now.
    void setCell(Lattice::ExportId id, int64_t row, const std::string& column, const Lattice::Value& value) const;

private:
    Lattice::ExportsView exports_;
    Lattice::TreeView tree_;
    Lattice::StatusView statuses_;
    Lattice::NodeId root_;

    Lattice::Value describe(Lattice::ExportId id) const;
    Lattice::ResolvedExport resolve(Lattice::ExportId id) const;
    /// The action `name` the node owns, or InvalidExportId.
    Lattice::ExportId ownedAction(Lattice::NodeId id, std::string_view name) const;
    /// The first value an action emits (empty StringPtr when none): table actions run where the table's exports run.
    Lattice::Value call(Lattice::ExportId id, std::vector<Lattice::Value> arguments) const;
    /// `{columns, actions}` of a table node, or null (empty StringPtr).
    Lattice::Value describeTable(Lattice::ExportId id) const;
    /// Structured unit description from `/Units` by convention, or symbol fallback badge, or null (empty StringPtr).
    Lattice::Value describeUnit(uint16_t id) const;
};

} // namespace Wgui
