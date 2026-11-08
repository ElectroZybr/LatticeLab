#pragma once

#include <algorithm>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <lattice-sysinfo/SystemInfo.hpp>
#include <nodes/Router.hpp>

namespace Nodes {

/// `pcie 3.0 x16` and its bandwidth.
inline Router::Link linkOf(const Lattice::SystemInfo::PcieLink& pcie) {
    return {std::format("pcie {}.0 x{}", pcie.generation, pcie.lanes), pcie.bytesPerSecond()};
}

/// `1G`, `2.5G`, `100M`.
inline std::string speedLabel(uint64_t megabits) {
    if (megabits < 1000) return std::format("{}M", megabits);
    return std::format("{}G", double(megabits) / 1000);
}

/// The host of `tcp://host:port`, without the brackets of IPv6.
inline std::string hostOf(std::string_view address) {
    if (const auto scheme = address.find("://"); scheme != std::string_view::npos) address.remove_prefix(scheme + 3);
    if (address.starts_with('[')) return std::string{address.substr(1, address.find(']') - 1)};
    return std::string{address.substr(0, address.rfind(':'))};
}

/// What an interface tells of itself as a card of the topology.
inline Router::Card cardOf(const Lattice::SystemInfo::NetworkInfo& network) {
    using Kind = Lattice::SystemInfo::NetworkKind;
    const auto suffix = network.megabits ? " " + speedLabel(*network.megabits) : std::string{};
    Router::Card card{.name = network.name, .shared = network.kind == Kind::Wireless};
    card.link.bandwidth = double(network.megabits.value_or(0)) * 125'000;
    switch (network.kind) {
    case Kind::Ethernet: card.link.transport = "lan" + suffix; break;
    // The speed of Wi-Fi moves all the time: it stays in the bandwidth, not in the name.
    case Kind::Wireless: card.link.transport = "wifi"; break;
    case Kind::Infiniband: card.link.transport = "ib" + suffix; break;
    case Kind::Virtual: card.link.transport = "virtual"; break;
    case Kind::Loopback: card.link.transport = "loopback"; break;
    case Kind::Unknown: card.link.transport = "net" + suffix; break;
    }
    return card;
}

/// The card with this local address; the host's own address goes through no card at all.
inline std::optional<Router::Card> cardFor(const std::vector<Lattice::SystemInfo::NetworkInfo>& networks,
                                           const std::string& local, const std::string& host) {
    if (local == host) return Router::Card{.name = "loopback", .link = {.transport = "loopback"}};
    for (const auto& network : networks)
        if (std::ranges::contains(network.addresses, local)) return cardOf(network);
    return std::nullopt;
}

}
