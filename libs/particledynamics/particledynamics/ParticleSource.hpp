#pragma once

#include <cstdint>
#include <cstring>
#include <string_view>

#include <stddata/SoA.hpp>
#include <transfer/Source.hpp>
#include <transfercpu/Storage.hpp>

namespace ParticleDynamics {

/// A simulation's particles as their readers see them: Datasets the simulation publishes
/// after its steps. Readers never touch its storage or its thread.
struct ParticleSourceAPI {
    virtual ~ParticleSourceAPI() = default;

    /// Centers: columns x, y, z of f32, one after another; rows = bytes / 12.
    virtual Transfer::Source& positions() = 0;

    /// Kind of every particle (u32), an index into a palette; null when there are none.
    virtual Transfer::Source* kinds() { return nullptr; }
};

/// Schema key of a block of columns `Tags...`, column after column.
template<class... Tags>
constexpr uint64_t columnsSchema() {
    uint64_t hash = 0xcbf29ce484222325;
    for (std::string_view name : {StdData::columnName<Tags>()...}) {
        for (char c : name) hash = (hash ^ uint8_t(c)) * 0x100000001b3;
        hash = (hash ^ uint8_t(',')) * 0x100000001b3;
    }
    return hash;
}

/// Publishes columns `Tags...` of `table` into `source` as one block, column after column,
/// allocated by a host-memory `provider`. Runs on the table's owner thread.
template<class... Tags>
Transfer::Snapshot publishColumns(Transfer::Source& source, Transfer::StorageProviderAPI& provider,
                                  const StdData::SoA& table) {
    constexpr uint64_t row = (sizeof(typename Tags::type) + ...);
    auto write = provider.allocate({.bytes = row * table.size(), .alignment = 16, .schema = columnsSchema<Tags...>()});
    auto out = Transfer::Cpu::map(write).data();
    (
        [&] {
            const auto column = table.template span<Tags>();
            std::memcpy(out, column.data(), column.size_bytes());
            out += column.size_bytes();
        }(),
        ...);
    return source.publish(std::move(write));
}

}
