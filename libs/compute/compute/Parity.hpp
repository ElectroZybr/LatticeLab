#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include <data/Table.hpp>
#include <lattice-tools/Exception.hpp>

#include "Runtime.hpp"

namespace Compute {

struct ParityOptions {
    float absTol = 1e-5f;
    float relTol = 1e-5f;
    std::string referenceDevice;
    std::string referenceVariant = "scalar";
    uint64_t steps = 1;
};

struct ParityReport {
    struct Entry {
        std::string deviceId;
        std::string variant;
        float maxAbsError = 0.0f;
        bool passed = true;
    };
    std::vector<Entry> entries;
    bool allPassed() const noexcept {
        for (const auto& e : entries)
            if (!e.passed) return false;
        return true;
    }
};

namespace Detail {

inline std::vector<std::vector<float>> readFloatSnapshot(Data::Table& table, Runtime& rt) {
    auto& hostExec = rt.hostExecutor();
    auto& host = hostExec.memory();
    std::vector<std::vector<float>> result;
    for (const auto fid : table.fields()) {
        const auto& schema = table.schema(fid);
        for (size_t p = 0; p < table.count(); ++p) {
            auto& v = table.field(fid, p);
            const auto latest = v.source().latest();
            if (!latest) {
                result.emplace_back();
                continue;
            }
            const size_t dataBytes = schema.header();
            std::vector<float> floats(dataBytes / sizeof(float));
            if (auto* srcExec = rt.executorForDomain(latest->domain())) {
                srcExec->wait();
                srcExec->readBytes(latest->read(), std::as_writable_bytes(std::span{floats}));
            } else {
                auto d = v.read(*latest, host);
                while (d.completion().status() == Transfer::Completion::Status::Pending) {
                    rt.serveAll();
                    host.serve();
                }
                d.completion().requireReady();
                hostExec.readBytes(d.read(), std::as_writable_bytes(std::span{floats}));
            }
            // Обнуляем неинициализированный хвост `[total, capacity)`, чтобы случайные NaN не ломали сравнение.
            const size_t cap = schema.capacity;
            const size_t cols = schema.columns.size();
            const size_t total = std::min<size_t>(table.fieldMeta(fid, p).total, cap);
            if (cols * cap == floats.size() && total < cap) {
                for (size_t c = 0; c < cols; ++c)
                    std::fill(floats.begin() + c * cap + total, floats.begin() + (c + 1) * cap, 0.0f);
            }
            result.push_back(std::move(floats));
        }
    }
    return result;
}

inline void restoreFloatSnapshot(Data::Table& table, const std::vector<std::vector<float>>& snap, Runtime& rt) {
    auto& hostExec = rt.hostExecutor();
    auto& host = hostExec.memory();
    size_t idx = 0;
    for (const auto fid : table.fields()) {
        for (size_t p = 0; p < table.count(); ++p) {
            const auto& floats = snap[idx++];
            if (floats.empty()) continue;
            auto& v = table.field(fid, p);
            auto write = v.write(host);
            if (!write) throw Lattice::Exception<Runtime>("verifyBackendParity: no free buffer to restore state");
            hostExec.writeBytes(*write, std::as_bytes(std::span{floats}));
            v.publish(std::move(*write));
        }
    }
}

} // namespace Detail

/// Прогоняет `fn` на эталоне (`scalar`) и на каждом другом совместимом `(device, variant)`,
/// восстанавливая исходное состояние `table` между запусками.
template<class Desc, class... ExtraResources>
ParityReport verifyBackendParity(Runtime& rt, const Fn<Desc>& fn, Data::Table& table, const ParityOptions& opts = {},
                                 ExtraResources&... extra) {
    const auto initial = Detail::readFloatSnapshot(table, rt);
    const auto impls = rt.implementationsFor(static_cast<Function>(fn));
    const auto devices = rt.deviceIds();
    if (devices.empty()) throw Lattice::Exception<Runtime>("verifyBackendParity: no devices in Runtime");

    const std::string refDev = opts.referenceDevice.empty() ? devices.front() : opts.referenceDevice;
    CompileOptions refOpts{.defaultDevice = refDev, .defaultVariant = opts.referenceVariant};
    auto refCompiled = rt.compile("parity/ref", fn, refOpts, table, extra...);
    refCompiled.run(opts.steps);
    refCompiled.close();
    const auto expected = Detail::readFloatSnapshot(table, rt);

    ParityReport report;
    for (const auto& devId : devices) {
        auto& exec = rt.device(devId);
        for (const auto& impl : impls) {
            if (impl.backend != exec.backend()) continue;
            if ((exec.capsMask() & impl.requiredCaps) != impl.requiredCaps) continue;
            if (devId == refDev && impl.variant == opts.referenceVariant) continue;

            Detail::restoreFloatSnapshot(table, initial, rt);
            CompileOptions testOpts{.defaultDevice = devId, .defaultVariant = impl.variant};
            auto compiled = rt.compile("parity/" + devId + "/" + impl.variant, fn, testOpts, table, extra...);
            compiled.run(opts.steps);
            compiled.close();
            const auto actual = Detail::readFloatSnapshot(table, rt);

            float maxErr = 0.0f;
            bool ok = (actual.size() == expected.size());
            for (size_t s = 0; ok && s < actual.size(); ++s) {
                const auto& a = actual[s];
                const auto& b = expected[s];
                if (a.size() != b.size()) {
                    ok = false;
                    break;
                }
                for (size_t i = 0; i < a.size(); ++i) {
                    const float err = std::fabs(a[i] - b[i]);
                    const float lim = opts.absTol + opts.relTol * std::fabs(b[i]);
                    if (err > maxErr) maxErr = err;
                    if (err > lim || std::isnan(err)) ok = false;
                }
            }
            report.entries.push_back({devId, impl.variant, maxErr, ok});
        }
    }
    Detail::restoreFloatSnapshot(table, initial, rt);
    return report;
}

/// Упрощённая обёртка для прогона `fn` по всем совместимым `(device, variant)`.
struct BenchBackendsOptions { uint64_t steps = 1; };

template<class Desc, class... ExtraResources>
std::vector<std::pair<std::string, std::string>> benchBackends(Runtime& rt, const Fn<Desc>& fn, Data::Table& table,
                                                               const BenchBackendsOptions& opts = {},
                                                               ExtraResources&... extra) {
    std::vector<std::pair<std::string, std::string>> ran;
    const auto impls = rt.implementationsFor(static_cast<Function>(fn));
    for (const auto& devId : rt.deviceIds()) {
        auto& exec = rt.device(devId);
        for (const auto& impl : impls) {
            if (impl.backend != exec.backend()) continue;
            if ((exec.capsMask() & impl.requiredCaps) != impl.requiredCaps) continue;
            CompileOptions cOpts{.defaultDevice = devId, .defaultVariant = impl.variant};
            auto compiled = rt.compile("bench/" + devId + "/" + impl.variant, fn, cOpts, table, extra...);
            compiled.run(opts.steps);
            compiled.close();
            ran.emplace_back(devId, impl.variant);
        }
    }
    return ran;
}

} // namespace Compute
