#pragma once

#include <cstdint>
#include <mutex>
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

/// Потокобезопасное хранилище снимка строк без зависимостей от `Lattice::Table`.
template<class Row>
class TableStore {
public:
    void update(std::vector<Row> rows) {
        std::lock_guard lock(mutex_);
        if (rows == rows_) return;
        rows_ = std::move(rows);
        ++stamp_;
    }

    size_t size() const noexcept {
        std::lock_guard lock(mutex_);
        return rows_.size();
    }

    std::vector<Row> snapshot() const {
        std::lock_guard lock(mutex_);
        return rows_;
    }

    std::unique_lock<std::mutex> lock() const { return std::unique_lock(mutex_); }
    const std::vector<Row>& entriesUnlocked() const noexcept { return rows_; }
    uint64_t stampUnlocked() const noexcept { return stamp_; }

private:
    mutable std::mutex mutex_;
    std::vector<Row> rows_;
    uint64_t stamp_ = 1;
};

using ProgramsTable = TableStore<ProgramRow>;
using ModelTable = TableStore<ModelRow>;

} // namespace Scheduler
