#include "TimeSeries.hpp"

#include <algorithm>
#include <cmath>

#include <lattice-tools/Exception.hpp>

namespace Telemetry {
namespace {
using Error = Lattice::Exception<TimeSeries>;
} // namespace

TimeSeries::TimeSeries(size_t capacity) { setCapacity(capacity); }

void TimeSeries::setCapacity(size_t capacity) {
    if (capacity == 0) throw Error("TimeSeries capacity must be positive");
    if (capacity == capacity_) return;

    std::vector<double> nextX(capacity);
    std::vector<double> nextY(capacity);
    const size_t keep = std::min(size_, capacity);
    const size_t skip = size_ - keep;
    for (size_t i = 0; i < keep; ++i) {
        const size_t idx = physical(skip + i);
        nextX[i] = x_[idx];
        nextY[i] = y_[idx];
    }
    x_ = std::move(nextX);
    y_ = std::move(nextY);
    capacity_ = capacity;
    head_ = 0;
    size_ = keep;
    statsDirty_ = true;
    ++stamp_;
}

void TimeSeries::push(double x, double y) {
    if (stats_.count > 0) {
        const double dx = x - lastX_;
        stats_.rate = (std::isfinite(dx) && dx != 0.0) ? ((y - stats_.last) / dx) : 0.0;
    } else {
        stats_.rate = 0.0;
    }
    const size_t slot = (size_ < capacity_) ? ((head_ + size_) % capacity_) : head_;
    if (size_ < capacity_)
        ++size_;
    else
        head_ = (head_ + 1) % capacity_;

    x_[slot] = x;
    y_[slot] = y;
    lastX_ = x;
    stats_.last = y;
    ++stats_.count;
    statsDirty_ = true;
    ++stamp_;
}

void TimeSeries::clear() {
    head_ = 0;
    size_ = 0;
    lastX_ = 0.0;
    stats_ = {};
    statsDirty_ = false;
    ++stamp_;
}

void TimeSeries::setX(size_t index, double x) {
    if (index >= size_) throw Error("Sample index {} is out of range [0, {})", index, size_);
    x_[physical(index)] = x;
    if (index + 1 == size_) lastX_ = x;
    ++stamp_;
}

void TimeSeries::setY(size_t index, double y) {
    if (index >= size_) throw Error("Sample index {} is out of range [0, {})", index, size_);
    y_[physical(index)] = y;
    if (index + 1 == size_) stats_.last = y;
    statsDirty_ = true;
    ++stamp_;
}

Sample TimeSeries::at(size_t index) const {
    if (index >= size_) throw Error("Sample index {} is out of range [0, {})", index, size_);
    const size_t idx = physical(index);
    return {x_[idx], y_[idx]};
}

Sample TimeSeries::rawAt(size_t slot) const {
    if (slot >= size_) throw Error("Slot index {} is out of range [0, {})", slot, size_);
    return {x_[slot], y_[slot]};
}

void TimeSeries::setRawX(size_t slot, double x) {
    if (slot >= size_) throw Error("Slot index {} is out of range [0, {})", slot, size_);
    x_[slot] = x;
    if (slot == physical(size_ - 1)) lastX_ = x;
    ++stamp_;
}

void TimeSeries::setRawY(size_t slot, double y) {
    if (slot >= size_) throw Error("Slot index {} is out of range [0, {})", slot, size_);
    y_[slot] = y;
    if (slot == physical(size_ - 1)) stats_.last = y;
    statsDirty_ = true;
    ++stamp_;
}

const Stats& TimeSeries::stats() const noexcept {
    if (statsDirty_) recomputeStats();
    return stats_;
}

void TimeSeries::recomputeStats() const noexcept {
    statsDirty_ = false;
    if (size_ == 0) {
        stats_.last = 0.0;
        stats_.min = 0.0;
        stats_.max = 0.0;
        stats_.avg = 0.0;
        return;
    }
    double minV = std::numeric_limits<double>::infinity();
    double maxV = -std::numeric_limits<double>::infinity();
    double sum = 0.0;
    for (size_t i = 0; i < size_; ++i) {
        const double v = y_[physical(i)];
        if (v < minV) minV = v;
        if (v > maxV) maxV = v;
        sum += v;
    }
    stats_.min = minV;
    stats_.max = maxV;
    stats_.avg = sum / static_cast<double>(size_);
}

void TimeSeries::downsample(size_t maxPoints, std::vector<Sample>& out) const {
    out.clear();
    if (size_ == 0 || maxPoints == 0) return;
    if (size_ <= maxPoints) {
        out.reserve(size_);
        for (size_t i = 0; i < size_; ++i) out.push_back(at(i));
        return;
    }
    if (maxPoints == 1) {
        out.push_back(at(size_ - 1));
        return;
    }

    const size_t buckets = std::max<size_t>(1, maxPoints / 2);
    out.reserve(buckets * 2);
    for (size_t b = 0; b < buckets; ++b) {
        const size_t begin = (b * size_) / buckets;
        const size_t end = ((b + 1) * size_) / buckets;
        if (begin >= end) continue;
        size_t minIdx = begin;
        size_t maxIdx = begin;
        double minY = y_[physical(begin)];
        double maxY = minY;
        for (size_t i = begin + 1; i < end; ++i) {
            const double v = y_[physical(i)];
            if (v < minY) {
                minY = v;
                minIdx = i;
            }
            if (v > maxY) {
                maxY = v;
                maxIdx = i;
            }
        }
        if (minIdx == maxIdx) {
            out.push_back(at(minIdx));
        } else if (minIdx < maxIdx) {
            out.push_back(at(minIdx));
            out.push_back(at(maxIdx));
        } else {
            out.push_back(at(maxIdx));
            out.push_back(at(minIdx));
        }
    }
}

} // namespace Telemetry
