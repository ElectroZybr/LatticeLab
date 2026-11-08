#pragma once

#include <optional>

#include <topology/Graph.hpp>
#include <transfer/Domain.hpp>
#include <transferwgpu/Domain.hpp>

namespace Nodes::EdgeBench {

/// The edges the benches `EdgeUpload` and `EdgeDownload` measure: host memory and a GPU. The
/// benches are ordinary ones, run by `Bench` as well; the runtime says what they run on.
struct Target {
    Transfer::DomainAPI* host = nullptr;
    Transfer::Wgpu::Domain* gpu = nullptr;
};

void setTarget(std::optional<Target> target);

struct Result {
    Topology::Measured upload;
    Topology::Measured download;
};

/// Runs both benches on `target` in the owner's context of its domains and fits their times to
/// `latency + n / bandwidth`. A fit that makes no sense leaves its value empty.
Result measure(Target target);

}
