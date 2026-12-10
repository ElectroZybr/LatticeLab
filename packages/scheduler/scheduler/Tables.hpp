#pragma once

#include <Lattice/kernel/BasicTable.hpp>
#include <cstdint>
#include <lattice-tools/Exception.hpp>
#include <lattice-tools/TableAPI.hpp>
#include <mutex>
#include <parallel/ProgramTables.hpp>
#include <string>
#include <vector>

namespace Scheduler {

struct ProgramRow {
    std::string program;
    std::string phase;
    std::string placement;
    double predictedUs = 0.0;
    double actualUs = 0.0;
    int64_t replans = 0;

    bool operator==(const ProgramRow&) const = default;
};

struct ModelRow {
    std::string program;
    std::string stage;
    std::string device;
    int64_t rows = 0;
    double us = 0.0;
    int64_t samples = 0;

    bool operator==(const ModelRow&) const = default;
};

/// Read-only таблица управляемых планировщиком программ шага и их текущего статуса/размещения.
class ProgramsTable final : public Lattice::Table {
    using Error = Lattice::Exception<ProgramsTable>;

public:
    ProgramsTable() {
        table_.addColumn<std::string>("program");
        table_.addColumn<std::string>("phase");
        table_.addColumn<std::string>("placement");
        table_.addColumn<double>("predicted_us");
        table_.addColumn<double>("actual_us");
        table_.addColumn<int64_t>("replans");
    }

    void update(std::vector<ProgramRow> rows) {
        std::lock_guard lock(mutex_);
        if (rows == cached_) return;
        cached_ = std::move(rows);
        table_.resize(cached_.size());
        auto colProg = table_.values<std::string>("program");
        auto colPhase = table_.values<std::string>("phase");
        auto colPlace = table_.values<std::string>("placement");
        auto colPred = table_.values<double>("predicted_us");
        auto colAct = table_.values<double>("actual_us");
        auto colRepl = table_.values<int64_t>("replans");
        for (size_t i = 0; i < cached_.size(); ++i) {
            colProg[i] = cached_[i].program;
            colPhase[i] = cached_[i].phase;
            colPlace[i] = cached_[i].placement;
            colPred[i] = cached_[i].predictedUs;
            colAct[i] = cached_[i].actualUs;
            colRepl[i] = cached_[i].replans;
        }
        ++stamp_;
    }

    size_t rows() const noexcept override {
        std::lock_guard lock(mutex_);
        return table_.rows();
    }
    size_t columns() const noexcept override { return 6; }
    Lattice::ColumnView column(size_t index) const override {
        std::lock_guard lock(mutex_);
        return table_.column(index);
    }
    bool columnReadable(size_t index) const override { return index < 6; }
    bool columnEditable(size_t) const override { return false; }
    Lattice::Value cell(size_t col, size_t row) const override {
        std::lock_guard lock(mutex_);
        return table_.cell(col, row);
    }
    Lattice::Array readRows(size_t first, size_t count) const override {
        std::lock_guard lock(mutex_);
        return table_.readRows(first, count);
    }
    bool readBinaryWindow(size_t first, size_t count, std::vector<std::byte>& out, uint64_t& stamp) const override {
        std::lock_guard lock(mutex_);
        return Parallel::detail::writeBasicTableBinaryWindow(table_, stamp_, first, count, out, stamp);
    }
    void resize(size_t) override { throw Error("Scheduler::ProgramsTable is read-only"); }

protected:
    void* mutableElement(size_t, size_t) override { throw Error("Scheduler::ProgramsTable is read-only"); }
    void writeElement(size_t, size_t, const void*) override { throw Error("Scheduler::ProgramsTable is read-only"); }

private:
    mutable std::mutex mutex_;
    Lattice::BasicTable table_;
    std::vector<ProgramRow> cached_;
    uint64_t stamp_ = 1;
};

/// Read-only таблица накопленных замеров стоимости по стадиям и устройствам всех программ.
class ModelTable final : public Lattice::Table {
    using Error = Lattice::Exception<ModelTable>;

public:
    ModelTable() {
        table_.addColumn<std::string>("program");
        table_.addColumn<std::string>("stage");
        table_.addColumn<std::string>("device");
        table_.addColumn<int64_t>("rows");
        table_.addColumn<double>("us");
        table_.addColumn<int64_t>("samples");
    }

    void update(std::vector<ModelRow> rows) {
        std::lock_guard lock(mutex_);
        if (rows == cached_) return;
        cached_ = std::move(rows);
        table_.resize(cached_.size());
        auto colProg = table_.values<std::string>("program");
        auto colStage = table_.values<std::string>("stage");
        auto colDev = table_.values<std::string>("device");
        auto colRows = table_.values<int64_t>("rows");
        auto colUs = table_.values<double>("us");
        auto colSamp = table_.values<int64_t>("samples");
        for (size_t i = 0; i < cached_.size(); ++i) {
            colProg[i] = cached_[i].program;
            colStage[i] = cached_[i].stage;
            colDev[i] = cached_[i].device;
            colRows[i] = cached_[i].rows;
            colUs[i] = cached_[i].us;
            colSamp[i] = cached_[i].samples;
        }
        ++stamp_;
    }

    size_t rows() const noexcept override {
        std::lock_guard lock(mutex_);
        return table_.rows();
    }
    size_t columns() const noexcept override { return 6; }
    Lattice::ColumnView column(size_t index) const override {
        std::lock_guard lock(mutex_);
        return table_.column(index);
    }
    bool columnReadable(size_t index) const override { return index < 6; }
    bool columnEditable(size_t) const override { return false; }
    Lattice::Value cell(size_t col, size_t row) const override {
        std::lock_guard lock(mutex_);
        return table_.cell(col, row);
    }
    Lattice::Array readRows(size_t first, size_t count) const override {
        std::lock_guard lock(mutex_);
        return table_.readRows(first, count);
    }
    bool readBinaryWindow(size_t first, size_t count, std::vector<std::byte>& out, uint64_t& stamp) const override {
        std::lock_guard lock(mutex_);
        return Parallel::detail::writeBasicTableBinaryWindow(table_, stamp_, first, count, out, stamp);
    }
    void resize(size_t) override { throw Error("Scheduler::ModelTable is read-only"); }

protected:
    void* mutableElement(size_t, size_t) override { throw Error("Scheduler::ModelTable is read-only"); }
    void writeElement(size_t, size_t, const void*) override { throw Error("Scheduler::ModelTable is read-only"); }

private:
    mutable std::mutex mutex_;
    Lattice::BasicTable table_;
    std::vector<ModelRow> cached_;
    uint64_t stamp_ = 1;
};

} // namespace Scheduler
