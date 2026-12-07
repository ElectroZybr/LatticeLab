#include "HandleChannel.hpp"

#include <cstring>
#include <format>
#include <random>
#include <utility>

#include "platform/Handles.hpp"

namespace Wgui {
namespace {
// Records of the channel, little-endian, fixed width.
enum : uint32_t { Hello = 1, FrameRecord = 2, ReleasedRecord = 3 };

struct FrameMessage {
    uint32_t kind = FrameRecord;
    uint32_t stream, buffer, generation, width, height, stride, offset;
    uint64_t modifier, number;
};
static_assert(sizeof(FrameMessage) == 48);

struct ReleasedMessage { uint32_t kind, stream, buffer; };

std::string socketName() {
    std::random_device random;
    return std::format("latticelab-wgui-{:08x}{:08x}", random(), random());
}
}

struct HandleChannel::State {
    std::string token;
    Platform::HandleSocket socket{socketName()};
    bool trusted = false; // the peer sent the token
};

HandleChannel::HandleChannel(std::string token) : state_(std::make_unique<State>()) {
    state_->token = std::move(token);
}

HandleChannel::~HandleChannel() = default;

const std::string& HandleChannel::address() const noexcept { return state_->socket.address(); }

bool HandleChannel::connected() const noexcept { return state_->socket.connected() && state_->trusted; }

std::vector<HandleChannel::Released> HandleChannel::poll() {
    auto& state = *state_;
    if (state.socket.accept()) state.trusted = false;
    std::vector<Released> released;
    while (auto message = state.socket.receive()) {
        uint32_t kind = 0;
        if (message->size() >= sizeof(kind)) std::memcpy(&kind, message->data(), sizeof(kind));
        if (!state.trusted) {
            // The first message proves the peer: the token of the page after the record kind.
            if (kind != Hello || message->substr(sizeof(kind)) != state.token) {
                state.socket.drop();
                break;
            }
            state.trusted = true;
        } else if (kind == ReleasedRecord && message->size() == sizeof(ReleasedMessage)) {
            ReleasedMessage record;
            std::memcpy(&record, message->data(), sizeof(record));
            released.push_back({record.stream, record.buffer});
        }
    }
    if (!state.socket.connected()) state.trusted = false;
    return released;
}

bool HandleChannel::send(uint32_t stream, const FrameSourceAPI::Frame& frame) {
    auto& state = *state_;
    if (!connected()) return false;
    const auto& shared = frame.shared;
    const FrameMessage message{.stream = stream,
                               .buffer = shared.buffer,
                               .generation = shared.generation,
                               .width = frame.width,
                               .height = frame.height,
                               .stride = shared.stride,
                               .offset = shared.offset,
                               .modifier = shared.modifier,
                               .number = frame.number};
    return state.socket.send(&message, sizeof(message), int(shared.handle));
}

}
