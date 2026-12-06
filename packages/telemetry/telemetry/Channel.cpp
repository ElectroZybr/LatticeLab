#include "Channel.hpp"

#include <cmath>
#include <optional>
#include <string_view>

#include <Lattice/kernel/StatusView.hpp>
#include <lattice-tools/Exception.hpp>

namespace Telemetry {
namespace {

int parseComponent(std::string_view& name) {
    if (name.size() < 3 || name[name.size() - 2] != '.') return -1;
    switch (name.back()) {
    case 'x': name.remove_suffix(2); return 0;
    case 'y': name.remove_suffix(2); return 1;
    case 'z': name.remove_suffix(2); return 2;
    case 'w': name.remove_suffix(2); return 3;
    default: return -1;
    }
}

std::optional<double> valueToDouble(const Lattice::Value& value, int component) {
    if (component >= 0) {
        if (value.is<glm::vec2>() && component < 2) return static_cast<double>(value.get<glm::vec2>()[component]);
        if (value.is<glm::vec3>() && component < 3) return static_cast<double>(value.get<glm::vec3>()[component]);
        if (value.is<glm::vec4>() && component < 4) return static_cast<double>(value.get<glm::vec4>()[component]);
        return std::nullopt;
    }
    if (value.is<double>()) return value.get<double>();
    if (value.is<int64_t>()) return static_cast<double>(value.get<int64_t>());
    if (value.is<bool>()) return value.get<bool>() ? 1.0 : 0.0;
    return std::nullopt;
}

bool validNode(const Lattice::NodeSystem& nodes, Lattice::NodeId id, uint64_t generation) {
    const auto* node = nodes.registry.get(id);
    return node && node->state == Lattice::NodeState::Active && nodes.registry.generation(id) == generation;
}

std::string pathSegment(const Lattice::NodeSystem& nodes, Lattice::NodeId id) {
    const auto& node = nodes.registry.require(id);
    if (node.type() == Lattice::InvalidBlueprintId) return node.name;
    const auto type = nodes.blueprints.require(node.type()).shortName();
    return node.name.empty() ? type : (type + ":" + node.name);
}

Lattice::NodeId resolveNodePath(const Lattice::NodeSystem& nodes, Lattice::NodeId root, std::string_view path) {
    Lattice::NodeId current = root;
    size_t begin = 0;
    while (begin < path.size()) {
        size_t end = path.find('/', begin);
        if (end == std::string_view::npos) end = path.size();
        const std::string_view segment = path.substr(begin, end - begin);
        if (!segment.empty()) {
            Lattice::NodeId next = Lattice::InvalidNodeId;
            for (const Lattice::NodeId child : nodes.registry.children(current)) {
                const auto& node = nodes.registry.require(child);
                const std::string shortType = node.type() != Lattice::InvalidBlueprintId
                                                  ? nodes.blueprints.require(node.type()).shortName()
                                                  : std::string{};
                if (node.name == segment || pathSegment(nodes, child) == segment || shortType == segment) {
                    next = child;
                    break;
                }
            }
            if (next == Lattice::InvalidNodeId) return Lattice::InvalidNodeId;
            current = next;
        }
        begin = end + 1;
    }
    return current;
}

} // namespace

Channel::Channel() : series_(static_cast<size_t>(capacity)), table_(std::make_shared<TimeSeriesTable>(series_)) {
    status.set(Lattice::Status::State::Offline, "no source");
}

Channel::~Channel() { detach(); }

void Channel::attach(Lattice::NodeSystem& nodes, Lattice::NodeId root) {
    detach();
    nodes_ = &nodes;
    root_ = root;
    paramObserver_ = nodes_->exports.observeParameters(
        [this](Lattice::ExportId id, Lattice::ParamChange change) { onParamChange(id, change); });
    statusObserver_ =
        nodes_->ops.observeStatus([this](Lattice::NodeId id, const Lattice::Status::Snapshot&) { onStatusChange(id); });
    buildObserver_ = nodes_->ops.observeBuilds([this] { resolveBindings(); });
    resolveBindings();
}

void Channel::detach() {
    if (!nodes_) return;
    if (paramObserver_ != 0) nodes_->exports.unobserveParameters(paramObserver_);
    if (statusObserver_ != 0) nodes_->ops.unobserveStatus(statusObserver_);
    if (buildObserver_ != 0) nodes_->ops.unobserveBuilds(buildObserver_);
    paramObserver_ = 0;
    statusObserver_ = 0;
    buildObserver_ = 0;
    nodes_ = nullptr;
    root_ = Lattice::InvalidNodeId;
    yBinding_ = {};
    xBinding_ = {};
    updateStatus();
}

bool Channel::connected() const noexcept {
    if (mode == "step") return true;
    if (!nodes_ || !yBinding_.bound()) return false;
    return validNode(*nodes_, yBinding_.nodeId, yBinding_.nodeGeneration);
}

Lattice::ParamResult Channel::setSource(const std::string& path) {
    source = path;
    yBinding_ = {};
    resolveBindings();
    return {};
}

Lattice::ParamResult Channel::setXSource(const std::string& path) {
    xSource = path;
    xBinding_ = {};
    resolveBindings();
    return {};
}

Lattice::ParamResult Channel::setXScale(const std::string& scale) {
    if (scale != "time" && scale != "index")
        return Lattice::reject(Lattice::ParamError::Choice, "xScale must be 'time' or 'index'");
    xScale = scale;
    return {};
}

Lattice::ParamResult Channel::setMode(const std::string& next) {
    if (next != "periodic" && next != "on_change" && next != "step")
        return Lattice::reject(Lattice::ParamError::Choice, "mode must be 'periodic', 'on_change', or 'step'");
    mode = next;
    hasSampled_ = false;
    updateStatus();
    return {};
}

Lattice::ParamResult Channel::setPeriodMs(const double& ms) {
    if (!std::isfinite(ms) || ms < 0.0)
        return Lattice::reject(Lattice::ParamError::Range, "periodMs must be non-negative");
    periodMs = ms;
    return {};
}

Lattice::ParamResult Channel::setCapacity(const int64_t& next) {
    if (next < 1) return Lattice::reject(Lattice::ParamError::Range, "capacity must be at least 1");
    capacity = next;
    series_.setCapacity(static_cast<size_t>(next));
    return {};
}

void Channel::clear() {
    series_.clear();
    stepQueue_.resetDropped();
    startTime_ = Clock::now();
    hasSampled_ = false;
    indexCounter_ = 0;
}

void Channel::exportFile(const std::filesystem::path& path) const {
    const std::string_view xHeader = !xSource.empty() ? std::string_view{xSource} : std::string_view{xScale};
    const std::string_view yHeader = !source.empty() ? std::string_view{source} : std::string_view{"value"};
    exportDelimited(series_, path, xHeader, yHeader);
}

void Channel::tick() {
    if (!enabled) return;

    stepQueue_.drain([this](const Sample& sample) { recordSample(sample.x, sample.y); });

    if (mode != "periodic" || !nodes_) return;
    if (!yBinding_.bound()) resolveBindings();
    if (!yBinding_.bound()) return;

    const auto now = Clock::now();
    const auto period = std::chrono::duration<double, std::milli>(periodMs);
    if (hasSampled_ && (now - lastSample_) < period) return;

    if (const auto y = readBinding(yBinding_)) {
        lastSample_ = now;
        hasSampled_ = true;
        recordSample(readX(), *y);
    }
}

void Channel::resolveBindings() {
    if (!nodes_) return;
    if (!source.empty() && !yBinding_.bound()) yBinding_ = resolveSpec(source);
    if (!xSource.empty() && !xBinding_.bound()) xBinding_ = resolveSpec(xSource);
    updateStatus();
}

void Channel::updateStatus() {
    if (connected())
        status.set(Lattice::Status::State::Ready);
    else if (source.empty())
        status.set(Lattice::Status::State::Offline, "no source");
    else
        status.set(Lattice::Status::State::Connecting, "waiting for source");
}

SourceBinding Channel::resolveSpec(std::string_view spec) const {
    if (!nodes_ || spec.empty()) return {};

    if (spec.starts_with("status:")) {
        std::string_view rest = spec.substr(7);
        auto kind = SourceBinding::Kind::StatusLatency;
        if (rest.ends_with(".state")) {
            kind = SourceBinding::Kind::StatusState;
            rest.remove_suffix(6);
        } else if (rest.ends_with(".latency")) {
            rest.remove_suffix(8);
        }
        const Lattice::NodeId node = resolveNodePath(*nodes_, root_, rest);
        if (node == Lattice::InvalidNodeId) return {};
        return {kind, Lattice::InvalidExportId, node, nodes_->registry.generation(node), -1, std::string(spec)};
    }

    const size_t slash = spec.rfind('/');
    if (slash == std::string_view::npos || slash + 1 >= spec.size()) return {};
    const std::string_view nodePath = (slash == 0) ? std::string_view{"/"} : spec.substr(0, slash);
    std::string_view exportName = spec.substr(slash + 1);
    const Lattice::NodeId node = resolveNodePath(*nodes_, root_, nodePath);
    if (node == Lattice::InvalidNodeId) return {};

    Lattice::ExportId id = nodes_->exports.find(node, exportName);
    int component = -1;
    if (id == Lattice::InvalidExportId) {
        std::string_view base = exportName;
        component = parseComponent(base);
        if (component >= 0) id = nodes_->exports.find(node, base);
    }
    if (id == Lattice::InvalidExportId) return {};
    const auto* entry = nodes_->exports.get(id);
    if (!entry || entry->kind != Lattice::ExportKind::Param) return {};
    return {SourceBinding::Kind::Param, id, node, nodes_->registry.generation(node), component, std::string(spec)};
}

std::optional<double> Channel::readBinding(const SourceBinding& binding) const {
    if (!nodes_ || !binding.bound()) return std::nullopt;
    if (!validNode(*nodes_, binding.nodeId, binding.nodeGeneration)) return std::nullopt;

    if (binding.kind == SourceBinding::Kind::Param) {
        const auto resolved = nodes_->exports.resolve(binding.exportId);
        if (!resolved.get) return std::nullopt;
        return valueToDouble(resolved.get(resolved.object), binding.component);
    }
    const auto snap = Lattice::StatusView{*nodes_}.status(binding.nodeId);
    if (!snap) return std::nullopt;
    if (binding.kind == SourceBinding::Kind::StatusState) return static_cast<double>(snap->state);
    if (!snap->latency) return std::nullopt;
    return std::chrono::duration<double, std::milli>(*snap->latency).count();
}

double Channel::readX() {
    if (!xSource.empty()) {
        if (!xBinding_.bound()) resolveBindings();
        if (const auto x = readBinding(xBinding_)) return *x;
    }
    if (xScale == "index") return static_cast<double>(indexCounter_++);
    return std::chrono::duration<double>(Clock::now() - startTime_).count();
}

void Channel::recordSample(double x, double y) {
    series_.push(x, y);
    for (SinkAPI* sink : sinks_)
        if (sink) sink->onSample(x, y);
}

void Channel::onParamChange(Lattice::ExportId id, Lattice::ParamChange change) {
    if (change == Lattice::ParamChange::Remove) {
        if (yBinding_.kind == SourceBinding::Kind::Param && yBinding_.exportId == id) yBinding_ = {};
        if (xBinding_.kind == SourceBinding::Kind::Param && xBinding_.exportId == id) xBinding_ = {};
        updateStatus();
        return;
    }
    if (!enabled || mode != "on_change") return;
    if (yBinding_.kind != SourceBinding::Kind::Param || yBinding_.exportId != id) return;
    if (change != Lattice::ParamChange::Set && change != Lattice::ParamChange::Follow &&
        change != Lattice::ParamChange::Link)
        return;
    if (const auto y = readBinding(yBinding_)) recordSample(readX(), *y);
}

void Channel::onStatusChange(Lattice::NodeId id) {
    if (!enabled || mode != "on_change") return;
    if (yBinding_.kind != SourceBinding::Kind::StatusLatency && yBinding_.kind != SourceBinding::Kind::StatusState)
        return;
    if (yBinding_.nodeId != id) return;
    if (const auto y = readBinding(yBinding_)) recordSample(readX(), *y);
}

} // namespace Telemetry
