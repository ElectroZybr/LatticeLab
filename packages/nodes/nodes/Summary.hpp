#pragma once

#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include <Lattice/kernel/Status.hpp>
#include <control/Wire.hpp>

namespace Nodes {

/**
 @brief What a node says about itself to the nodes that trust it: its devices, their resources
 and status.

 Data, not objects: the devices live only in their process. A node sends it when a connection
 becomes ready and again when it changes.
*/
struct Summary {
    struct Device {
        std::string name;
        /// Its resources in a few words: `16 threads, 8 cores, host`, `RTX 3060`.
        std::string resources;
        Lattice::Status::State state = Lattice::Status::State::Ready;
        std::string detail;

        bool operator==(const Device&) const = default;
    };
    std::vector<Device> devices;

    bool operator==(const Summary&) const = default;

    Control::Bytes encode() const {
        Control::Bytes out;
        Control::Writer writer{out};
        writer.u32(uint32_t(devices.size()));
        for (const auto& device : devices) {
            writer.string(device.name);
            writer.string(device.resources);
            writer.u8(uint8_t(device.state));
            writer.string(device.detail);
        }
        return out;
    }

    /// Throws on bytes that are no summary.
    static Summary decode(std::span<const std::byte> bytes) {
        Control::Reader reader{bytes};
        Summary summary;
        for (auto count = reader.count(4); count; --count) {
            Device device{.name = reader.string(), .resources = reader.string()};
            const auto state = reader.u8();
            if (state > uint8_t(Lattice::Status::State::Offline)) throw std::runtime_error("not a device state");
            device.state = Lattice::Status::State(state);
            device.detail = reader.string();
            summary.devices.push_back(std::move(device));
        }
        reader.finish();
        return summary;
    }
};

}
