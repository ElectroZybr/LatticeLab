#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <Lattice/kernel/Consts.hpp>
#include <Lattice/kernel/ExportsView.hpp>
#include <Lattice/kernel/Revision.hpp>
#include <Lattice/kernel/Status.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <lattice-tools/BasicTable.hpp>
#include <lattice-tools/Param.hpp>
#include <lattice-tools/Value.hpp>

#include "Engine.hpp"

namespace Units {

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

    explicit Manager(DisplaySystem* system) noexcept;
    Manager(Lattice::BasicTable* prefixes, Lattice::BasicTable* units, DisplaySystem* system) noexcept
        : prefixes_(prefixes), units_(units), system_(system) {}
    ~Manager();

    Lattice::BasicTable& prefixes() noexcept { return *prefixes_; }
    Lattice::BasicTable& units() noexcept { return *units_; }

    void attach(Lattice::ExportsView exports, Lattice::TreeView tree);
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

    Lattice::ExportsView exports_;
    Lattice::TreeView tree_;
    uint64_t buildObserver_ = 0;

    Lattice::BasicTable ownedPrefixes_;
    Lattice::BasicTable ownedUnits_;
    Lattice::BasicTable* prefixes_ = nullptr;
    Lattice::BasicTable* units_ = nullptr;
    DisplaySystem* system_ = nullptr;
    Engine engine_;
    std::map<Dimension, UnitId> systemPrefs_;
    uint64_t lastVersion_ = 0;
    uint16_t lastUnitCount_ = 0;
    int64_t revision_ = 0;
};

} // namespace Units
