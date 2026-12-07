#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Unidirectional typed/binary data stream (for example, live tables, plots, or telemetry):
// a package declares an implementation in its catalog, or the bridge adapts a Lattice::Table
// node exporting `view`. Host thread only.
class DataStreamAPI {
public:
    virtual ~DataStreamAPI() = default;

    // Update stream parameters from a JSON object string (for example, `{"first":0,"count":40}`).
    virtual void configure(const std::string& paramsJson) = 0;
    // Fill `out` with the next binary payload when data changed since `stamp` (0 on initial poll).
    // Returns false when binary streaming is unavailable; returns true with empty `out` if unchanged.
    virtual bool poll(std::vector<std::byte>& out, uint64_t& stamp) = 0;
};
