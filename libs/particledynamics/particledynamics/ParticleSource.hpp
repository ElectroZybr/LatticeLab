#pragma once

#include <span>

#include <data/Columns.hpp>
#include <data/Table.hpp>
#include <transfer/Source.hpp>
#include <transfercpu/Storage.hpp>

namespace ParticleDynamics {

/// A simulation's particles as their readers see them: versions of a table (Data::Table)
/// the simulation publishes after its steps, and kinds as blocks of columns
/// (Data::ColumnsBlock). Readers know the columns by name, never the simulation's storage or
/// thread.
struct ParticleSourceAPI {
    virtual ~ParticleSourceAPI() = default;

    /// A row per particle: positions and whatever else the owner offers (an index into
    /// kinds, a charge, …). particleColumns() names the columns of particleView() in its
    /// order; a reader takes them through the view's projection.
    virtual Transfer::Source& particles() = 0;
    virtual std::span<const Data::ColumnInfo> particleColumns() const = 0;
    virtual const Data::Table::View& particleView() const = 0;

    /// A row per kind of particle, for columns of particles that index it; null when the
    /// particles have no kinds.
    virtual Transfer::Source* kinds() { return nullptr; }
    virtual std::span<const Data::ColumnInfo> kindColumns() const { return {}; }
};

/// Publishes `block` into `source`, allocated by a host-memory `provider`. Runs on the
/// owner thread of the block's table.
inline Transfer::Snapshot publish(Transfer::Source& source, Transfer::StorageProviderAPI& provider,
                                  const Data::ColumnsBlock& block) {
    auto write = provider.allocate({.bytes = block.bytes(), .alignment = 16, .schema = block.schemaKey()});
    block.write(Transfer::Cpu::map(write));
    return source.publish(std::move(write));
}

}
