#pragma once

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <lattice-tools/Exception.hpp>

namespace Compute {

class Compiled;

namespace detail {
inline std::string_view trim(std::string_view s) noexcept {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n'))
        s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n'))
        s.remove_suffix(1);
    return s;
}
} // namespace detail

/// Размещение одной программы: базовое устройство, число активных частей и переопределения `(stage, part) → device`.
struct ProgramPlacement {
    std::string defaultDevice;
    size_t parts = 0; // 0 = автоматически по графу размещения
    std::map<std::pair<std::string, size_t>, std::string> opDevices;

    bool operator==(const ProgramPlacement&) const = default;
};

/// Однопоточное размещение операций программ на устройствах у владельца `Compute::Runtime`.
class Placement final {
    using Error = Lattice::Exception<Placement>;

public:
    explicit Placement(std::vector<std::string> allowed = {}, std::string defaultDevice = {})
        : allowed_(std::move(allowed)) {
        if (!defaultDevice.empty()) setDefaultDevice(std::move(defaultDevice));
    }

    uint64_t stamp() const noexcept { return stamp_; }
    bool empty() const noexcept { return defaultDevice_.empty() && programs_.empty(); }
    const std::string& defaultDevice() const noexcept { return defaultDevice_; }
    const std::vector<std::string>& allowedDevices() const noexcept { return allowed_; }

    void setAllowedDevices(std::vector<std::string> allowed) { allowed_ = std::move(allowed); }

    void ensureDefaultDevice(std::string_view device) {
        if (device.empty() || !defaultDevice_.empty()) return;
        validateDevice(device);
        defaultDevice_ = std::string(device);
        ++stamp_;
    }

    /// Устанавливает глобальное устройство по умолчанию и сбрасывает per-program привязки устройств
    /// (сохраняя явное разбиение `parts` программ).
    bool setDefaultDevice(std::string device) {
        device = std::string(detail::trim(device));
        validateDevice(device);
        bool changed = (device != defaultDevice_);
        defaultDevice_ = std::move(device);
        for (auto it = programs_.begin(); it != programs_.end();) {
            if (!it->second.defaultDevice.empty() || !it->second.opDevices.empty()) {
                it->second.defaultDevice.clear();
                it->second.opDevices.clear();
                changed = true;
            }
            if (it->second.parts == 0)
                it = programs_.erase(it);
            else
                ++it;
        }
        if (changed) ++stamp_;
        return changed;
    }

    size_t programParts(std::string_view program) const noexcept {
        if (const auto it = programs_.find(std::string(program)); it != programs_.end()) return it->second.parts;
        return 0;
    }

    bool setProgramParts(std::string_view program, size_t parts) {
        const std::string prog{detail::trim(program)};
        if (prog.empty()) throw Error("Placement program must not be empty");
        auto& entry = programs_[prog];
        bool changed = (entry.parts != parts);
        entry.parts = parts;
        if (parts > 0) {
            for (auto it = entry.opDevices.begin(); it != entry.opDevices.end();) {
                if (it->first.second >= parts) {
                    it = entry.opDevices.erase(it);
                    changed = true;
                } else {
                    ++it;
                }
            }
        }
        if (changed) ++stamp_;
        return changed;
    }

    bool setOpDevice(std::string_view program, std::string_view stage, size_t part, std::string device,
                     bool forceKeep = false) {
        const std::string prog{detail::trim(program)};
        const std::string st{detail::trim(stage)};
        device = std::string(detail::trim(device));
        if (prog.empty()) throw Error("Placement program must not be empty");
        if (st.empty()) throw Error("Placement stage must not be empty");
        validateDevice(device);
        auto& entry = programs_[prog];
        const std::string& base = !entry.defaultDevice.empty() ? entry.defaultDevice : defaultDevice_;
        const auto key = std::pair{st, part};
        if (!forceKeep && device == base) {
            if (entry.opDevices.erase(key) == 0) return false;
            ++stamp_;
            return true;
        }
        auto& slot = entry.opDevices[key];
        if (slot == device) return false;
        slot = std::move(device);
        ++stamp_;
        return true;
    }

    std::optional<std::string> explicitOpDevice(std::string_view program, std::string_view stage, size_t part) const {
        if (const auto it = programs_.find(std::string(program)); it != programs_.end()) {
            if (const auto opIt = it->second.opDevices.find({std::string(stage), part});
                opIt != it->second.opDevices.end())
                return opIt->second;
        }
        return std::nullopt;
    }

    bool setProgramAssignment(std::string_view program, std::string baseDevice,
                              std::map<std::pair<std::string, size_t>, std::string> opDevices = {}, size_t parts = 0) {
        const std::string prog{detail::trim(program)};
        if (prog.empty()) throw Error("Placement program must not be empty");
        baseDevice = std::string(detail::trim(baseDevice));
        if (!baseDevice.empty()) validateDevice(baseDevice);
        std::map<std::pair<std::string, size_t>, std::string> cleaned;
        for (const auto& [key, dev] : opDevices) {
            const std::string st{detail::trim(key.first)};
            const std::string d{detail::trim(dev)};
            if (st.empty()) throw Error("Placement stage must not be empty");
            validateDevice(d);
            if (d != baseDevice) cleaned.emplace(std::pair{st, key.second}, d);
        }
        ProgramPlacement next{.defaultDevice = std::move(baseDevice), .parts = parts, .opDevices = std::move(cleaned)};
        auto& cur = programs_[prog];
        if (cur == next) return false;
        cur = std::move(next);
        ++stamp_;
        return true;
    }

    std::string resolve(std::string_view program, std::string_view stage, size_t part,
                        std::string_view fallback = "cpu0") const {
        if (const auto it = programs_.find(std::string(program)); it != programs_.end()) {
            const auto& entry = it->second;
            if (const auto opIt = entry.opDevices.find({std::string(stage), part}); opIt != entry.opDevices.end())
                return opIt->second;
            if (!entry.defaultDevice.empty()) return entry.defaultDevice;
        }
        if (!defaultDevice_.empty()) return defaultDevice_;
        return std::string(fallback);
    }

    size_t activePartCount(std::string_view program, std::span<const std::string> stages, size_t totalSlots) const {
        if (totalSlots <= 1) return totalSlots;
        size_t needed = std::max<size_t>(1, std::min(programParts(program), totalSlots));
        auto sig = [&](size_t part) {
            std::vector<std::string> s;
            s.reserve(stages.size());
            for (const auto& st : stages) s.push_back(resolve(program, st, part, "cpu0"));
            return s;
        };
        const auto base = sig(0);
        for (size_t p = 1; p < totalSlots; ++p)
            if (sig(p) != base) needed = std::max(needed, p + 1);
        return needed;
    }

private:
    void validateDevice(std::string_view dev) const {
        if (dev.empty()) throw Error("Placement device must not be empty");
        if (!allowed_.empty() && std::ranges::find(allowed_, dev) == allowed_.end())
            throw Error("Unknown device '{}'", dev);
    }

    std::vector<std::string> allowed_;
    std::string defaultDevice_;
    std::map<std::string, ProgramPlacement> programs_;
    uint64_t stamp_ = 1;
};

struct OpRow {
    std::string program;
    int64_t id = 0;
    std::string kind; // "run" | "copy"
    std::string path;
    int64_t part = 0;
    int64_t rows = 0;
    std::string device, backend, variant;
    double startUs = 0.0;
    double endUs = 0.0;
    double durUs = 0.0;
    bool operator==(const OpRow&) const = default;
};

struct EdgeRow {
    std::string program;
    int64_t from = -1, to = 0;
    std::string resource;
    int64_t part = 0;
    std::string access;
    int64_t bytes = 0;
    bool operator==(const EdgeRow&) const = default;
};

/// Read-only таблицы `ops` и `edges` скомпилированных программ (`Compute::Compiled`).
class PlanTables final {
public:
    void update(const Compiled& compiled);

    void updateAll(std::vector<OpRow> nextOps, std::vector<EdgeRow> nextEdges) {
        if (nextOps != ops_) {
            ops_ = std::move(nextOps);
            ++opsStamp_;
        }
        if (nextEdges != edges_) {
            edges_ = std::move(nextEdges);
            ++edgesStamp_;
        }
    }

    size_t opsSize() const noexcept { return ops_.size(); }
    size_t edgesSize() const noexcept { return edges_.size(); }
    const std::vector<OpRow>& ops() const noexcept { return ops_; }
    uint64_t opsStamp() const noexcept { return opsStamp_; }
    const std::vector<EdgeRow>& edges() const noexcept { return edges_; }
    uint64_t edgesStamp() const noexcept { return edgesStamp_; }

private:
    std::vector<OpRow> ops_;
    std::vector<EdgeRow> edges_;
    uint64_t opsStamp_ = 1;
    uint64_t edgesStamp_ = 1;
};

} // namespace Compute
