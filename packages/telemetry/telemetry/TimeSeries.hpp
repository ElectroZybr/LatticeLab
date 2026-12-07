#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

#include <lattice-tools/TableAPI.hpp>

namespace Telemetry {

/// One 1D observation on an arbitrary X scale (time, simulation time, step, index, or any numeric parameter).
struct Sample {
    double x = 0.0;
    double y = 0.0;
};

/// Summary statistics over the currently retained window of a TimeSeries.
struct Stats {
    uint64_t count = 0;
    double last = 0.0;
    double min = 0.0;
    double max = 0.0;
    double avg = 0.0;
    double rate = 0.0;
};

/// Fixed-capacity SoA ring buffer of 1D (x, y) samples with cached summary statistics and min-max downsampling.
class TimeSeries {
public:
    explicit TimeSeries(size_t capacity = 4096);

    void push(double x, double y);
    void clear();
    void setCapacity(size_t capacity);
    void setX(size_t index, double x);
    void setY(size_t index, double y);

    size_t size() const noexcept { return size_; }
    size_t capacity() const noexcept { return capacity_; }
    size_t head() const noexcept { return head_; }
    uint64_t stamp() const noexcept { return stamp_; }
    Sample at(size_t index) const;
    Sample rawAt(size_t slot) const;
    void setRawX(size_t slot, double x);
    void setRawY(size_t slot, double y);
    const double* rawX() const noexcept { return x_.data(); }
    const double* rawY() const noexcept { return y_.data(); }
    const Stats& stats() const noexcept;
    Stats& mutableStats() noexcept { return stats_; }

    /// Downsample the retained series to at most `maxPoints` samples using min-max bucketing
    /// so spikes and endpoints are preserved.
    void downsample(size_t maxPoints, std::vector<Sample>& out) const;

private:
    size_t physical(size_t logical) const noexcept { return (head_ + logical) % capacity_; }
    void recomputeStats() const noexcept;

    std::vector<double> x_;
    std::vector<double> y_;
    size_t capacity_ = 0;
    size_t head_ = 0;
    size_t size_ = 0;
    uint64_t stamp_ = 0;
    double lastX_ = 0.0;
    mutable Stats stats_{};
    mutable bool statsDirty_ = false;
};

/// Lattice::Table view over a TimeSeries (columns `x` and `y` as f64) with 8-byte-aligned binary snapshots.
class TimeSeriesTable final : public Lattice::Table {
public:
    explicit TimeSeriesTable(TimeSeries& series) noexcept : series_(series) {}

    size_t rows() const noexcept override { return series_.size(); }
    size_t columns() const noexcept override { return 2; }
    Lattice::ColumnView column(size_t index) const override;
    void resize(size_t rows) override;
    bool columnReadable(size_t index) const override { return index < 2; }
    bool columnEditable(size_t index) const override { return index < 2; }
    Lattice::Value cell(size_t column, size_t row) const override;
    bool readBinaryWindow(size_t first, size_t count, std::vector<std::byte>& out, uint64_t& stamp) const override;

protected:
    void* mutableElement(size_t column, size_t row) override;
    void writeElement(size_t column, size_t row, const void* value) override;

private:
    TimeSeries& series_;
};

} // namespace Telemetry
