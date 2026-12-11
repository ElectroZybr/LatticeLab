#include "WorkspaceLayout.hpp"
#include "BarCatalog.hpp"
#include "Inspector.hpp"
#include "Json.hpp"
#include "Layout.hpp"
#include "Panel.hpp"
#include "Protocol.hpp"

#include <Lattice/kernel/TreeView.hpp>
#include <algorithm>
#include <cmath>
#include <format>
#include <iterator>
#include <json/ValueJson.hpp>
#include <lattice-tools/Document.hpp>
#include <ranges>
#include <stdexcept>
#include <unordered_set>

namespace Wgui {
using Lattice::NodeId;
using Lattice::NodeState;
using nlohmann::json;

WorkspaceLayout::WorkspaceLayout(Lattice::NodeSystem& nodes, Instances& instances, Protocol& protocol, int64_t& snapPx,
                                 std::function<json()> catalogViews, std::function<BarCatalog*()> bars)
    : nodes_(nodes), instances_(instances), protocol_(protocol), snapPx_(snapPx),
      catalogViews_(std::move(catalogViews)), bars_(std::move(bars)) {}

bool WorkspaceLayout::isBoundsParameter(std::string_view name) { return name == "position" || name == "size"; }

bool WorkspaceLayout::isWindowGeometry(std::string_view name) { return isBoundsParameter(name) || name == "state"; }

std::optional<double> WorkspaceLayout::gestureStart(const json& request) {
    if (const auto start = request.find("gestureStart"); start != request.end() && start->is_number())
        return start->get<double>();
    return std::nullopt;
}

bool WorkspaceLayout::inSideRange(double value, std::array<double, 2> range) {
    return value >= range[0] && value <= range[1];
}

bool WorkspaceLayout::foldedAlong(const json& state, int axis) {
    if (!state.is_object()) return false;
    if (state.contains("axis")) return state.value("axis", "") == (axis == 0 ? "x" : "y");
    return state.value("letter", "") == (axis == 0 ? "h" : "v");
}

[[noreturn]] void WorkspaceLayout::rejectSideRange() { throw Failure("Range", "Value is outside the layout range"); }

void WorkspaceLayout::onParamChanged(Lattice::ExportId id, Lattice::ParamChange change) {
    if (change == Lattice::ParamChange::Remove || change == Lattice::ParamChange::Range ||
        change == Lattice::ParamChange::Lock)
        return;
    if (!observingWindow_) windowParameterChanged(id);
    if (!recordingLayout_) layoutParameterChanged(id);
}

void WorkspaceLayout::layoutParameterChanged(Lattice::ExportId id) {
    const auto* entry = nodes_.exports.get(id);
    if (!entry) return;
    if (entry->owner == instances_.id() && entry->name == "snap_px") {
        protocol_.invalidateStructure();
        return;
    }
    const auto* node = nodes_.registry.get(entry->owner);
    if (!node || !nodes_.ops.isUnder(entry->owner, instances_.id())) return;
    const auto type = node->type();
    if ((type == nodes_.blueprints.find<Panel>() && entry->name == "group") ||
        (type == nodes_.blueprints.find<Group>() &&
         (sideAxis(entry->name) >= 0 || entry->name == "tabs" || entry->name == "edge" || entry->name == "collapsed" ||
          entry->name == "active"))) {
        ++layoutEdits_;
        if (type != nodes_.blueprints.find<Group>() || sideAxis(entry->name) < 0) layoutStructureEdit_ = layoutEdits_;
        protocol_.invalidateStructure();
    }
}

void WorkspaceLayout::windowParameterChanged(Lattice::ExportId id) {
    const auto* entry = nodes_.exports.get(id);
    if (!entry || !isWindowGeometry(entry->name)) return;
    const auto* owner = nodes_.registry.get(entry->owner);
    if (!owner || owner->state != NodeState::Active || owner->parent != instances_.id() ||
        owner->type() != nodes_.blueprints.find<Window>())
        return;
    const auto generation = nodes_.registry.generation(entry->owner);
    auto& request = geometryRequests_[entry->owner];
    if (request.generation != generation) request = GeometryRequest{generation};
    request.revision = ++geometryRevision_;
    request.values[entry->name] = Json::toJson(nodes_.exports.value(id));
    protocol_.invalidateStructure();
}

void WorkspaceLayout::recordWindow(const std::string& name, const json& observed, std::optional<uint64_t> applied) {
    auto suppress = nodes_.mutations.suppress();
    struct Restore {
        bool& flag;
        bool previous;
        ~Restore() { flag = previous; }
    } restore{observingWindow_, std::exchange(observingWindow_, true)};
    if (!instances_.has("Window", name)) instances_.add("Window", name);
    const auto id = *instances_.child("Window", name);
    auto* windowObj = static_cast<Window*>(nodes_.registry.require(id).object.ptr);
    const bool wasPlaced = windowObj && windowObj->placed;
    auto request = geometryRequests_.find(id);
    if (applied && request != geometryRequests_.end() && request->second.generation == nodes_.registry.generation(id)) {
        // Reports queued before the native window received this edit describe its old bounds.
        if (*applied < request->second.revision) return;
        request->second.values.clear();
    }
    json geometry = json::object();
    for (auto entry = observed.begin(); entry != observed.end(); ++entry) {
        if (!isWindowGeometry(entry.key())) continue;
        const auto parameter = nodes_.exports.find(id, entry.key());
        if (parameter == Lattice::InvalidExportId || nodes_.exports.link(parameter)) continue;
        const auto current = nodes_.exports.value(parameter);
        const auto next = fromJson(*entry, current);
        if (next && (Json::toJson(current) != Json::toJson(*next) || (entry.key() == "position" && !wasPlaced)))
            geometry[entry.key()] = *entry;
    }
    instances_.set("Window", name, geometry);
}

json WorkspaceLayout::windowStates(const json& panelViews) {
    std::erase_if(geometryRequests_, [&](const auto& entry) {
        const auto* node = nodes_.registry.get(entry.first);
        return !node || node->state != NodeState::Active ||
               nodes_.registry.generation(entry.first) != entry.second.generation;
    });
    auto windows = instances_.list("Window");
    auto* barCatalog = bars_ ? bars_() : nullptr;
    for (auto& window : windows) {
        const auto windowName = window.at("name").get<std::string>();
        const auto id = *instances_.child("Window", windowName);
        const auto* windowObj = static_cast<const Window*>(nodes_.registry.require(id).object.ptr);
        window["placed"] = windowObj && windowObj->placed;
        if (windowObj && windowObj->openWhenEmpty) window["openWhenEmpty"] = true;
        if (barCatalog) {
            if (auto bar = barCatalog->project(
                    Lattice::TreeView{nodes_}, ::ExportsView{nodes_}, instances_.id(), "window", windowName, panelViews,
                    [this](Lattice::ExportId exportId) { return protocol_.describeLink(exportId); });
                !bar.is_null())
                window["titleBar"] = std::move(bar);
        }
        if (const auto found = geometryRequests_.find(id); found != geometryRequests_.end())
            window["geometryRequest"] = {{"revision", found->second.revision}, {"values", found->second.values}};
    }
    return windows;
}

std::vector<NodeId> WorkspaceLayout::children(NodeId owner, Lattice::BlueprintId type) const {
    std::vector<NodeId> result;
    for (const auto id : nodes_.registry.children(owner)) {
        const auto& node = nodes_.registry.require(id);
        if (node.state == NodeState::Active && node.type() == type) result.push_back(id);
    }
    return result;
}

std::optional<Instances> WorkspaceLayout::findPanel(const std::string& name) const {
    if (const auto legacy = instances_.under("Panel", name)) return legacy;
    for (const auto window : children(instances_.id(), nodes_.blueprints.id<Window>()))
        for (const auto group : children(window, nodes_.blueprints.id<Group>()))
            if (const auto panel = Instances{nodes_, group}.under("Panel", name)) return panel;
    return std::nullopt;
}

std::optional<Instances> WorkspaceLayout::findGroup(const std::string& name) const {
    for (const auto window : children(instances_.id(), nodes_.blueprints.id<Window>()))
        if (const auto group = Instances{nodes_, window}.under("Group", name)) return group;
    return std::nullopt;
}

Instances WorkspaceLayout::ensure(const Instances& owner, std::string_view type, const std::string& name) const {
    if (!owner.has(type, name)) owner.add(type, name);
    return *owner.under(type, name);
}

json WorkspaceLayout::readJsonParam(Lattice::ExportId id) const {
    const auto val = protocol_.inspector().value(id);
    return val ? Json::toJson(*val) : json();
}

json WorkspaceLayout::foldedState(NodeId group) const { return readJsonParam(nodes_.exports.find(group, "collapsed")); }

bool WorkspaceLayout::isGroupSide(Lattice::ExportId id) const {
    const auto* entry = nodes_.exports.get(id);
    const auto* group = entry ? nodes_.registry.get(entry->owner) : nullptr;
    return group && group->state == NodeState::Active && group->type() == nodes_.blueprints.find<Group>() &&
           sideAxis(entry->name) >= 0 && nodes_.ops.isUnder(entry->owner, instances_.id());
}

std::string WorkspaceLayout::sideAddress(Lattice::ExportId id) const {
    const auto& entry = *nodes_.exports.get(id);
    return std::format("{}.{}", nodes_.registry.require(entry.owner).name, entry.name);
}

bool WorkspaceLayout::sameSideAxis(Lattice::ExportId first, Lattice::ExportId second) const {
    if (!isGroupSide(first) || !isGroupSide(second)) return false;
    const auto& a = *nodes_.exports.get(first);
    const auto& b = *nodes_.exports.get(second);
    return sideAxis(a.name) == sideAxis(b.name) &&
           nodes_.registry.require(a.owner).parent == nodes_.registry.require(b.owner).parent;
}

void WorkspaceLayout::linkSide(Lattice::ExportId from, Lattice::ExportId to) {
    if (!sameSideAxis(from, to)) throw std::invalid_argument("Group sides must use the same axis and window");
    const auto path = protocol_.exportPath(to);
    if (const auto* existing = nodes_.exports.link(from); existing && existing->target == to && existing->name == path)
        return;
    const auto result = nodes_.exports.link(from, to, path);
    if (!result) throw std::invalid_argument(result.rejection().message);
}

bool WorkspaceLayout::followsSide(Lattice::ExportId side, Lattice::ExportId source) const {
    while (side != source) {
        const auto* link = nodes_.exports.link(side);
        if (!link || !sameSideAxis(side, link->target)) return false;
        side = link->target;
    }
    return true;
}

std::vector<WorkspaceLayout::GroupGeometry>
WorkspaceLayout::windowGroups(Lattice::ExportId source, const std::unordered_set<std::string>* moved) const {
    const auto window = nodes_.registry.require(nodes_.exports.get(source)->owner).parent;
    const auto groupType = nodes_.blueprints.find<Group>();
    const auto panelType = nodes_.blueprints.find<Panel>();
    std::vector<GroupGeometry> result;
    for (const auto group : children(window, groupType)) {
        auto& geometry = result.emplace_back();
        geometry.owner = group;
        for (size_t index = 0; index < GroupSides.size(); ++index) {
            const auto id = nodes_.exports.find(group, GroupSides[index]);
            geometry.sides[index] = id;
            geometry.bounds.sides[index] = nodes_.exports.value(id).get<double>();
            geometry.bounds.moves[index] = moved ? moved->contains(sideAddress(id)) : followsSide(id, source);
        }
        const auto [left, top, right, bottom] = geometry.bounds.sides;
        geometry.occupied = left < right && top < bottom && !children(group, panelType).empty();
    }
    return result;
}

double WorkspaceLayout::openMinimum(NodeId window, int axis) const {
    if (const auto found = groupMinimum_.find(window);
        found != groupMinimum_.end() && found->second.generation == nodes_.registry.generation(window))
        return found->second.size[axis];
    return 0.0;
}

std::array<double, 2> WorkspaceLayout::sideRange(Lattice::ExportId source, std::span<const GroupGeometry> groups,
                                                 std::span<const FoldChange> changes, bool includeOwnRules) const {
    const auto axis = sideAxis(nodes_.exports.get(source)->name);
    const auto window = nodes_.registry.require(nodes_.exports.get(source)->owner).parent;
    const auto minimum = openMinimum(window, axis);
    std::vector<GroupBounds> rectangles;
    std::array<double, 2> range{0.0, 1.0};
    for (const auto& group : groups) {
        if (group.occupied) rectangles.push_back(group.bounds);
        for (size_t index = 0; index < GroupSides.size(); ++index) {
            const auto id = group.sides[index];
            if (!group.bounds.moves[index] || (!includeOwnRules && id == source)) continue;
            const auto rules = nodes_.exports.rules(id);
            range[0] = std::max(range[0], rules.min.value_or(0.0));
            range[1] = std::min(range[1], rules.max.value_or(1.0));
        }
    }
    for (const auto& group : groups) {
        if (!group.occupied || (!group.bounds.moves[axis] && !group.bounds.moves[axis + 2])) continue;
        const auto change = std::ranges::find(changes, group.owner, &FoldChange::owner);
        const auto rigid = change == changes.end() && foldedAlong(foldedState(group.owner), axis);
        for (const auto side : {axis, axis + 2}) {
            if (!group.bounds.moves[side]) continue;
            if (rigid) {
                range[0] = std::max(range[0], group.bounds.sides[side]);
                range[1] = std::min(range[1], group.bounds.sides[side]);
            } else {
                limitGroupSide(range, rectangles, group.bounds, side,
                               change == changes.end() ? minimum : change->minimum);
            }
        }
    }
    return range;
}

std::array<double, 2> WorkspaceLayout::sideRange(Lattice::ExportId source, bool includeOwnRules) const {
    return sideRange(source, windowGroups(source), {}, includeOwnRules);
}

Lattice::ExportId WorkspaceLayout::sideRoot(Lattice::ExportId side) const {
    while (const auto* link = nodes_.exports.link(side)) {
        if (!sameSideAxis(side, link->target)) break;
        side = link->target;
    }
    return side;
}

bool WorkspaceLayout::respectsLayout(Lattice::ExportId from, Lattice::ExportId to) const {
    return (!isGroupSide(from) && !isGroupSide(to)) || sameSideAxis(from, to);
}

void WorkspaceLayout::describeGroupSide(json& entry, Lattice::ExportId id) const {
    const auto& link = entry.at("link");
    const auto source = link.is_null() ? id : link.at("through").value("source", id);
    entry["effectiveRange"] = resizeRange(source);
}

void WorkspaceLayout::decorateNode(NodeId id, json& description) const {
    const auto& node = nodes_.registry.require(id);
    if (node.type() == nodes_.blueprints.find<Window>() && nodes_.ops.isUnder(id, instances_.id()))
        for (auto& entry : description.at("exports"))
            if (entry.at("name") == "position") entry["relativePointer"] = true;
    if (node.type() == nodes_.blueprints.find<Group>())
        for (auto& entry : description.at("exports"))
            if (entry.at("kind") == "param")
                if (const auto exportId = entry.at("id").get<Lattice::ExportId>(); isGroupSide(exportId))
                    describeGroupSide(entry, exportId);
}

bool WorkspaceLayout::trySet(Lattice::ExportId id, const json& value, const json& request) {
    if (!isGroupSide(id)) return false;
    setGroupSide(id, value, gestureStart(request), Protocol::gestureKey(request));
    return true;
}

bool WorkspaceLayout::hasIncompatibleFollower(Lattice::ExportId source) const {
    for (Lattice::ExportId id = 0; id < nodes_.exports.size(); ++id) {
        const auto* link = nodes_.exports.link(id);
        if (!link || !protocol_.isActiveParameter(id)) continue;
        bool follows = false;
        auto current = id;
        while (const auto* next = nodes_.exports.link(current)) {
            if (next->target == source) {
                follows = true;
                break;
            }
            if (!protocol_.isActiveParameter(next->target)) break;
            current = next->target;
        }
        if (follows && !isGroupSide(id)) return true;
    }
    return false;
}

std::optional<WorkspaceLayout::FoldChange> WorkspaceLayout::foldCandidate(const GroupGeometry& group, int side,
                                                                          bool opening) const {
    const auto axis = side % 2;
    if (!group.occupied || !group.bounds.moves[side] || group.bounds.moves[(side + 2) % 4]) return std::nullopt;
    const auto window = nodes_.registry.require(group.owner).parent;
    const auto found = foldMetrics_.find(window);
    if (found == foldMetrics_.end() || found->second.generation != nodes_.registry.generation(window))
        return std::nullopt;
    const auto& [generation, extents, strips] = found->second;
    const auto measured = strips.find(nodes_.registry.require(group.owner).name);
    if (measured == strips.end()) return std::nullopt;
    const auto state = foldedState(group.owner);
    if (opening ? !foldedAlong(state, axis) : !state.empty()) return std::nullopt;
    if (!opening && nodes_.exports.value(nodes_.exports.find(group.owner, "tabs")).get<std::string>() == "none")
        return std::nullopt;
    const auto minimum = openMinimum(window, axis);
    const auto width = measured->second[axis] / extents[axis];
    if (width <= 0 || width >= minimum) return std::nullopt;
    const auto fixed = group.bounds.sides[(side + 2) % 4];
    const auto direction = side < 2 ? -1 : 1;
    const auto strip = fixed + direction * width;
    const auto threshold = fixed + direction * minimum;
    return FoldChange{group.owner, side, threshold, strip, extents[axis], width, opening};
}

std::optional<WorkspaceLayout::FoldPlan> WorkspaceLayout::boundaryFold(Lattice::ExportId source, bool increasing,
                                                                       std::span<const GroupGeometry> groups,
                                                                       std::optional<NodeId> preferred) const {
    const auto axis = sideAxis(nodes_.exports.get(source)->name);
    const auto expands = increasing ? axis + 2 : axis;
    const auto shrinks = (expands + 2) % 4;
    const auto further = [increasing](double a, double b) { return increasing ? a > b : a < b; };
    std::vector<FoldChange> opening, closing;
    for (const auto& group : groups) {
        if (auto change = foldCandidate(group, expands, true)) opening.push_back(*change);
        if (auto change = foldCandidate(group, shrinks, false)) closing.push_back(*change);
    }
    if (!opening.empty() && (!preferred || std::ranges::contains(opening, *preferred, &FoldChange::owner))) {
        auto threshold = opening.front().threshold;
        for (const auto& change : opening)
            if (further(change.threshold, threshold)) threshold = change.threshold;
        const auto range = sideRange(source, groups, opening);
        if (inSideRange(threshold, range)) return FoldPlan{std::move(opening), threshold, threshold, true, range};
    }
    std::optional<FoldPlan> nearest;
    for (const auto& candidate : closing) {
        if (preferred && candidate.owner != *preferred) continue;
        std::vector<FoldChange> changes;
        auto threshold = candidate.threshold;
        // Groups sharing one line can fold together when their strips end at the same coordinate.
        for (const auto& change : closing) {
            if (std::abs(change.strip - candidate.strip) > 1e-9) continue;
            changes.push_back(change);
            if (further(change.threshold, threshold)) threshold = change.threshold;
        }
        const auto range = sideRange(source, groups, changes);
        if (!inSideRange(candidate.strip, range)) continue;
        if (!nearest || further(nearest->threshold, threshold))
            nearest = FoldPlan{std::move(changes), threshold, candidate.strip, false, range};
    }
    return nearest;
}

std::optional<WorkspaceLayout::FoldPlan> WorkspaceLayout::boundaryFold(Lattice::ExportId source,
                                                                       bool increasing) const {
    return boundaryFold(source, increasing, windowGroups(source));
}

std::array<double, 2> WorkspaceLayout::resizeRange(Lattice::ExportId source) const {
    auto range = sideRange(source);
    for (const bool increasing : {false, true}) {
        if (const auto change = boundaryFold(source, increasing)) {
            const int limit = increasing ? 1 : 0;
            range[limit] = change->opening ? change->range[limit] : change->strip;
        }
    }
    return range;
}

json WorkspaceLayout::describeFold(const FoldChange& change, std::optional<double> gestureStartValue) const {
    const auto& group = nodes_.registry.require(change.owner);
    const auto axis = change.side % 2;
    const auto trailing = change.side >= 2;
    const auto previous =
        nodes_.exports.value(nodes_.exports.find(change.owner, GroupSides[change.side])).get<double>();
    const auto opposite = nodes_.exports.find(change.owner, GroupSides[(change.side + 2) % 4]);
    const auto fixed = nodes_.exports.value(opposite).get<double>();
    const auto currentSize = std::abs(previous - fixed);
    const auto start = gestureStartValue.value_or(previous);
    const auto startingSize = (start - fixed) * (trailing ? 1 : -1);
    const auto floor = openMinimum(group.parent, axis);
    const auto restoreSize = (inSideRange(start, {0.0, 1.0}) && startingSize >= std::max(currentSize, floor) - 1e-9)
                                 ? startingSize
                                 : currentSize;
    const auto previousEdge = nodes_.exports.value(nodes_.exports.find(change.owner, "edge")).get<std::string>();
    const auto previousTabs = readJsonParam(nodes_.exports.find(change.owner, "tabs"));
    json result{{"group", group.name},  {"threshold", change.threshold}, {"position", change.strip},
                {"tabs", previousTabs}, {"edge", previousEdge},          {"collapsed", json::object()}};
    if (change.opening) {
        const auto saved = foldedState(change.owner);
        if (const auto before = saved.find("before"); before != saved.end()) {
            result["tabs"] = before->at("tabs");
            result["edge"] = before->at("edge");
        }
        return result;
    }
    json next{{"axis", axis == 0 ? "x" : "y"}, {"size", restoreSize * change.extent}, {"trailing", trailing}};
    const bool sideways = previousEdge == "left" || previousEdge == "right";
    if ((axis == 0) != sideways) {
        next["before"] = {{"tabs", previousTabs}, {"edge", previousEdge}};
        if (axis == 0) result["tabs"] = "icons";
        result["edge"] = axis == 0 ? (trailing ? "left" : "right") : (trailing ? "top" : "bottom");
    }
    result["collapsed"] = std::move(next);
    return result;
}

json WorkspaceLayout::describeFoldPlan(const FoldPlan& plan) const {
    json groups = json::array();
    for (const auto& change : plan.changes) groups.push_back(describeFold(change));
    return {{"threshold", plan.threshold}, {"position", plan.strip}, {"groups", std::move(groups)}};
}

void WorkspaceLayout::applyFold(Lattice::ExportId source, const FoldPlan& plan, double position,
                                std::optional<double> gestureStartValue) {
    std::vector<json> descriptions;
    for (const auto& change : plan.changes) descriptions.push_back(describeFold(change, gestureStartValue));
    struct Restore {
        bool& flag;
        bool previous;
        ~Restore() { flag = previous; }
    } restore{recordingLayout_, std::exchange(recordingLayout_, true)};
    protocol_.inspector().set(source, Lattice::Value{position});
    for (size_t i = 0; i < plan.changes.size(); ++i) {
        for (const auto name : {"tabs", "edge", "collapsed"}) {
            const auto target = nodes_.exports.find(plan.changes[i].owner, name);
            if (const auto& next = descriptions[i].at(name); readJsonParam(target) != next)
                protocol_.inspector().set(target, Json::valueFromJson(next).value_or(Lattice::Value{}));
        }
    }
    ++layoutEdits_;
    protocol_.invalidateStructure();
}

bool WorkspaceLayout::resizeFold(Lattice::ExportId source, double value, std::optional<double> gestureStartValue) {
    if (!inSideRange(value, {0.0, 1.0})) return false;
    const auto previous = nodes_.exports.value(source).get<double>();
    if (value == previous) return false;
    const auto increasing = value > previous;
    const auto change = boundaryFold(source, increasing);
    if (!change) return false;
    const auto fromThreshold = (increasing ? value - change->threshold : change->threshold - value);
    constexpr double tolerance = 1e-9;
    if (hasIncompatibleFollower(source)) return false;
    if (change->opening) {
        if (!inSideRange(value, change->range)) return false;
        if (fromThreshold < -tolerance) return true;
    } else if (fromThreshold <= tolerance) {
        return false;
    }
    applyFold(source, *change, change->opening ? value : change->strip, gestureStartValue);
    return true;
}

bool WorkspaceLayout::snapBoundary(Lattice::ExportId id, Lattice::ExportId expectedSource, double value,
                                   const std::string& coalesce) {
    if (!isGroupSide(id)) return false;
    const auto link = protocol_.traceParamLink(id);
    if (link.state != Protocol::LinkState::Ready || link.source != expectedSource ||
        hasIncompatibleFollower(link.source))
        return false;
    // A refused write, a fold, or another editor may have changed where the gesture ended.
    if (nodes_.exports.value(link.source).get<double>() != value) return false;
    const auto reach = snapPx_;
    const auto& source = *nodes_.exports.get(link.source);
    const auto axis = sideAxis(source.name);
    const auto window = nodes_.registry.require(source.owner).parent;
    const auto metrics = foldMetrics_.find(window);
    if (metrics == foldMetrics_.end() || metrics->second.generation != nodes_.registry.generation(window)) return false;
    const auto range = sideRange(link.source);
    const auto groups = windowGroups(link.source);
    const auto extent = metrics->second.extent[axis];
    auto distance = static_cast<double>(reach) + 1e-9;
    std::optional<double> target;
    const auto consider = [&](double edge) {
        const auto gap = std::abs(value - edge) * extent;
        if ((reach == 0 && gap != 0) || gap > distance || !inSideRange(edge, range)) return;
        if (target && gap >= std::abs(value - *target) * extent) return;
        target = edge;
        distance = gap;
    };
    for (const auto& group : groups) {
        if (!group.occupied) continue;
        for (const auto side : {axis, axis + 2}) {
            if (!group.bounds.moves[side]) continue;
            const auto facing = (side + 2) % 4;
            for (const auto& neighbor : groups) {
                if (neighbor.owner == group.owner || !neighbor.occupied) continue;
                const auto overlaps = overlapsAcross(group.bounds, neighbor.bounds, axis);
                for (const auto otherSide : {facing, side}) {
                    const auto edge = neighbor.bounds.sides[otherSide];
                    if (neighbor.bounds.moves[otherSide] || (overlaps && (side >= 2 ? edge < value : edge > value)))
                        continue;
                    if (sharesBoundary(group.bounds, side, neighbor.bounds, otherSide)) consider(edge);
                }
            }
            consider(side >= 2 ? 1.0 : 0.0);
        }
    }
    if (!target) return false;
    auto group = nodes_.mutations.group("layout", "layout", coalesce);
    if (*target != value) protocol_.inspector().set(link.source, Lattice::Value{*target});
    const bool joined = joinBoundaryContacts(link.source);
    return *target != value || joined;
}

void WorkspaceLayout::recordFoldMetrics(const json& metrics) {
    for (const auto& item : metrics) {
        const auto window = instances_.child("Window", item.at("window").get<std::string>());
        if (!window) continue;
        const auto extent = item.at("extent").get<std::array<double, 2>>();
        const auto minimum = item.at("minimum").get<std::array<double, 2>>();
        const auto positive = [](double value) { return std::isfinite(value) && value > 0; };
        if (!std::ranges::all_of(extent, positive) || !std::ranges::all_of(minimum, positive)) continue;
        const std::array normalized{minimum[0] / extent[0], minimum[1] / extent[1]};
        const auto generation = nodes_.registry.generation(*window);
        FoldMetrics updated{generation, extent, {}};
        for (const auto& [group, strip] : item.at("strips").items()) {
            if (const auto value = strip.get<std::array<double, 2>>(); std::ranges::all_of(value, positive))
                updated.strips.emplace(group, value);
        }
        auto& previous = foldMetrics_[*window];
        auto& previousMinimum = groupMinimum_[*window];
        if (previous.generation == generation && previous.extent == updated.extent &&
            previous.strips == updated.strips && previousMinimum.size == normalized)
            continue;
        previous = std::move(updated);
        previousMinimum = {generation, normalized};
        protocol_.markRulesChanged();
        protocol_.invalidateStructure();
    }
}

json WorkspaceLayout::foldGesture(const json& request) {
    if (request.at("layoutEdits").get<uint64_t>() != layoutEdits_ ||
        request.at("layoutRevision").get<uint64_t>() != layoutRevision_)
        return false;
    const auto group = findGroup(request.at("group").get<std::string>());
    if (!group) return false;
    const auto id = nodes_.exports.find(group->id(), request.at("side").get<std::string>());
    if (!isGroupSide(id)) return false;
    const auto axis = sideAxis(nodes_.exports.get(id)->name);
    const auto window = nodes_.registry.require(group->id()).parent;
    const auto metrics = foldMetrics_.find(window);
    if (metrics == foldMetrics_.end() || metrics->second.generation != nodes_.registry.generation(window)) return false;
    const auto start = request.at("start").get<double>();
    const auto tolerance = 0.5001 / metrics->second.extent[axis];
    const auto& edges = request.at("edges");
    const auto matching = [&](const auto& groups, const auto& expected) {
        size_t moving = 0;
        for (const auto& groupItem : groups) {
            if (!groupItem.occupied) continue;
            for (const auto side : {axis, axis + 2}) {
                if (!groupItem.bounds.moves[side]) continue;
                if (!expected.contains(sideAddress(groupItem.sides[side])) ||
                    std::abs(groupItem.bounds.sides[side] - start) > tolerance)
                    return false;
                ++moving;
            }
        }
        return moving != 0 && moving == expected.size();
    };
    if (request.value("preview", false)) {
        json preview = json::object();
        for (const bool increasing : {false, true}) {
            const auto direction = increasing ? "increasing" : "decreasing";
            const auto expected =
                (edges.is_object() ? edges.at(direction) : edges).get<std::unordered_set<std::string>>();
            const auto groups = windowGroups(id, &expected);
            if (!matching(groups, expected)) continue;
            if (const auto plan = boundaryFold(id, increasing, groups); plan && !plan->opening)
                preview[direction] = describeFoldPlan(*plan);
        }
        return preview;
    }

    const auto source = protocol_.traceParamLink(id);
    if (source.state != Protocol::LinkState::Ready) return false;
    const auto expected = edges.get<std::unordered_set<std::string>>();
    if (!matching(windowGroups(source.source), expected)) return false;
    auto layoutScope = nodes_.mutations.group("layout", "layout");
    return resizeFold(source.source, request.at("position").get<double>());
}

bool WorkspaceLayout::toggleFold(const json& request) {
    if (request.at("layoutEdits").get<uint64_t>() != layoutEdits_ ||
        request.at("layoutRevision").get<uint64_t>() != layoutRevision_)
        return false;
    const auto group = findGroup(request.at("group").get<std::string>());
    return group && toggleFold(group->id(), request.at("side").get<std::string>());
}

bool WorkspaceLayout::toggleFold(NodeId group, std::string_view side) {
    const auto target = nodes_.exports.find(group, side);
    if (!isGroupSide(target)) return false;
    const auto axis = sideAxis(nodes_.exports.get(target)->name);
    const auto source = protocol_.traceParamLink(target);
    if (source.state != Protocol::LinkState::Ready || hasIncompatibleFollower(source.source)) return false;
    const auto state = foldedState(group);
    const auto opening = foldedAlong(state, axis);
    const auto groups = windowGroups(source.source);
    const auto geometry = std::ranges::find(groups, group, &GroupGeometry::owner);
    if (geometry == groups.end()) return false;
    const bool trailing = target == geometry->sides[axis + 2];
    const auto plan = boundaryFold(source.source, trailing == opening, groups, group);
    if (!plan || plan->opening != opening) return false;
    auto position = plan->strip;
    if (opening) {
        const auto& change = *std::ranges::find(plan->changes, group, &FoldChange::owner);
        const auto direction = trailing ? 1 : -1;
        const auto fixed = geometry->bounds.sides[(change.side + 2) % 4];
        position = std::clamp(fixed + direction * state.at("size").get<double>() / change.extent, plan->range[0],
                              plan->range[1]);
        if (direction * (position - plan->threshold) < -1e-9) return false;
    }
    auto layoutScope = nodes_.mutations.group("layout", "layout");
    applyFold(source.source, *plan, position);
    return true;
}

void WorkspaceLayout::setLinked(Lattice::ExportId id, Lattice::ExportId expectedSource, const json& value,
                                std::optional<double> start, const std::string& coalesce) {
    if (!protocol_.isActiveParameter(id) || !nodes_.exports.link(id))
        throw Failure("Link", "The parameter has no link");
    const auto link = protocol_.traceParamLink(id);
    if (link.state != Protocol::LinkState::Ready || link.source != expectedSource)
        throw Failure("Link", "The source cannot be edited through this link");
    if (value.is_string() && value.get_ref<const std::string&>().starts_with('&'))
        throw Failure("Type", "Expected a value for the source");
    if (value.is_number() && hasIncompatibleFollower(link.source))
        throw Failure("Link", "A dependent boundary uses an incompatible link");
    std::optional<Lattice::Mutations::GroupScope> group;
    if (isGroupSide(link.source)) {
        group.emplace(nodes_.mutations.group("layout", "layout", coalesce));
    } else if (!coalesce.empty()) {
        const auto* entry = nodes_.exports.get(link.source);
        group.emplace(nodes_.mutations.group(entry ? entry->name : "param", "param", coalesce));
    }
    if (isGroupSide(link.source)) {
        if (!value.is_number()) throw Failure("Type", "Expected a coordinate");
        if (resizeFold(link.source, value.get<double>(), start)) return;
        if (!inSideRange(value.get<double>(), sideRange(link.source))) rejectSideRange();
    } else if (value.is_object() && value.contains("range") && readJsonParam(link.source).is_number()) {
        throw Failure("Type", "Expected a value for the source");
    }
    if (value.is_object() && value.contains("range") && value.contains("value") && value.at("value").is_null())
        throw Failure("Type", "value must have the parameter's type");
    protocol_.inspector().set(link.source, Json::valueFromJson(value).value_or(Lattice::Value{}));
    if (!start && isGroupSide(link.source)) joinBoundaryContacts(link.source);
}

void WorkspaceLayout::rebindSide(Lattice::ExportId id, std::string_view path) {
    if (!isGroupSide(id)) throw Failure("Link", "Expected a group side");
    if (hasIncompatibleFollower(id)) throw Failure("Link", "The group side has a dependent outside the layout");
    const auto axis = sideAxis(nodes_.exports.get(id)->name);
    for (const auto& group : windowGroups(id)) {
        for (const auto side : {axis, axis + 2}) {
            const auto target = group.sides[side];
            if (protocol_.exportPath(target) != path) continue;
            if (followsSide(target, id)) throw Failure("Link", "The link would cycle");
            if (protocol_.traceParamLink(target).state != Protocol::LinkState::Ready)
                throw Failure("Link", "The requested target has an unavailable source");
            if (!inSideRange(nodes_.exports.value(target).get<double>(), sideRange(id))) rejectSideRange();
            linkSide(id, target);
            return;
        }
    }
    throw Failure("Link", "Choose a side of the same axis in this window");
}

bool WorkspaceLayout::joinContact(Lattice::ExportId source, const GroupGeometry& group, int side,
                                  const std::vector<GroupGeometry>& groups) {
    if (!group.bounds.moves[side]) return false;
    bool joined = false;
    for (const auto& neighbor : groups) {
        if (&neighbor == &group || !neighbor.occupied) continue;
        for (const auto otherSide : {(side + 2) % 4, side}) {
            if (group.bounds.sides[side] != neighbor.bounds.sides[otherSide] ||
                !sharesBoundary(group.bounds, side, neighbor.bounds, otherSide))
                continue;
            const auto root = sideRoot(neighbor.sides[otherSide]);
            if (root != source && !hasIncompatibleFollower(root)) {
                linkSide(root, source);
                joined = true;
            }
        }
    }
    return joined;
}

bool WorkspaceLayout::joinBoundaryContacts(Lattice::ExportId source) {
    const auto axis = sideAxis(nodes_.exports.get(source)->name);
    const auto groups = windowGroups(source);
    bool joined = false;
    for (const auto& group : groups) {
        if (!group.occupied) continue;
        joined |= joinContact(source, group, axis, groups);
        joined |= joinContact(source, group, axis + 2, groups);
    }
    return joined;
}

void WorkspaceLayout::setGroupSide(Lattice::ExportId id, const json& value, std::optional<double> start,
                                   const std::string& coalesce) {
    auto group = nodes_.mutations.group("layout", "layout", coalesce);
    const auto* next = &value;
    const bool rangeEdit = value.is_object() && value.contains("range") && value.contains("value");
    if (rangeEdit) {
        if (value.at("value").is_null()) throw Failure("Type", "value must have the parameter's type");
        next = &value.at("value");
    }
    bool joins = false;
    if (next->is_number()) {
        const auto coordinate = next->get<double>();
        if (!rangeEdit && !nodes_.exports.link(id) && resizeFold(id, coordinate, start)) return;
        const auto [min, max] = sideRange(id, !rangeEdit);
        if (!inSideRange(coordinate, {min, max})) rejectSideRange();
        joins = !start && !rangeEdit && !nodes_.exports.link(id);
    }
    protocol_.inspector().set(id, Json::valueFromJson(value).value_or(Lattice::Value{}));
    if (joins) joinBoundaryContacts(id);
}

json WorkspaceLayout::panelTree(json& groups, const json* panelViews) const {
    // A pre-hierarchy profile has its panels directly under Wgui until its saved grid is restored.
    auto panels = instances_.list("Panel");
    for (auto& panel : panels) {
        panel.erase("group");
        panel["generation"] =
            nodes_.registry.generation(*instances_.child("Panel", panel.at("name").get<std::string>()));
    }
    auto* barCatalog = bars_ ? bars_() : nullptr;
    for (const auto window : children(instances_.id(), nodes_.blueprints.id<Window>())) {
        const auto windowName = nodes_.registry.require(window).name;
        const Instances parent{nodes_, window};
        for (auto group : parent.list("Group")) {
            const auto name = group.at("name").get<std::string>();
            const auto contents = *parent.under("Group", name);
            for (auto panel : contents.list("Panel")) {
                panel["group"] = name;
                panel["window"] = windowName;
                panel["generation"] =
                    nodes_.registry.generation(*contents.child("Panel", panel.at("name").get<std::string>()));
                panels.push_back(std::move(panel));
            }
            auto links = json::object();
            const auto groupId = *parent.child("Group", name);
            for (const auto side : GroupSides) {
                const auto id = nodes_.exports.find(groupId, side);
                if (const auto* link = nodes_.exports.link(id); link && sameSideAxis(id, link->target))
                    links[side] = sideAddress(link->target);
            }
            group["links"] = std::move(links);
            group["window"] = windowName;
            if (panelViews && barCatalog) {
                if (auto bar = barCatalog->project(
                        Lattice::TreeView{nodes_}, ::ExportsView{nodes_}, instances_.id(), "group", name, *panelViews,
                        [this](Lattice::ExportId exportId) { return protocol_.describeLink(exportId); });
                    !bar.is_null())
                    group["titleBar"] = std::move(bar);
            }
            groups.push_back(std::move(group));
        }
    }
    return panels;
}

void WorkspaceLayout::removeEmptyWindow(NodeId window) {
    const auto& model = *static_cast<const Window*>(nodes_.registry.require(window).object.ptr);
    if (!model.openWhenEmpty && children(window, nodes_.blueprints.id<Group>()).empty())
        nodes_.builder.del(instances_.id(), window);
}

void WorkspaceLayout::newWindow() {
    std::string name;
    do { name = std::format("window-{}", nextWindow_++); } while (instances_.has("Window", name));
    instances_.add("Window", name);
    const auto id = *instances_.child("Window", name);
    static_cast<Window*>(nodes_.registry.require(id).object.ptr)->openWhenEmpty = true;
    protocol_.invalidateStructure();
}

void WorkspaceLayout::windowCommand(const std::string& name, std::string_view command) {
    if (name.empty() || !instances_.child("Window", name)) throw std::invalid_argument("Unknown window");
    protocol_.broadcast(json{{"event", "windowCommand"}, {"window", name}, {"command", std::string(command)}});
}

void WorkspaceLayout::arrangeTree(const json& layoutSpec) {
    struct Record {
        bool& flag;
        ~Record() { flag = false; }
    } record{recordingLayout_};
    recordingLayout_ = true;
    struct Target {
        std::string window, name, active;
        json geometry;
        std::vector<NodeId> panels;
    };
    std::vector<std::string> windows;
    std::vector<Target> targets;
    std::unordered_set<std::string> windowNames, groupNames;
    std::unordered_set<NodeId> included;
    for (const auto& entry : layoutSpec.get_ref<const json::array_t&>()) {
        const auto window = entry.at("name").get<std::string>();
        if (window.empty() || !windowNames.insert(window).second)
            throw std::invalid_argument("Repeated or empty layout window name");
        windows.push_back(window);
        for (const auto& group : entry.at("groups").get_ref<const json::array_t&>()) {
            const auto name = group.at("name").get<std::string>();
            if (name.empty() || !groupNames.insert(name).second)
                throw std::invalid_argument("Repeated or empty layout group name");
            Target target{
                window, name, group.value("active", std::string{}), group.value("geometry", json::object()), {}};
            if (!target.geometry.is_object()) throw std::invalid_argument("Expected group geometry");
            for (const auto& panel : group.at("panels").get_ref<const json::array_t&>()) {
                const auto instance = findPanel(panel.get<std::string>());
                if (!instance || !included.insert(instance->id()).second)
                    throw std::invalid_argument("Unknown or repeated panel in layout");
                target.panels.push_back(instance->id());
            }
            targets.push_back(std::move(target));
        }
    }
    if (!windowNames.contains("main")) throw std::invalid_argument("The layout needs a main window");

    const auto windowType = nodes_.blueprints.id<Window>();
    const auto groupType = nodes_.blueprints.id<Group>();
    const auto panelType = nodes_.blueprints.id<Panel>();
    std::unordered_map<std::string, NodeId> existing;
    for (const auto window : children(instances_.id(), windowType))
        for (const auto group : children(window, groupType))
            if (!existing.emplace(nodes_.registry.require(group).name, group).second)
                throw std::invalid_argument("The workspace has duplicate group names");

    auto build = nodes_.builder.begin();
    struct Position { NodeId node, parent, before; };
    std::vector<Position> moved;
    moved.reserve(targets.size() + included.size());
    const auto move = [&](NodeId id, NodeId owner, NodeId before = Lattice::InvalidNodeId) {
        const auto previous = nodes_.registry.require(id).parent;
        const auto siblings = nodes_.registry.children(previous);
        const auto following = std::next(std::ranges::find(siblings, id));
        const auto next = following == siblings.end() ? Lattice::InvalidNodeId : *following;
        if (previous == owner && next == before) return;
        nodes_.builder.move(id, owner, before);
        moved.push_back({id, previous, next});
    };
    const auto create = [&](const Instances& owner, const auto& name, std::string_view type) {
        if (const auto id = owner.child(type, name)) return *id;
        return build.add(owner.id(), nodes_.blueprints.find(std::format("Wgui::{}", type)), name);
    };
    std::unordered_map<std::string, NodeId> destination;
    for (const auto& window : windows) destination.emplace(window, create(instances_, window, "Window"));
    for (const auto& target : targets)
        if (!existing.contains(target.name))
            existing.emplace(target.name,
                             create(Instances{nodes_, destination.at(target.window)}, target.name, "Group"));
    try {
        for (const auto& target : targets) {
            const auto owner = destination.at(target.window);
            const auto group = existing.at(target.name);
            if (nodes_.registry.require(group).parent != owner) move(group, owner);
            auto before = Lattice::InvalidNodeId;
            for (const auto panel : target.panels | std::views::reverse) {
                if (before != Lattice::InvalidNodeId || nodes_.registry.require(panel).parent != group)
                    move(panel, group, before);
                before = panel;
            }
        }
    } catch (...) {
        for (const auto& [node, parent, before] : moved | std::views::reverse)
            nodes_.builder.move(node, parent, before);
        throw;
    }
    build.commit();

    for (const auto& target : targets) {
        const Instances window{nodes_, destination.at(target.window)};
        auto params = target.geometry;
        params["active"] = target.active;
        const auto group = existing.at(target.name);
        const auto links = target.geometry.value("links", json::object());
        for (const auto side : GroupSides) {
            if (!params.contains(side)) continue;
            const auto id = nodes_.exports.find(group, side);
            if (links.contains(side) ||
                (!nodes_.exports.link(id) && Json::toJson(nodes_.exports.value(id)) == params.at(side)))
                params.erase(std::string(side));
        }
        window.set("Group", target.name, params);
    }
    for (const auto& target : targets) {
        const auto links = target.geometry.value("links", json::object());
        for (const auto& [side, address] : links.items()) {
            const auto [group, edge] = splitSide(address.get_ref<const std::string&>());
            const auto from = nodes_.exports.find(existing.at(target.name), side);
            const auto to = nodes_.exports.find(existing.at(std::string(group)), edge);
            linkSide(from, to);
        }
    }
    for (const auto window : children(instances_.id(), windowType)) {
        for (const auto group : children(window, groupType))
            if (!groupNames.contains(nodes_.registry.require(group).name) && children(group, panelType).empty())
                nodes_.builder.del(window, group);
        if (!windowNames.contains(nodes_.registry.require(window).name)) removeEmptyWindow(window);
    }
    protocol_.invalidateStructure();
}

void WorkspaceLayout::addPanel(const std::string& name, const std::string& kind, const std::string& groupName,
                               const std::string& windowName) {
    if (findPanel(name)) throw std::invalid_argument("The panel already exists");
    auto group = findGroup(groupName);
    if (!group) group.emplace(ensure(ensure(instances_, "Window", windowName), "Group", groupName));
    group->add("Panel", name);
    group->set("Panel", name, json{{"kind", kind}});
}

std::optional<NodeId> WorkspaceLayout::removePanel(const std::string& name, std::optional<uint64_t> generation) {
    const auto panel = findPanel(name);
    if (!panel || (generation && nodes_.registry.generation(panel->id()) != *generation)) return std::nullopt;
    const auto parent = nodes_.registry.require(panel->id()).parent;
    nodes_.builder.del(parent, panel->id());
    return parent;
}

void WorkspaceLayout::closePanel(const std::string& name, int64_t generation) {
    const auto parent = removePanel(name, uint64_t(generation));
    if (!parent) throw std::invalid_argument("The panel instance is no longer open");
    const auto active = nodes_.exports.find(*parent, "active");
    if (active != Lattice::InvalidExportId && nodes_.exports.value(active).get<std::string>() == name) {
        const auto remaining = children(*parent, nodes_.blueprints.id<Panel>());
        const auto next = remaining.empty() ? std::string{} : nodes_.registry.require(remaining.front()).name;
        (void)nodes_.exports.set(active, Lattice::Value{next});
    }
    layoutStructureEdit_ = ++layoutEdits_;
    protocol_.invalidateStructure();
}

std::string WorkspaceLayout::activatePanel(const std::string& kind, const std::string& preferredGroup,
                                           const std::string& windowName, bool newInstance) {
    const auto views = catalogViews_();
    if (!std::ranges::any_of(views, [&](const auto& view) { return view.value("kind", "") == kind; }))
        throw std::invalid_argument("Unknown panel kind");
    const auto window = ensure(instances_, "Window", windowName);
    const auto groupType = nodes_.blueprints.id<Group>();
    const auto panelType = nodes_.blueprints.id<Panel>();
    const auto panelIn = [&](NodeId windowId) -> std::optional<std::pair<NodeId, std::string>> {
        for (const auto group : children(windowId, groupType))
            for (const auto id : children(group, panelType)) {
                if (nodes_.exports.value(nodes_.exports.find(id, "kind")).get<std::string>() == kind)
                    return std::pair{group, nodes_.registry.require(id).name};
            }
        return std::nullopt;
    };
    if (!newInstance) {
        auto existing = panelIn(window.id());
        for (const auto other : children(instances_.id(), nodes_.blueprints.id<Window>())) {
            if (existing) break;
            if (other != window.id()) existing = panelIn(other);
        }
        if (existing) {
            const auto& [owner, name] = *existing;
            const auto& group = nodes_.registry.require(owner);
            Instances{nodes_, group.parent}.set("Group", group.name, json{{"active", name}});
            const auto fold = foldedState(owner);
            if (fold.is_object() && fold.contains("trailing")) {
                const bool trailing = fold.at("trailing").get<bool>();
                if (foldedAlong(fold, 0)) toggleFold(owner, trailing ? "right" : "left");
                if (foldedAlong(fold, 1)) toggleFold(owner, trailing ? "bottom" : "top");
            }
            return name;
        }
    }

    std::string groupName = preferredGroup;
    if (!window.has("Group", groupName)) {
        const auto groups = children(window.id(), groupType);
        if (!groups.empty())
            groupName = nodes_.registry.require(groups.front()).name;
        else if (findGroup(groupName)) {
            const auto prefix = groupName + "-" + windowName;
            groupName = prefix;
            for (size_t index = 2; findGroup(groupName); ++index) groupName = std::format("{}-{}", prefix, index);
        }
    }
    std::string name;
    for (size_t index = 1;; ++index) {
        name = std::format("{}-{}", kind, index);
        if (!findPanel(name)) break;
    }
    addPanel(name, kind, groupName, windowName);
    window.set("Group", groupName, json{{"active", name}});
    return name;
}

std::optional<json> WorkspaceLayout::dispatchOp(std::string_view op, const json& request) {
    if (op == "addPanel") {
        addPanel(request.at("name").get<std::string>(), request.at("kind").get<std::string>(),
                 request.value("group", std::string("unassigned")), request.value("window", std::string("main")));
        return json(nullptr);
    }
    if (op == "removePanel") {
        removePanel(request.at("name").get<std::string>());
        return json(nullptr);
    }
    if (op == "arrangeTree") {
        if (request.value("layoutEdits", layoutEdits_) != layoutEdits_ ||
            request.value("layoutRevision", layoutRevision_) != layoutRevision_)
            throw Failure("StaleLayout", "The workspace has changed");
        {
            auto layoutScope = nodes_.mutations.group("layout", "layout");
            arrangeTree(request.at("windows"));
        }
        if (const auto metrics = request.find("foldMetrics"); metrics != request.end()) recordFoldMetrics(*metrics);
        if (const auto changes = request.find("layoutChanges"); changes != request.end())
            layoutChanges_ = std::max<int64_t>(0, changes->get<int64_t>());
        return json(nullptr);
    }
    if (op == "foldBoundary") return foldGesture(request);
    if (op == "toggleFold") return json(toggleFold(request));
    if (op == "snapBoundary")
        return json(snapBoundary(request.at("id").get<Lattice::ExportId>(),
                                 request.at("source").get<Lattice::ExportId>(), request.at("value").get<double>(),
                                 Protocol::gestureKey(request)));
    if (op == "setWindow") {
        const auto name = request.at("name").get<std::string>();
        if (!instances_.has("Window", name)) instances_.add("Window", name);
        instances_.set("Window", name, request.at("state"));
        return json(nullptr);
    }
    if (op == "windowState") {
        const auto name = request.at("name").get<std::string>();
        recordWindow(name, request.at("state"), request.value("revision", 0ull));
        if (const auto minimum = request.find("groupMinimum"); minimum != request.end()) {
            const auto limits = minimum->get<std::array<double, 2>>();
            const auto window = *instances_.child("Window", name);
            if (std::ranges::all_of(limits, [](double value) { return std::isfinite(value) && value > 0; })) {
                const auto generation = nodes_.registry.generation(window);
                const auto metrics = foldMetrics_.find(window);
                // Once reported, a viewport and its minima follow the same saved geometry.
                if (metrics == foldMetrics_.end() || metrics->second.generation != generation) {
                    auto& previous = groupMinimum_[window];
                    if (previous.generation != generation || previous.size != limits) {
                        previous = {generation, limits};
                        protocol_.markRulesChanged();
                        protocol_.invalidateStructure();
                    }
                }
            }
        }
        return json(nullptr);
    }
    if (op == "removeWindow") {
        const auto name = request.at("name").get<std::string>();
        if (const auto window = instances_.under("Window", name)) {
            const auto groups = children(window->id(), nodes_.blueprints.id<Group>());
            if (std::ranges::any_of(
                    groups, [&](auto group) { return !children(group, nodes_.blueprints.id<Panel>()).empty(); }))
                throw std::invalid_argument("The window still contains panels");
            for (const auto group : groups) nodes_.builder.del(window->id(), group);
            static_cast<Window*>(nodes_.registry.require(window->id()).object.ptr)->openWhenEmpty = false;
            removeEmptyWindow(window->id());
            protocol_.invalidateStructure();
        }
        return json(nullptr);
    }
    if (op == "setLinked") {
        setLinked(request.at("id").get<Lattice::ExportId>(), request.at("source").get<Lattice::ExportId>(),
                  request.at("value"), gestureStart(request), Protocol::gestureKey(request));
        return json(nullptr);
    }
    if (op == "rebindSide") {
        rebindSide(request.at("id").get<Lattice::ExportId>(), request.at("path").get_ref<const std::string&>());
        return json(nullptr);
    }
    return std::nullopt;
}

Lattice::ParamResult WorkspaceLayout::loadLayout(Lattice::DocumentIO& io, const std::filesystem::path& file) {
    try {
        const auto document = io.read(file);
        auto parsed = parseLayout(Json::toJson(Lattice::Value(document.root())));
        parsed["source"] = file.stem().string();
        parsed["revision"] = ++layoutRevision_;
        layout_ = std::move(parsed);
        layoutChanges_ = 0;
        protocol_.invalidateStructure();
        return {};
    } catch (const std::exception& error) {
        return Lattice::reject(Lattice::ParamError::Invalid,
                               std::format("{}: {}", file.filename().string(), error.what()));
    }
}

Lattice::Document WorkspaceLayout::captureLayout() const {
    auto groups = json::array();
    const auto panels = panelTree(groups);
    for (auto& group : groups) {
        const auto& name = group.at("name");
        if (std::ranges::any_of(
                panels, [&](const auto& panel) { return panel.contains("group") && panel.at("group") == name; }))
            continue;
        const auto prefix = name.get<std::string>() + '.';
        const auto referenced = std::ranges::any_of(groups, [&](const auto& candidate) {
            return std::ranges::any_of(candidate.at("links"), [&](const auto& link) {
                return link.template get_ref<const std::string&>().starts_with(prefix);
            });
        });
        if (referenced || !group.at("links").empty()) continue;
        for (const auto side : GroupSides) group[side] = 0;
        group["collapsed"] = json::object();
    }
    const auto tree = Wgui::captureLayout(layout_, instances_.list("Window"), groups);
    (void)parseLayout(tree);
    return Lattice::Document{Json::valueFromJson(tree)->get<Lattice::Object>()};
}

std::optional<Platform::WindowBox> WorkspaceLayout::windowBox(const std::string& name) const {
    const auto id = instances_.child("Window", name);
    if (!id) return std::nullopt;
    const auto* window = static_cast<const Window*>(nodes_.registry.require(*id).object.ptr);
    if (!window || !window->placed) return std::nullopt;
    return Platform::WindowBox{window->position.x, window->position.y, window->size.x, window->size.y};
}

} // namespace Wgui
