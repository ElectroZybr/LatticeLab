#pragma once

#include <deque>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cli/Remote.hpp>
#include <cli/Terminal.hpp>
#include <control/Wire.hpp>

#include "Network.hpp"

namespace Nodes {

/// What a CLI session sends between nodes, as bytes of its parts.
namespace SessionWire {

inline Control::Bytes text(std::string_view value) {
    Control::Bytes out;
    Control::Writer{out}.string(value);
    return out;
}

inline std::string text(std::span<const std::byte> bytes) {
    Control::Reader reader{bytes};
    auto value = reader.string();
    reader.finish();
    return value;
}

inline Control::Bytes menu(const Console::Terminal::Menu& value) {
    Control::Bytes out;
    Control::Writer writer{out};
    writer.string(value.command);
    writer.string(value.name);
    writer.string(value.current);
    writer.u32(uint32_t(value.options.size()));
    for (const auto& option : value.options) writer.string(option);
    writer.u32(uint32_t(value.selected));
    return out;
}

inline Console::Terminal::Menu menu(std::span<const std::byte> bytes) {
    Control::Reader reader{bytes};
    Console::Terminal::Menu value{.command = reader.string(), .name = reader.string(), .current = reader.string()};
    for (auto count = reader.count(4); count; --count) value.options.push_back(reader.string());
    value.selected = reader.u32();
    reader.finish();
    return value;
}

inline Control::Bytes completion(const Console::Terminal::Completion& value) {
    Control::Bytes out;
    Control::Writer writer{out};
    writer.string(value.text);
    writer.u32(uint32_t(value.lines.size()));
    for (const auto& line : value.lines) writer.string(line);
    return out;
}

inline Console::Terminal::Completion completion(std::span<const std::byte> bytes) {
    Control::Reader reader{bytes};
    Console::Terminal::Completion value{.text = reader.string()};
    for (auto count = reader.count(4); count; --count) value.lines.push_back(reader.string());
    reader.finish();
    return value;
}

}

/**
 @brief The terminal of a session another node opened here.

 Its lines come from the network and what the CLI shows goes back. The CLI thread polls and
 writes it; the owner thread (Nodes) moves both queues through the network.
*/
class ChannelTerminal final : public Console::Terminal {
public:
    using Part = Network::SessionPart;
    using Outgoing = std::pair<Part, Control::Bytes>;

    /// The network, the connection and the number of the session there; set by Nodes when it builds
    /// the terminal (a child built from the implementation takes no arguments).
    const Network* network = nullptr;
    Control::PeerId peer = 0;
    uint64_t session = 0;

    /// Owner thread: a part that arrived from the node that opened the session.
    void receive(Part part, std::span<const std::byte> body) {
        Input input;
        if (part == Part::Line)
            input.line = SessionWire::text(body);
        else if (part == Part::Complete)
            input.complete = SessionWire::text(body);
        else if (part == Part::Close)
            input.closed = true;
        else
            return;
        std::lock_guard lock(mutex_);
        inbox_.push_back(std::move(input));
    }

    bool greeted() const override { return false; }

    /// Owner thread: what the CLI showed since the last call.
    std::vector<Outgoing> take() {
        std::lock_guard lock(mutex_);
        return std::exchange(outbox_, {});
    }

protected:
    void onAttach() override {}
    void onDetach() override { send(Part::Closed, {}); }
    Input onPoll() override {
        std::lock_guard lock(mutex_);
        if (inbox_.empty()) return {};
        auto input = std::move(inbox_.front());
        inbox_.pop_front();
        return input;
    }
    void onWrite(std::string_view text) override { send(Part::Text, SessionWire::text(text)); }
    void onPathChanged(std::string path) override { send(Part::Path, SessionWire::text(path)); }
    bool onMenu(const Menu& menu) override {
        send(Part::Menu, SessionWire::menu(menu));
        return true;
    }
    void onStatus(std::string status) override { send(Part::Status, SessionWire::text(status)); }
    void onCompletion(Completion completion) override { send(Part::Completion, SessionWire::completion(completion)); }

private:
    void send(Part part, Control::Bytes body) {
        std::lock_guard lock(mutex_);
        outbox_.emplace_back(part, std::move(body));
    }

    std::mutex mutex_;
    std::deque<Input> inbox_;
    std::vector<Outgoing> outbox_;
};

}
