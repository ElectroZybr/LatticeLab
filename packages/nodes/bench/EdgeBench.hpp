#pragma once

#include <optional>

#include <control/Channel.hpp>
#include <topology/Graph.hpp>
#include <transfer/Domain.hpp>
#include <transfer-wgpu/Domain.hpp>

namespace Nodes {
class Network;
}

namespace Nodes::EdgeBench {

/// The edges the benches `EdgeUpload` and `EdgeDownload` measure: host memory and a GPU. The
/// benches are ordinary ones, run by `Bench` as well; the runtime says what they run on.
struct Target {
    Transfer::DomainAPI* host = nullptr;
    Transfer::Wgpu::Domain* gpu = nullptr;
};

void setTarget(std::optional<Target> target);

/// A copy in one piece is two in a row: host memory to staging, then staging over the bus (reversed going down).
struct Stages {
    std::optional<double> memory;
    std::optional<double> bus;
};

struct Result {
    Topology::Measured upload;
    Topology::Measured download;
    Stages uploadStages;
    Stages downloadStages;
    /// Copies both ways at once: 1 — the bus time of each is independent of the other, 0 — one after another.
    std::optional<double> independence;
};

/// Runs both benches on `target` in the owner's context of its domains and fits their times to
/// `latency + n / bandwidth`. A fit that makes no sense leaves its value empty.
Result measure(Target target);

/// The network edge to a node: that node takes what this one publishes through Transfer.
struct NetTarget {
    Network* network = nullptr;
    Control::PeerId peer{};
};

/// The edge to that node, one way, by the bench `NetLinkSend`; waits, serving the network. A value
/// the fit makes no sense of stays empty; the latency has the rounds of asking for a version in it.
Topology::Measured measure(NetTarget target);

}
