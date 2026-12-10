#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <Lattice/kernel/Consts.hpp>
#include <Lattice/kernel/Exports.hpp>
#include <Lattice/kernel/NodeViews.hpp>
#include <Lattice/kernel/StatusView.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <lattice-tools/Param.hpp>

#include "Sink.hpp"
#include "StepQueue.hpp"
#include "TimeSeries.hpp"

namespace Telemetry {

/// Resolved reference to a scalar export, a vector component (`.x/.y/.z/.w`), or a node Status (`status:/...`).
struct SourceBinding {
    enum class Kind : uint8_t { None, Param, StatusLatency, StatusState };

    Kind kind = Kind::None;
    Lattice::ExportId exportId = Lattice::InvalidExportId;
    Lattice::NodeId nodeId = Lattice::InvalidNodeId;
    uint64_t nodeGeneration = 0;
    int component = -1; // -1: scalar, 0..3: x/y/z/w
    std::string rawPath;

    bool bound() const noexcept { return kind != Kind::None; }
};

/// Observes a single 1D source (any numeric export, vector component, node status, or StepQueue)
/// into a bounded TimeSeries without the source knowing about Telemetry.
class Channel {
public:
    std::string source;
    std::string xSource;
    std::string xScale = "time";   // "time" | "index" (used when xSource is empty)
    std::string mode = "periodic"; // "periodic" | "on_change" | "step"
    double periodMs = 16.0;
    int64_t capacity = 4096;
    bool enabled = true;
    Lattice::Status status;

    Channel();
    ~Channel();
    Channel(const Channel&) = delete;
    Channel& operator=(const Channel&) = delete;

    void attach(::ExportsView exports, Lattice::TreeView tree, Lattice::StatusView statuses, Lattice::NodeId root);
    void detach();
    void tick();
    void clear();
    void exportFile(const std::filesystem::path& path) const;
    void setSinks(std::vector<SinkAPI*> sinks) { sinks_ = std::move(sinks); }

    Lattice::ParamResult setSource(const std::string& path);
    Lattice::ParamResult setXSource(const std::string& path);
    Lattice::ParamResult setXScale(const std::string& scale);
    Lattice::ParamResult setMode(const std::string& next);
    Lattice::ParamResult setPeriodMs(const double& ms);
    Lattice::ParamResult setCapacity(const int64_t& next);

    bool connected() const noexcept;
    uint16_t xUnit() const noexcept { return xUnit_; }
    uint16_t yUnit() const noexcept { return yUnit_; }
    uint16_t rateUnit() const noexcept { return rateUnit_; }
    void setOwner(Lattice::NodeId owner) noexcept { owner_ = owner; }
    const TimeSeries& series() const noexcept { return series_; }
    TimeSeries& series() noexcept { return series_; }
    StepQueue& stepQueue() noexcept { return stepQueue_; }
    const StepQueue& stepQueue() const noexcept { return stepQueue_; }
    std::shared_ptr<Lattice::Table> table() const noexcept { return table_; }

private:
    using Clock = std::chrono::steady_clock;

    void resolveBindings();
    void updateStatus();
    void updateUnits();
    bool unitsStale() const noexcept;
    Lattice::NodeId findUnitsNode() const;
    uint16_t resolveUnit(std::string_view expr) const;
    uint16_t divideUnit(uint16_t y, uint16_t x) const;
    SourceBinding resolveSpec(std::string_view spec) const;
    std::optional<double> readBinding(const SourceBinding& binding) const;
    double readX();
    void recordSample(double x, double y);
    void onParamChange(Lattice::ExportId id, Lattice::ParamChange change);
    void onStatusChange(Lattice::NodeId id);

    ::ExportsView exports_;
    Lattice::TreeView tree_;
    Lattice::StatusView statuses_;
    Lattice::NodeId root_ = Lattice::InvalidNodeId;
    Lattice::NodeId owner_ = Lattice::InvalidNodeId;
    uint64_t paramObserver_ = 0;
    uint64_t statusObserver_ = 0;
    uint64_t buildObserver_ = 0;

    SourceBinding yBinding_;
    SourceBinding xBinding_;
    uint16_t xUnit_ = 0;
    uint16_t yUnit_ = 0;
    uint16_t rateUnit_ = 0;
    TimeSeries series_;
    StepQueue stepQueue_;
    std::shared_ptr<TimeSeriesTable> table_;
    std::vector<SinkAPI*> sinks_;

    Clock::time_point startTime_ = Clock::now();
    Clock::time_point lastSample_{};
    bool hasSampled_ = false;
    uint64_t indexCounter_ = 0;
};

} // namespace Telemetry
