#include "Beacon.hpp"

#include "platform/Platform.hpp"

namespace Control {

namespace {
// "LNB1": a datagram of this beacon, layout 1.
constexpr uint32_t Magic = 0x31424E4C;
}

Bytes Announcement::encode() const {
    Bytes out;
    Writer writer{out};
    writer.u32(Magic);
    writer.u32(protocol);
    writer.u64(instance);
    writer.u16(port);
    writer.string(name);
    writer.string(key);
    return out;
}

std::optional<Announcement> Announcement::decode(std::span<const std::byte> bytes) {
    try {
        Reader reader{bytes};
        if (reader.u32() != Magic) return std::nullopt;
        Announcement result;
        result.protocol = reader.u32();
        result.instance = reader.u64();
        result.port = reader.u16();
        result.name = reader.string();
        result.key = reader.string();
        reader.finish();
        return result;
    } catch (const Lattice::ExceptionBase&) { return std::nullopt; }
}

struct Beacon::Impl {
    Platform::MulticastSocket socket;
    Impl(std::string_view group, uint16_t port) : socket(std::string{group}, port) {}
};

Beacon::Beacon(uint16_t port, std::string_view group) : impl_(std::make_unique<Impl>(group, port)) {}

Beacon::~Beacon() = default;

bool Beacon::announce(const Announcement& announcement) { return impl_->socket.send(announcement.encode()); }

std::vector<Beacon::Heard> Beacon::receive() {
    std::vector<Heard> heard;
    while (auto datagram = impl_->socket.receive())
        if (auto announcement = Announcement::decode(datagram->first))
            heard.push_back({std::move(*announcement), std::move(datagram->second)});
    return heard;
}

}
