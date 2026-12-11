#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <Lattice/kernel/Consts.hpp>
#include <Lattice/kernel/ExportsView.hpp>
#include <Lattice/kernel/Revision.hpp>
#include <Lattice/kernel/Status.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <lattice-tools/Param.hpp>
#include <lattice-tools/TableAPI.hpp>
#include <lattice-tools/Value.hpp>

#include "Engine.hpp"

namespace Units {

/// Typed Lattice::Table that bumps a version counter on every resize or cell write.
class ObservedTable final : public Lattice::Table {
public:
    template<typename T>
    void addColumn(std::string name);
    template<typename T>
    const std::vector<T>& columnValues(size_t col) const;

    size_t rows() const noexcept override { return rows_; }
    size_t columns() const noexcept override { return columns_.size(); }
    Lattice::ColumnView column(size_t index) const override;
    void resize(size_t rows) override;
    uint64_t version() const noexcept { return version_; }

protected:
    void* mutableElement(size_t column, size_t row) override;
    void written(size_t, size_t) override { ++version_; }

private:
    struct Column {
        std::string name;
        Lattice::TableType type;
        std::variant<std::vector<std::string>, std::vector<double>, std::vector<int64_t>> data;
    };
    size_t rows_ = 0;
    uint64_t version_ = 1;
    std::vector<Column> columns_;
};

/// Active display unit preferences per dimension, selected via Serialization `[Units.system]`.
struct DisplaySystem {
    struct Entry {
        std::string_view name;
        std::string DisplaySystem::* field;
    };

    std::string length = "m", time = "s", mass = "kg", temperature = "K";
    std::string energy = "J", force = "N", pressure = "Pa", velocity = "m/s";
    std::string power = "W", frequency = "Hz", angle = "rad", data = "B";
    uint64_t version = 1;

    static const std::vector<Entry>& fields();
    Lattice::ParamResult assign(std::string DisplaySystem::* field, const std::string& value);
};

/// Coordinates /Units tables (prefixes, units), DisplaySystem, and kernel-interned export units.
class Manager {
public:
    Lattice::Status status;

    Manager(ObservedTable* prefixes, ObservedTable* units, DisplaySystem* system) noexcept
        : prefixes_(prefixes), units_(units), system_(system) {}
    ~Manager();

    void attach(::ExportsView exports, Lattice::TreeView tree);
    void detach();
    void maintain() { syncIfStale(); }
    void sync();
    int64_t revision() const noexcept { return revision_; }
    Lattice::Revision revisionMark;

    std::optional<Lattice::Object> describe(int64_t kernelUnitId);
    int64_t resolve(const std::string& expr);
    int64_t divide(int64_t numKernelId, int64_t denKernelId);
    double convert(double value, const std::string& from, const std::string& to);

private:
    uint64_t combinedVersion() const noexcept;
    void syncIfStale();

    ::ExportsView exports_;
    Lattice::TreeView tree_;
    uint64_t buildObserver_ = 0;

    ObservedTable* prefixes_ = nullptr;
    ObservedTable* units_ = nullptr;
    DisplaySystem* system_ = nullptr;
    Engine engine_;
    std::map<Dimension, UnitId> systemPrefs_;
    uint64_t lastVersion_ = 0;
    uint16_t lastUnitCount_ = 0;
    int64_t revision_ = 0;
};

} // namespace Units
