#include "Bridge.hpp"
#include "FrameSource.hpp"
#include "GroupBounds.hpp"
#include "HandleChannel.hpp"
#include "Inspector.hpp"
#include "Instances.hpp"
#include "Json.hpp"
#include "Layout.hpp"
#include "Locale.hpp"
#include "Panel.hpp"
#include "PageInput.hpp"
#include "PanelSet.hpp"
#include "Transport.hpp"

#include <actions/ActionRouter.hpp>
#include <stdio/FileVariants.hpp>
#include <stdio/IOSubsystem.hpp>
#include <stdio/Json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <iterator>
#include <random>
#include <ranges>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace Wgui {
namespace {
using Lattice::NodeId;
using Lattice::NodeState;
using nlohmann::json;
using Clock = std::chrono::steady_clock;

constexpr int ProtocolVersion = 2;
constexpr double DefaultHz = 5;
constexpr double MaxHz = 60;
constexpr auto StructurePeriod = std::chrono::milliseconds(250);
constexpr auto LocalePollPeriod = std::chrono::milliseconds(500);
constexpr auto PeakPeriod = std::chrono::seconds(1);

std::string randomToken() {
    std::random_device device;
    std::string token;
    for (int i = 0; i < 8; ++i) token += std::format("{:08x}", static_cast<uint32_t>(device()));
    return token;
}

struct Watch {
    Clock::duration period;
    Clock::time_point next;
    std::string last;
    std::string link; // the link last sent, dumped
    std::optional<size_t> referenceCount = std::nullopt;
};

struct Client { std::unordered_map<Lattice::ExportId, Watch> watches; };
using ReferenceCounts = std::unordered_map<Lattice::ExportId, size_t>;

// Frames of an area (the layer under a window, or a panel) for the client that opened it, pushed every tick of the
// frame loop while the page keeps up.
struct Stream {
    uint64_t client = 0;
    uint32_t id = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    double hz = 60;
    bool panel = false;     // the area is a panel, not the layer under a window
    bool shareable = false; // the page takes shared GPU buffers
    bool sharing = false;   // and the source hands them
    Lattice::BlueprintId implementation = Lattice::InvalidBlueprintId; // what draws it
    bool sized = false;
    int unshown = 0; // sent, not yet shown by the page
};

constexpr std::string_view SourceType = "FrameSourceAPI";
// Frames the page may be behind by: one on the way, one waiting for its screen.
constexpr int MaxUnshown = 2;
constexpr auto IdlePeriod = std::chrono::milliseconds(16);
// A frame message: u32 stream, width, height, 0; u64 number; then the pixels (little-endian).
constexpr size_t FrameHeader = 24;
}

struct Bridge::State {
    std::string token = randomToken();
    Transport transport{token};
    HandleChannel handles{token};
    // Area of every stream ever opened: a shared buffer comes back after its stream may be gone.
    std::unordered_map<uint32_t, std::pair<std::string, bool>> streamAreas;
    Inspector inspector;
    Instances instances;
    std::unordered_map<uint64_t, Client> clients;
    std::unordered_map<std::string, Stream> streams;
    uint32_t nextStream = 1;
    uint64_t revision = 0;
    std::string structure;
    json snapshot = json::object();
    json layout = nullptr;
    uint64_t layoutRevision = 0;
    int64_t layoutChanges = 0;
    Clock::time_point nextStructure{};
    Clock::time_point nextLocalePoll{};
    Clock::time_point peakStart = Clock::now();
    std::unique_ptr<LocaleCatalog> locales;

    Lattice::NodeSystem& nodes;
    ActionRouter& router;
    PageInput& input;
    bool panelSetsAdded = false;
    bool rulesChanged = false;
    std::unordered_set<Lattice::ExportId> changedParams;
    bool recordingLayout = false;
    uint64_t layoutEdits = 0;
    uint64_t layoutStructureEdit = 0;
    struct GeometryRequest {
        uint64_t generation = 0;
        uint64_t revision = 0;
        json values = json::object();
    };
    std::unordered_map<NodeId, GeometryRequest> geometryRequests;
    struct GroupMinimum {
        uint64_t generation;
        std::array<double, 2> size;
    };
    std::unordered_map<NodeId, GroupMinimum> groupMinimum;
    uint64_t geometryRevision = 0;
    bool observingWindow = false;
    uint64_t parameterObserver;

    State(Lattice::NodeSystem& system, Inspector view, Instances children, ActionRouter& binds, PageInput& page)
        : inspector(std::move(view)), instances(std::move(children)), nodes(system), router(binds), input(page),
          parameterObserver(nodes.exports.observeParameters([this](auto id, Lattice::ParamChange change) {
              if (!clients.empty()) changedParams.insert(id);
              if (change == Lattice::ParamChange::Range) rulesChanged = true;
              if (!observingWindow && change != Lattice::ParamChange::Remove && change != Lattice::ParamChange::Range)
                  windowParameterChanged(id);
              if (!recordingLayout && change != Lattice::ParamChange::Remove && change != Lattice::ParamChange::Range)
                  layoutParameterChanged(id);
          })) {
        router.registerInput(input);
    }
    ~State() {
        nodes.exports.unobserveParameters(parameterObserver);
        router.unregisterInput(input);
    }

    void send(uint64_t client, const json& message) {
        transport.send(client, message.dump(-1, ' ', false, json::error_handler_t::replace));
    }

    static bool isBoundsParameter(std::string_view name) { return name == "position" || name == "size"; }

    static bool isWindowGeometry(std::string_view name) { return isBoundsParameter(name) || name == "state"; }

    void layoutParameterChanged(Lattice::ExportId id) {
        const auto* entry = nodes.exports.get(id);
        if (!entry) return;
        if (entry->owner == instances.id() && entry->name == "snap_px") {
            nextStructure = {};
            return;
        }
        const auto* node = nodes.registry.get(entry->owner);
        if (!node || !nodes.ops.isUnder(entry->owner, instances.id())) return;
        const auto type = node->type();
        if ((type == nodes.blueprints.find<Panel>() && entry->name == "group") ||
            (type == nodes.blueprints.find<Group>() &&
             (sideAxis(entry->name) >= 0 || entry->name == "tabs" || entry->name == "edge" ||
              entry->name == "collapsed" || entry->name == "active"))) {
            ++layoutEdits;
            if (type != nodes.blueprints.find<Group>() || sideAxis(entry->name) < 0) layoutStructureEdit = layoutEdits;
            nextStructure = {};
        }
    }

    void windowParameterChanged(Lattice::ExportId id) {
        const auto* entry = nodes.exports.get(id);
        if (!entry || !isWindowGeometry(entry->name)) return;
        const auto* owner = nodes.registry.get(entry->owner);
        if (!owner || owner->state != NodeState::Active || owner->parent != instances.id() ||
            owner->type() != nodes.blueprints.find<Window>())
            return;
        const auto generation = nodes.registry.generation(entry->owner);
        auto& request = geometryRequests[entry->owner];
        if (request.generation != generation) request = GeometryRequest{generation};
        request.revision = ++geometryRevision;
        request.values[entry->name] = StdIo::toJson(nodes.exports.value(id));
        nextStructure = {};
    }

    void recordWindow(const std::string& name, const json& observed, std::optional<uint64_t> applied = {}) {
        struct Restore {
            bool& flag;
            bool previous;
            ~Restore() { flag = previous; }
        } restore{observingWindow, std::exchange(observingWindow, true)};
        if (!instances.has("Window", name)) instances.add("Window", name);
        const auto id = *instances.child("Window", name);
        auto request = geometryRequests.find(id);
        if (applied && request != geometryRequests.end() &&
            request->second.generation == nodes.registry.generation(id)) {
            // Reports queued before the native window received this edit describe its old bounds.
            if (*applied < request->second.revision) return;
            request->second.values.clear();
        }
        json geometry = json::object();
        for (auto entry = observed.begin(); entry != observed.end(); ++entry) {
            if (!isWindowGeometry(entry.key())) continue;
            const auto parameter = nodes.exports.find(id, entry.key());
            if (parameter == Lattice::InvalidExportId || nodes.exports.link(parameter)) continue;
            const auto current = nodes.exports.value(parameter);
            const auto next = fromJson(*entry, current);
            if (next && StdIo::toJson(current) != StdIo::toJson(*next)) geometry[entry.key()] = *entry;
        }
        instances.set("Window", name, geometry);
    }

    json windowStates() {
        std::erase_if(geometryRequests, [&](const auto& entry) {
            const auto* node = nodes.registry.get(entry.first);
            return !node || node->state != NodeState::Active ||
                   nodes.registry.generation(entry.first) != entry.second.generation;
        });
        auto windows = instances.list("Window");
        for (auto& window : windows) {
            const auto id = *instances.child("Window", window.at("name").get<std::string>());
            if (const auto found = geometryRequests.find(id); found != geometryRequests.end())
                window["geometryRequest"] = {{"revision", found->second.revision}, {"values", found->second.values}};
        }
        return windows;
    }

    std::vector<NodeId> children(NodeId owner, Lattice::BlueprintId type) const {
        std::vector<NodeId> result;
        for (const auto id : nodes.registry.children(owner)) {
            const auto& node = nodes.registry.require(id);
            if (node.state == NodeState::Active && node.type() == type) result.push_back(id);
        }
        return result;
    }

    std::optional<Instances> findPanel(const std::string& name) const {
        if (const auto legacy = instances.under("Panel", name)) return legacy;
        for (const auto window : children(instances.id(), nodes.blueprints.id<Window>()))
            for (const auto group : children(window, nodes.blueprints.id<Group>()))
                if (const auto panel = Instances{nodes, group}.under("Panel", name)) return panel;
        return std::nullopt;
    }

    std::optional<Instances> findGroup(const std::string& name) const {
        for (const auto window : children(instances.id(), nodes.blueprints.id<Window>()))
            if (const auto group = Instances{nodes, window}.under("Group", name)) return group;
        return std::nullopt;
    }

    bool isGroupSide(Lattice::ExportId id) const {
        const auto* entry = nodes.exports.get(id);
        const auto* group = entry ? nodes.registry.get(entry->owner) : nullptr;
        return group && group->state == NodeState::Active && group->type() == nodes.blueprints.find<Group>() &&
               sideAxis(entry->name) >= 0 && nodes.ops.isUnder(entry->owner, instances.id());
    }

    std::string sideAddress(Lattice::ExportId id) const {
        const auto& entry = *nodes.exports.get(id);
        return std::format("{}.{}", nodes.registry.require(entry.owner).name, entry.name);
    }

    bool sameSideAxis(Lattice::ExportId first, Lattice::ExportId second) const {
        if (!isGroupSide(first) || !isGroupSide(second)) return false;
        const auto& a = *nodes.exports.get(first);
        const auto& b = *nodes.exports.get(second);
        return sideAxis(a.name) == sideAxis(b.name) &&
               nodes.registry.require(a.owner).parent == nodes.registry.require(b.owner).parent;
    }

    std::string exportPath(Lattice::ExportId id) const {
        const auto& entry = *nodes.exports.get(id);
        const Lattice::TreeView tree{nodes};
        return tree.path(entry.owner).substr(tree.path(tree.root(entry.owner)).size()) + '/' + entry.name;
    }

    void linkSide(Lattice::ExportId from, Lattice::ExportId to) {
        if (!sameSideAxis(from, to)) throw std::invalid_argument("Group sides must use the same axis and window");
        if (const auto* existing = nodes.exports.link(from);
            existing && existing->target == to && existing->name == exportPath(to))
            return;
        const auto result = nodes.exports.link(from, to, exportPath(to));
        if (!result) throw std::invalid_argument(result.rejection().message);
    }

    bool followsSide(Lattice::ExportId side, Lattice::ExportId source) const {
        while (side != source) {
            const auto* link = nodes.exports.link(side);
            if (!link || !sameSideAxis(side, link->target)) return false;
            side = link->target;
        }
        return true;
    }

    struct GroupGeometry {
        GroupBounds bounds{};
        std::array<Lattice::ExportId, 4> sides{};
        bool occupied = false;
    };

    std::vector<GroupGeometry> windowGroups(Lattice::ExportId source) const {
        const auto window = nodes.registry.require(nodes.exports.get(source)->owner).parent;
        const auto groupType = nodes.blueprints.find<Group>();
        const auto panelType = nodes.blueprints.find<Panel>();
        std::vector<GroupGeometry> result;
        for (const auto group : children(window, groupType)) {
            auto& geometry = result.emplace_back();
            for (size_t index = 0; index < GroupSides.size(); ++index) {
                const auto id = nodes.exports.find(group, GroupSides[index]);
                geometry.sides[index] = id;
                geometry.bounds.sides[index] = nodes.exports.value(id).get<double>();
                geometry.bounds.moves[index] = followsSide(id, source);
            }
            const auto [left, top, right, bottom] = geometry.bounds.sides;
            geometry.occupied = left < right && top < bottom && !children(group, panelType).empty();
        }
        return result;
    }

    std::array<double, 2> sideRange(Lattice::ExportId source, bool includeOwnRules = true) const {
        const auto axis = sideAxis(nodes.exports.get(source)->name);
        const auto window = nodes.registry.require(nodes.exports.get(source)->owner).parent;
        auto minimum = 0.0;
        if (const auto found = groupMinimum.find(window);
            found != groupMinimum.end() && found->second.generation == nodes.registry.generation(window))
            minimum = found->second.size[axis];
        std::vector<GroupBounds> rectangles;
        std::array<double, 2> range{0.0, 1.0};
        for (const auto& group : windowGroups(source)) {
            if (group.occupied) rectangles.push_back(group.bounds);
            for (size_t index = 0; index < GroupSides.size(); ++index) {
                const auto id = group.sides[index];
                if (!group.bounds.moves[index] || (!includeOwnRules && id == source)) continue;
                const auto rules = nodes.exports.rules(id);
                range[0] = std::max(range[0], rules.min.value_or(0.0));
                range[1] = std::min(range[1], rules.max.value_or(1.0));
            }
        }
        const auto [min, max] = groupSideRange(rectangles, axis, minimum);
        return {std::max(range[0], min), std::min(range[1], max)};
    }

    Lattice::ExportId sideRoot(Lattice::ExportId side) const {
        while (const auto* link = nodes.exports.link(side)) {
            if (!sameSideAxis(side, link->target)) break;
            side = link->target;
        }
        return side;
    }

    bool isActiveParameter(Lattice::ExportId id) const {
        const auto* entry = nodes.exports.get(id);
        const auto* owner = entry ? nodes.registry.get(entry->owner) : nullptr;
        return owner && owner->state == NodeState::Active && entry->kind == Lattice::ExportKind::Param;
    }

    template<typename Visit>
    void forEachReference(Visit visit) const {
        for (Lattice::ExportId id = 0; id < nodes.exports.size(); ++id) {
            const auto* link = nodes.exports.link(id);
            if (!link || !isActiveParameter(id)) continue;
            auto target = link->target;
            while (isActiveParameter(target)) {
                const auto* next = nodes.exports.link(target);
                if (!next) {
                    visit(target, id);
                    break;
                }
                target = next->target;
            }
        }
    }

    bool isReferenceSource(Lattice::ExportId source) const {
        const auto* entry = nodes.exports.get(source);
        return entry && entry->linked && !nodes.exports.link(source) && isActiveParameter(source);
    }

    size_t referenceCount(Lattice::ExportId source, std::optional<ReferenceCounts>& counts) const {
        if (!isReferenceSource(source)) return 0;
        // A node description or a watch batch needs at most one pass over the live links.
        if (!counts) {
            counts.emplace();
            forEachReference([&](auto target, auto) { ++(*counts)[target]; });
        }
        const auto found = counts->find(source);
        return found == counts->end() ? 0 : found->second;
    }

    json describeReferences(Lattice::ExportId source) const {
        json result = json::array();
        if (!isReferenceSource(source)) return result;
        forEachReference([&](auto target, auto id) {
            if (target != source) return;
            const auto& entry = *nodes.exports.get(id);
            result.push_back({{"id", id}, {"node", entry.owner}, {"name", entry.name}, {"path", exportPath(id)}});
        });
        return result;
    }

    bool respectsLayout(Lattice::ExportId from, Lattice::ExportId to) const {
        return (!isGroupSide(from) && !isGroupSide(to)) || sameSideAxis(from, to);
    }

    enum class LinkState { Ready, Broken, Stale, Incompatible };

    struct ParamLink {
        Lattice::ExportId source;
        LinkState state;
        std::string_view lostPath{};
    };

    ParamLink traceParamLink(Lattice::ExportId id) const {
        bool stale = false;
        auto value = inspector.value(id);
        while (const auto* link = nodes.exports.link(id)) {
            if (!isActiveParameter(link->target)) return {Lattice::InvalidExportId, LinkState::Broken, link->name};
            if (!respectsLayout(id, link->target))
                return {Lattice::InvalidExportId, LinkState::Incompatible, link->name};
            auto target = inspector.value(link->target);
            stale |= value != target;
            value = std::move(target);
            id = link->target;
        }
        return {id, stale ? LinkState::Stale : LinkState::Ready};
    }

    json describeLink(Lattice::ExportId id) const {
        auto description = inspector.link(id);
        if (description.is_null() || !isActiveParameter(id)) return description;
        const auto [source, state, lostPath] = traceParamLink(id);
        constexpr std::array states{"ready", "broken", "stale", "incompatible"};
        auto& through = description["through"];
        through["state"] = states[static_cast<size_t>(state)];
        if (source == Lattice::InvalidExportId) {
            through["path"] = lostPath;
        } else {
            through["source"] = source;
            through["path"] = exportPath(source);
        }
        return description;
    }

    void describeGroupSide(json& entry, Lattice::ExportId id) const {
        const auto& link = entry.at("link");
        const auto source = link.is_null() ? id : link.at("through").value("source", id);
        entry["effectiveRange"] = sideRange(source);
    }

    bool hasIncompatibleFollower(Lattice::ExportId source) const {
        for (Lattice::ExportId id = 0; id < nodes.exports.size(); ++id) {
            auto current = id;
            bool compatible = true;
            while (const auto* link = nodes.exports.link(current)) {
                if (link->target == Lattice::InvalidExportId) break;
                if (compatible) compatible = respectsLayout(current, link->target);
                if (link->target == source) {
                    if (!compatible) return true;
                    break;
                }
                current = link->target;
            }
        }
        return false;
    }

    static bool inSideRange(double value, std::array<double, 2> range) {
        return value >= range[0] && value <= range[1];
    }

    [[noreturn]] static void rejectSideRange() {
        throw Failure(json{{"code", "Range"}, {"message", "Value is outside the layout range"}});
    }

    void setLinked(Lattice::ExportId id, Lattice::ExportId expectedSource, const json& value) {
        if (!isActiveParameter(id) || !nodes.exports.link(id))
            throw Failure(json{{"code", "Link"}, {"message", "The parameter has no link"}});
        const auto link = traceParamLink(id);
        if (link.state != LinkState::Ready || link.source != expectedSource)
            throw Failure(json{{"code", "Link"}, {"message", "The source cannot be edited through this link"}});
        if (value.is_string() && value.get_ref<const std::string&>().starts_with('&'))
            throw Failure(json{{"code", "Type"}, {"message", "Expected a value for the source"}});
        if (value.is_number() && hasIncompatibleFollower(link.source))
            throw Failure(json{{"code", "Link"}, {"message", "A dependent boundary uses an incompatible link"}});
        if (isGroupSide(link.source)) {
            if (!value.is_number()) throw Failure(json{{"code", "Type"}, {"message", "Expected a coordinate"}});
            if (!inSideRange(value.get<double>(), sideRange(link.source))) rejectSideRange();
        } else if (value.is_object() && value.contains("range") && inspector.value(link.source).is_number()) {
            throw Failure(json{{"code", "Type"}, {"message", "Expected a value for the source"}});
        }
        inspector.set(link.source, value);
    }

    void rebindSide(Lattice::ExportId id, std::string_view path) {
        if (!isGroupSide(id)) throw Failure(json{{"code", "Link"}, {"message", "Expected a group side"}});
        if (hasIncompatibleFollower(id))
            throw Failure(json{{"code", "Link"}, {"message", "The group side has a dependent outside the layout"}});
        const auto axis = sideAxis(nodes.exports.get(id)->name);
        for (const auto& group : windowGroups(id)) {
            for (const auto side : {axis, axis + 2}) {
                const auto target = group.sides[side];
                if (exportPath(target) != path) continue;
                if (followsSide(target, id)) throw Failure(json{{"code", "Link"}, {"message", "The link would cycle"}});
                if (traceParamLink(target).state != LinkState::Ready)
                    throw Failure(
                        json{{"code", "Link"}, {"message", "The requested target has an unavailable source"}});
                if (!inSideRange(nodes.exports.value(target).get<double>(), sideRange(id))) rejectSideRange();
                linkSide(id, target);
                return;
            }
        }
        throw Failure(json{{"code", "Link"}, {"message", "Choose a side of the same axis in this window"}});
    }

    void joinContact(Lattice::ExportId source, const GroupGeometry& group, int side,
                     const std::vector<GroupGeometry>& groups) {
        if (!group.bounds.moves[side]) return;
        for (const auto& neighbor : groups) {
            if (&neighbor == &group || !neighbor.occupied || !touchesSide(group.bounds, neighbor.bounds, side))
                continue;
            const auto facing = neighbor.sides[(side + 2) % 4];
            const auto root = sideRoot(facing);
            if (root != source) linkSide(root, source);
        }
    }

    void setGroupSide(Lattice::ExportId id, const json& value) {
        const auto* next = &value;
        const bool rangeEdit = value.is_object() && value.contains("range") && value.contains("value");
        if (rangeEdit) next = &value.at("value");
        bool joins = false;
        if (next->is_number()) {
            const auto [min, max] = sideRange(id, !rangeEdit);
            const auto coordinate = next->get<double>();
            if (!inSideRange(coordinate, {min, max})) rejectSideRange();
            joins = !rangeEdit && (coordinate == min || coordinate == max) && !nodes.exports.link(id);
        }
        inspector.set(id, value);
        if (!joins) return;
        const auto axis = sideAxis(nodes.exports.get(id)->name);
        const auto groups = windowGroups(id);
        for (const auto& group : groups) {
            if (!group.occupied) continue;
            joinContact(id, group, axis, groups);
            joinContact(id, group, axis + 2, groups);
        }
    }

    json panelTree(json& groups) const {
        // A pre-hierarchy profile has its panels directly under Wgui until its saved grid is restored.
        auto panels = instances.list("Panel");
        for (auto& panel : panels) panel.erase("group");
        for (const auto window : children(instances.id(), nodes.blueprints.id<Window>())) {
            const auto windowName = nodes.registry.require(window).name;
            const Instances parent{nodes, window};
            for (auto group : parent.list("Group")) {
                const auto name = group.at("name").get<std::string>();
                for (auto panel : parent.under("Group", name)->list("Panel")) {
                    panel["group"] = name;
                    panel["window"] = windowName;
                    panels.push_back(std::move(panel));
                }
                auto links = json::object();
                const auto groupId = *parent.child("Group", name);
                for (const auto side : GroupSides) {
                    const auto id = nodes.exports.find(groupId, side);
                    if (const auto* link = nodes.exports.link(id); link && sameSideAxis(id, link->target))
                        links[side] = sideAddress(link->target);
                }
                group["links"] = std::move(links);
                group["window"] = windowName;
                groups.push_back(std::move(group));
            }
        }
        return panels;
    }

    Instances ensure(const Instances& owner, std::string_view type, const std::string& name) const {
        if (!owner.has(type, name)) owner.add(type, name);
        return *owner.under(type, name);
    }

    void arrangeTree(const json& layout) {
        struct Record {
            bool& flag;
            ~Record() { flag = false; }
        } record{recordingLayout};
        recordingLayout = true;
        struct Target {
            std::string window, name, active;
            json geometry;
            std::vector<NodeId> panels;
        };
        std::vector<std::string> windows;
        std::vector<Target> targets;
        std::unordered_set<std::string> windowNames, groupNames;
        std::unordered_set<NodeId> included;
        for (const auto& entry : layout.get_ref<const json::array_t&>()) {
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

        const auto windowType = nodes.blueprints.id<Window>();
        const auto groupType = nodes.blueprints.id<Group>();
        const auto panelType = nodes.blueprints.id<Panel>();
        std::unordered_map<std::string, NodeId> existing;
        for (const auto window : children(instances.id(), windowType))
            for (const auto group : children(window, groupType))
                if (!existing.emplace(nodes.registry.require(group).name, group).second)
                    throw std::invalid_argument("The workspace has duplicate group names");

        auto build = nodes.builder.begin();
        struct Position { NodeId node, parent, before; };
        std::vector<Position> moved;
        moved.reserve(targets.size() + included.size());
        const auto move = [&](NodeId id, NodeId owner, NodeId before = Lattice::InvalidNodeId) {
            const auto previous = nodes.registry.require(id).parent;
            const auto siblings = nodes.registry.children(previous);
            const auto following = std::next(std::ranges::find(siblings, id));
            const auto next = following == siblings.end() ? Lattice::InvalidNodeId : *following;
            if (previous == owner && next == before) return;
            nodes.builder.move(id, owner, before);
            moved.push_back({id, previous, next});
        };
        const auto create = [&](const Instances& owner, const auto& name, std::string_view type) {
            if (const auto id = owner.child(type, name)) return *id;
            return build.add(owner.id(), nodes.blueprints.find(std::format("Wgui::{}", type)), name);
        };
        std::unordered_map<std::string, NodeId> destination;
        for (const auto& window : windows) destination.emplace(window, create(instances, window, "Window"));
        for (const auto& target : targets)
            if (!existing.contains(target.name))
                existing.emplace(target.name,
                                 create(Instances{nodes, destination.at(target.window)}, target.name, "Group"));
        try {
            for (const auto& target : targets) {
                const auto owner = destination.at(target.window);
                const auto group = existing.at(target.name);
                if (nodes.registry.require(group).parent != owner) move(group, owner);
                auto before = Lattice::InvalidNodeId;
                for (const auto panel : target.panels | std::views::reverse) {
                    if (before != Lattice::InvalidNodeId || nodes.registry.require(panel).parent != group)
                        move(panel, group, before);
                    before = panel;
                }
            }
        } catch (...) {
            for (const auto& [node, parent, before] : moved | std::views::reverse)
                nodes.builder.move(node, parent, before);
            throw;
        }
        build.commit();

        for (const auto& target : targets) {
            const Instances window{nodes, destination.at(target.window)};
            auto params = target.geometry;
            params["active"] = target.active;
            const auto group = existing.at(target.name);
            const auto links = target.geometry.value("links", json::object());
            for (const auto side : GroupSides) {
                if (!params.contains(side)) continue;
                const auto id = nodes.exports.find(group, side);
                if (links.contains(side) ||
                    (!nodes.exports.link(id) && StdIo::toJson(nodes.exports.value(id)) == params.at(side)))
                    params.erase(std::string(side));
            }
            window.set("Group", target.name, params);
        }
        for (const auto& target : targets) {
            const auto links = target.geometry.value("links", json::object());
            for (const auto& [side, address] : links.items()) {
                const auto [group, edge] = splitSide(address.get_ref<const std::string&>());
                const auto from = nodes.exports.find(existing.at(target.name), side);
                const auto to = nodes.exports.find(existing.at(std::string(group)), edge);
                linkSide(from, to);
            }
        }
        for (const auto window : children(instances.id(), windowType)) {
            for (const auto group : children(window, groupType))
                if (!groupNames.contains(nodes.registry.require(group).name) && children(group, panelType).empty())
                    nodes.builder.del(window, group);
            if (!windowNames.contains(nodes.registry.require(window).name) && children(window, groupType).empty())
                nodes.builder.del(instances.id(), window);
        }
        nextStructure = {};
    }

    json dispatch(uint64_t id, Client& client, const json& request) {
        const std::string op = request.value("op", "");
        if (op == "hello") {
            if (request.value("protocol", 0) != ProtocolVersion)
                throw Failure(
                    json{{"code", "Protocol"}, {"message", std::format("Server speaks protocol {}", ProtocolVersion)}});
            return json{{"protocol", ProtocolVersion}, {"snapshot", snapshot}};
        }
        if (op == "tree") return snapshot;
        if (op == "addPanel") {
            const auto name = request.at("name").get<std::string>();
            if (findPanel(name)) throw std::invalid_argument("The panel already exists");
            const auto kind = request.at("kind").get<std::string>();
            const auto nameOfGroup = request.value("group", std::string("unassigned"));
            auto group = findGroup(nameOfGroup);
            if (!group) {
                const auto window = ensure(instances, "Window", request.value("window", std::string("main")));
                group.emplace(ensure(window, "Group", nameOfGroup));
            }
            group->add("Panel", name);
            group->set("Panel", name, json{{"kind", kind}});
            return nullptr;
        }
        if (op == "removePanel") {
            if (const auto panel = findPanel(request.at("name").get<std::string>()))
                nodes.builder.del(nodes.registry.require(panel->id()).parent, panel->id());
            return nullptr;
        }
        if (op == "arrangeTree") {
            if (request.value("layoutEdits", layoutEdits) != layoutEdits ||
                request.value("layoutRevision", layoutRevision) != layoutRevision)
                throw Failure(json{{"code", "StaleLayout"}, {"message", "The workspace has changed"}});
            arrangeTree(request.at("windows"));
            if (const auto changes = request.find("layoutChanges"); changes != request.end())
                layoutChanges = std::max<int64_t>(0, changes->get<int64_t>());
            return nullptr;
        }
        if (op == "setWindow") {
            const auto name = request.at("name").get<std::string>();
            if (!instances.has("Window", name)) instances.add("Window", name);
            instances.set("Window", name, request.at("state"));
            return nullptr;
        }
        if (op == "windowState") {
            const auto name = request.at("name").get<std::string>();
            recordWindow(name, request.at("state"), request.value("revision", 0ull));
            if (const auto minimum = request.find("groupMinimum"); minimum != request.end()) {
                const auto limits = minimum->get<std::array<double, 2>>();
                const auto window = *instances.child("Window", name);
                if (std::ranges::all_of(limits, [](double value) { return std::isfinite(value) && value > 0; })) {
                    const auto generation = nodes.registry.generation(window);
                    auto& previous = groupMinimum[window];
                    if (previous.generation != generation || previous.size != limits) {
                        previous = {generation, limits};
                        rulesChanged = true;
                        nextStructure = {};
                    }
                }
            }
            return nullptr;
        }
        if (op == "removeWindow") {
            const auto name = request.at("name").get<std::string>();
            if (const auto window = instances.under("Window", name)) {
                for (const auto group : children(window->id(), nodes.blueprints.id<Group>()))
                    if (!children(group, nodes.blueprints.id<Panel>()).empty())
                        throw std::invalid_argument("The window still contains panels");
                instances.remove("Window", name);
            }
            return nullptr;
        }
        if (op == "input") return applyInput(request);
        if (op == "frames") return openFrames(id, request);
        if (op == "shown") {
            if (const auto found = streams.find(request.at("area").get<std::string>()); found != streams.end())
                found->second.unshown = std::max(0, found->second.unshown - 1);
            return nullptr;
        }
        if (op == "pointer") {
            if (auto* source = frameSource(request.at("area").get<std::string>()))
                source->pointer(request.at("x").get<float>(), request.at("y").get<float>());
            return nullptr;
        }
        if (op == "stopFrames") {
            closeFrames(request.at("area").get<std::string>());
            return nullptr;
        }
        if (op == "node") {
            const auto id = request.at("id").get<NodeId>();
            auto description = inspector.node(id);
            const auto& node = nodes.registry.require(id);
            if (node.type() == nodes.blueprints.find<Window>() && nodes.ops.isUnder(id, instances.id()))
                for (auto& entry : description.at("exports"))
                    if (entry.at("name") == "position") entry["relativePointer"] = true;
            std::optional<ReferenceCounts> counts;
            for (auto& entry : description.at("exports")) {
                const auto exportId = entry.at("id").get<Lattice::ExportId>();
                if (entry.at("kind") != "param") continue;
                if (!entry.at("link").is_null()) entry["link"] = describeLink(exportId);
                if (const auto count = referenceCount(exportId, counts); count > 0) entry["referenceCount"] = count;
                if (node.type() == nodes.blueprints.find<Group>() && isGroupSide(exportId))
                    describeGroupSide(entry, exportId);
            }
            return description;
        }
        if (op == "watch") return watch(client, request);
        if (op == "references") return describeReferences(request.at("id").get<Lattice::ExportId>());
        if (op == "unwatch") {
            for (const auto exportId : request.at("ids")) client.watches.erase(exportId.get<Lattice::ExportId>());
            return nullptr;
        }
        if (op == "setLinked") {
            setLinked(request.at("id").get<Lattice::ExportId>(), request.at("source").get<Lattice::ExportId>(),
                      request.at("value"));
            return nullptr;
        }
        if (op == "rebindSide") {
            rebindSide(request.at("id").get<Lattice::ExportId>(), request.at("path").get_ref<const std::string&>());
            return nullptr;
        }
        if (op == "unlink") {
            const auto id = request.at("id").get<Lattice::ExportId>();
            if (!isActiveParameter(id)) throw Failure(json{{"code", "Link"}, {"message", "Expected a parameter"}});
            nodes.exports.unlink(id);
            return nullptr;
        }
        if (op == "set") {
            const auto exportId = request.at("id").get<Lattice::ExportId>();
            const auto& value = request.at("value");
            if (isGroupSide(exportId))
                setGroupSide(exportId, value);
            else
                inspector.set(exportId, value);
            return nullptr;
        }
        if (op == "reset") {
            inspector.reset(request.at("id").get<Lattice::ExportId>());
            return nullptr;
        }
        if (op == "invoke")
            return inspector.invoke(request.at("id").get<Lattice::ExportId>(), request.value("args", json::array()));
        if (op == "locale") {
            if (locales) return locales->payload();
            return json{{"locale", "en"},
                        {"fallback", "en"},
                        {"revision", 0},
                        {"locales", json::array()},
                        {"messages", json::object()}};
        }
        throw Failure(json{{"code", "Protocol"}, {"message", std::format("Unknown op '{}'", op)}});
    }

    // {"buttons": {"KeyW": true}, "move": [dx, dy, x, y], "wheel": 1}: what changed since the page's last frame.
    json applyInput(const json& request) {
        for (const auto& [name, down] : request.value("buttons", json::object()).items())
            input.button(name, down.get<bool>());
        if (const auto move = request.find("move"); move != request.end() && move->size() == 4)
            input.move({move->at(0).get<float>(), move->at(1).get<float>()},
                       {move->at(2).get<float>(), move->at(3).get<float>()});
        if (const auto wheel = request.find("wheel"); wheel != request.end()) input.wheel(wheel->get<double>());
        return nullptr;
    }

    // {"area", "panel", "source", "width", "height", "hz"}: opens the stream of an area or changes it; `source` names
    // the implementation of FrameSourceAPI that draws it (the first of the catalog without it). The source is built
    // once its owner is there.
    json openFrames(uint64_t client, const json& request) {
        const auto implementation = sourceImplementation(request.value("source", std::string{}));
        auto [found, opened] = streams.try_emplace(request.at("area").get<std::string>());
        auto& stream = found->second;
        if (opened) stream.id = nextStream++;
        stream.implementation = implementation;
        stream.panel = request.value("panel", false);
        stream.shareable = request.value("shared", false);
        streamAreas[stream.id] = {found->first, stream.panel};
        stream.client = client;
        stream.width = request.at("width").get<uint32_t>();
        stream.height = request.at("height").get<uint32_t>();
        stream.hz = std::clamp(request.value("hz", 60.0), 10.0, 500.0);
        stream.sized = false;
        return json{{"stream", stream.id}};
    }

    Lattice::BlueprintId sourceImplementation(const std::string& name) const {
        const auto api = nodes.blueprints.find<FrameSourceAPI>();
        if (api != Lattice::InvalidBlueprintId)
            for (const auto implementation : nodes.blueprints.implementations(api))
                if (name.empty() || nodes.blueprints.get(implementation)->name == name) return implementation;
        throw Failure(json{{"code", "NotFound"},
                           {"message", name.empty() ? std::string("No package draws frames")
                                                    : std::format("No source of frames '{}'", name)}});
    }

    // Where the source of a stream lives: under its panel, so it goes with the panel, or under Wgui for a window; none
    // while the panel is not built yet (the configuration restores panels after the page asks for their frames).
    std::optional<Instances> owner(const std::string& area, const Stream& stream) const {
        return stream.panel ? findPanel(area) : std::optional{instances};
    }

    // The source is named after its area; under a panel the name differs from the panel's, so the configuration does
    // not take it for a key of every panel.
    static std::string sourceName(const std::string& area, const Stream& stream) {
        return stream.panel ? "frames-" + area : area;
    }

    FrameSourceAPI* frameSource(const std::string& area, const Stream& stream, bool build = false) const {
        const auto at = owner(area, stream);
        if (!at) return nullptr;
        const auto api = nodes.blueprints.find<FrameSourceAPI>();
        const auto name = sourceName(area, stream);
        if (build && !at->has(SourceType, name)) at->addImplementation(stream.implementation, name);
        return static_cast<FrameSourceAPI*>(at->object(SourceType, name, api));
    }

    FrameSourceAPI* frameSource(const std::string& area) const {
        const auto found = streams.find(area);
        return found == streams.end() ? nullptr : frameSource(area, found->second);
    }

    // The source of a window goes with its stream; that of a panel stays with the panel, keeping its settings (the
    // camera of a scene) while the panel is hidden or the page is closed.
    void closeFrames(const std::string& area) {
        const auto found = streams.find(area);
        if (found == streams.end()) return;
        if (!found->second.panel) instances.remove(SourceType, area);
        streams.erase(found);
    }

    // Shared buffers the page gave back, to the sources of their streams.
    void returnBuffers() {
        for (const auto& [streamId, buffer] : handles.poll()) {
            const auto area = streamAreas.find(streamId);
            if (area == streamAreas.end()) continue;
            Stream stream;
            stream.panel = area->second.second;
            if (auto* source = frameSource(area->second.first, stream)) source->released(buffer);
        }
    }

    // Sources of windows left by an earlier run (the configuration rebuilds them): only open streams keep theirs.
    void dropStaleSources() {
        for (const auto& entry : instances.list(SourceType))
            if (const auto name = entry.at("name").get<std::string>(); !streams.contains(name))
                instances.remove(SourceType, name);
    }

    void pushFrames() {
        for (auto& [name, stream] : streams) {
            auto* source = frameSource(name, stream, true);
            if (!source) continue;
            if (!stream.sized) {
                source->resize(stream.width, stream.height);
                stream.sharing = source->share(stream.shareable && handles.connected());
                stream.sized = true;
            }
            // A page behind by two frames gets no new one: nothing piles up in the socket.
            const auto frame = source->tick(stream.unshown < MaxUnshown);
            if (frame.shared.handle >= 0) {
                // The handle goes over the local socket; a buffer the peer cannot take now goes back to the source.
                if (handles.send(stream.id, frame))
                    ++stream.unshown;
                else
                    source->released(frame.shared.buffer);
                continue;
            }
            if (frame.pixels.empty()) continue;
            std::string message(FrameHeader + frame.pixels.size(), '\0');
            const uint32_t header[4]{stream.id, frame.width, frame.height, 0};
            std::memcpy(message.data(), header, sizeof(header));
            std::memcpy(message.data() + sizeof(header), &frame.number, sizeof(frame.number));
            std::memcpy(message.data() + FrameHeader, frame.pixels.data(), frame.pixels.size());
            transport.sendBinary(stream.client, std::move(message));
            ++stream.unshown;
        }
    }

    json watch(Client& client, const json& request) {
        const double hz = std::clamp(request.value("hz", DefaultHz), 0.1, MaxHz);
        const auto period = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / hz));
        const auto now = Clock::now();
        for (const auto exportId : request.at("ids"))
            client.watches[exportId.get<Lattice::ExportId>()] = Watch{period, now, {}, {}};
        return nullptr;
    }

    void handle(uint64_t id, Client& client, const std::string& text) {
        const json request = json::parse(text, nullptr, false);
        json reply{{"req", request.is_object() ? request.value("req", json()) : json()}};
        try {
            if (!request.is_object()) throw Failure(json{{"code", "Protocol"}, {"message", "Expected a JSON object"}});
            reply["result"] = dispatch(id, client, request);
            reply["ok"] = true;
        } catch (const Failure& failure) {
            reply["ok"] = false;
            reply["error"] = failure.error;
        } catch (const std::exception& error) {
            reply["ok"] = false;
            reply["error"] = json{{"code", "Invalid"}, {"message", error.what()}};
        }
        send(id, reply);
    }

    void publishStructure(Clock::time_point now, int64_t snapPx) {
        if (now < nextStructure) return;
        nextStructure = now + StructurePeriod;
        auto tree = inspector.tree();
        auto stylesheet = styleFile(tree);
        auto groups = json::array();
        auto panels = panelTree(groups);
        json next{{"nodes", std::move(tree)},
                  {"pending", inspector.pending()},
                  {"panels", std::move(panels)},
                  {"panelSets", panelSets()},
                  {"windows", windowStates()},
                  {"styleFile", std::move(stylesheet)},
                  {"locale", locales ? locales->current() : std::string("en")},
                  {"localeRevision", locales ? locales->revision() : uint64_t{0}},
                  {"layout", layout},
                  {"snapPx", snapPx},
                  {"groups", std::move(groups)},
                  {"layoutEdits", layoutEdits},
                  {"layoutStructureEdit", layoutStructureEdit}};
        std::string text = next.dump(-1, ' ', false, json::error_handler_t::replace);
        if (!std::exchange(rulesChanged, false) && text == structure) return;
        structure = std::move(text);
        snapshot = std::move(next);
        snapshot["revision"] = ++revision;
        for (const auto& [id, client] : clients) send(id, json{{"event", "tree"}, {"snapshot", snapshot}});
    }

    json styleFile(const json& tree) {
        const auto type = nodes.blueprints.find<FileVariants>();
        if (type == Lattice::InvalidBlueprintId) return nullptr;
        for (const auto& node : tree) {
            if (node.at("type") != "Theme") continue;
            for (const auto child : nodes.registry.children(node.at("id").get<Lattice::NodeId>())) {
                const auto* variants = static_cast<const FileVariants*>(nodes.query.resolve(child, type));
                if (variants && variants->name == "style" && !variants->selected().empty()) {
                    const auto path = variants->selected().generic_u8string();
                    return std::string(path.begin(), path.end());
                }
            }
        }
        return nullptr;
    }

    // Null until every package with panels has its child: the interface waits for all of them before the layout.
    json panelSets() {
        const auto catalog = instances.under("PanelCatalog", "catalog");
        if (!catalog) return json::array();
        const auto api = nodes.blueprints.find<PanelSet>();
        if (!panelSetsAdded) catalog->addEach("PanelSet", api);
        panelSetsAdded = true;
        return catalog->hasEach("PanelSet", api) ? catalog->list("PanelSet") : json(nullptr);
    }

    json readLink(Lattice::ExportId id) {
        try {
            return describeLink(id);
        } catch (const std::exception&) { return nullptr; }
    }

    json readValue(Lattice::ExportId id, std::unordered_map<Lattice::ExportId, json>& cache) {
        if (const auto found = cache.find(id); found != cache.end()) return found->second;
        json value;
        try {
            value = inspector.value(id);
        } catch (const std::exception&) { value = nullptr; }
        cache.emplace(id, value);
        return value;
    }

    void publishValues(Clock::time_point now) {
        const auto edits = std::exchange(changedParams, {});
        std::unordered_map<Lattice::ExportId, json> cache;
        std::optional<ReferenceCounts> counts;
        for (auto& [id, client] : clients) {
            json changed = json::object();
            json links = json::object();
            json references = json::object();
            for (auto& [exportId, watch] : client.watches) {
                const bool due = now >= watch.next;
                if (!due && !edits.contains(exportId)) continue;
                if (due) watch.next += ((now - watch.next) / watch.period + 1) * watch.period;
                const json value = readValue(exportId, cache);
                std::string text = value.dump(-1, ' ', false, json::error_handler_t::replace);
                if (text != watch.last) {
                    watch.last = std::move(text);
                    changed[std::to_string(exportId)] = value;
                }
                const json link = readLink(exportId);
                if (std::string dumped = link.dump(); dumped != watch.link) {
                    watch.link = std::move(dumped);
                    links[std::to_string(exportId)] = link;
                }
                if (const auto count = referenceCount(exportId, counts); count != watch.referenceCount) {
                    watch.referenceCount = count;
                    references[std::to_string(exportId)] = count;
                }
            }
            if (changed.empty() && links.empty() && references.empty()) continue;
            json event{{"event", "values"}, {"values", std::move(changed)}};
            if (!links.empty()) event["links"] = std::move(links);
            if (!references.empty()) event["referenceCounts"] = std::move(references);
            send(id, std::move(event));
        }
    }
};

Bridge::Bridge(Lattice::NodeSystem& nodes, Lattice::NodeId root, ActionRouter& router, PageInput& input)
    : state_(std::make_unique<State>(
          nodes, Inspector(ExportsView(nodes), Lattice::TreeView(nodes), Lattice::StatusView(nodes), root),
          Instances(nodes, root), router, input)) {}

Bridge::~Bridge() = default;

Lattice::ParamResult Bridge::setSnapPx(int64_t value) {
    if (value < 0) return Lattice::reject(Lattice::ParamError::Range, "Snap distance must be nonnegative");
    snapPx = value;
    return {};
}

std::string Bridge::url() const { return std::format("ws://127.0.0.1:{}", state_->transport.port()); }

const std::string& Bridge::token() const noexcept { return state_->token; }

const std::string& Bridge::handles() const noexcept { return state_->handles.address(); }

Lattice::ParamResult Bridge::loadLayout(IOSubsystem& io, const std::filesystem::path& file) {
    try {
        const auto document = io.read(file);
        auto layout = parseLayout(StdIo::toJson(Lattice::Value(document.root())));
        layout["source"] = file.stem().string();
        layout["revision"] = ++state_->layoutRevision;
        state_->layout = std::move(layout);
        state_->layoutChanges = 0;
        state_->nextStructure = {};
        return {};
    } catch (const std::exception& error) {
        return Lattice::reject(Lattice::ParamError::Invalid,
                               std::format("{}: {}", file.filename().string(), error.what()));
    }
}

Document Bridge::captureLayout() const {
    auto groups = json::array();
    const auto panels = state_->panelTree(groups);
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
    const auto tree = Wgui::captureLayout(state_->layout, state_->instances.list("Window"), groups);
    (void)parseLayout(tree);
    return Document{StdIo::valueFromJson(tree)->get<Lattice::Object>()};
}

int64_t Bridge::layoutChanges() const noexcept { return state_->layoutChanges; }

void Bridge::useLocales(IOSubsystem& io, std::string fallback) {
    state_->locales = std::make_unique<LocaleCatalog>(io, std::move(fallback));
    state_->nextLocalePoll = {};
    state_->nextStructure = {};
}

std::string Bridge::locale() const { return state_->locales ? state_->locales->current() : std::string("en"); }

Lattice::ParamResult Bridge::setLocale(std::string_view code) {
    if (!state_->locales) return Lattice::reject(Lattice::ParamError::Invalid, "Locales are not configured");
    if (auto result = state_->locales->select(code); !result) return result;
    state_->nextStructure = {};
    return {};
}

std::vector<std::string> Bridge::localeChoices() const {
    return state_->locales ? state_->locales->choices() : std::vector<std::string>{"en"};
}

void Bridge::reloadLocales() {
    if (!state_->locales) return;
    state_->locales->reload();
    state_->rulesChanged = true;
    state_->nextStructure = {};
}

std::optional<Platform::WindowBox> Bridge::windowBox(const std::string& name) const {
    const auto id = state_->instances.child("Window", name);
    if (!id) return std::nullopt;
    const auto& exports = state_->nodes.exports;
    const auto pair = [&](std::string_view field) { return exports.value(exports.find(*id, field)).get<glm::vec2>(); };
    const auto position = pair("position");
    if (position.x == Window::Unplaced || position.y == Window::Unplaced) return std::nullopt;
    const auto size = pair("size");
    return Platform::WindowBox{position.x, position.y, size.x, size.y};
}

void Bridge::moveWindow(const std::string& name, double x, double y) {
    state_->recordWindow(name, json{{"position", {x, y}}});
}

void Bridge::frame() {
    state_->router.tick();
    state_->input.beginFrame();
    state_->returnBuffers();
    state_->pushFrames();
}

std::chrono::steady_clock::duration Bridge::period() const {
    double hz = 0;
    for (const auto& [name, stream] : state_->streams) hz = std::max(hz, stream.hz);
    return hz > 0 ? std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / hz))
                  : Clock::duration(IdlePeriod);
}

void Bridge::tick() {
    const auto start = Clock::now();
    if (state_->locales && start >= state_->nextLocalePoll) {
        state_->nextLocalePoll = start + LocalePollPeriod;
        if (state_->locales->poll()) {
            state_->rulesChanged = true;
            state_->nextStructure = {};
        }
    }
    for (auto& event : state_->transport.receive()) {
        if (event.kind == Transport::Event::Kind::Connected) {
            if (state_->clients.empty()) state_->dropStaleSources();
            state_->clients.try_emplace(event.client);
            state_->nextStructure = {};
        } else if (event.kind == Transport::Event::Kind::Closed) {
            state_->clients.erase(event.client);
            std::erase_if(state_->streams, [&](const auto& entry) {
                if (entry.second.client != event.client) return false;
                if (!entry.second.panel) state_->instances.remove(SourceType, entry.first);
                return true;
            });
            if (state_->clients.empty()) state_->input.releaseAll();
        } else if (const auto client = state_->clients.find(event.client); client != state_->clients.end()) {
            if (state_->snapshot.empty()) state_->publishStructure(start, snapPx);
            state_->handle(event.client, client->second, event.text);
        }
    }
    if (!state_->clients.empty()) {
        state_->publishStructure(start, snapPx);
        state_->publishValues(start);
    }

    tickMs = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    if (start - state_->peakStart >= PeakPeriod) {
        state_->peakStart = start;
        peakMs = tickMs;
    } else {
        peakMs = std::max(peakMs, tickMs);
    }
}

}
