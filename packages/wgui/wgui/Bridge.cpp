#include "Bridge.hpp"
#include "BarCatalog.hpp"
#include "DataStream.hpp"
#include "FloatingView.hpp"
#include "FrameSource.hpp"
#include "GroupBounds.hpp"
#include "HandleChannel.hpp"
#include "IconCatalog.hpp"
#include "Inspector.hpp"
#include "Instances.hpp"
#include "Json.hpp"
#include "Layout.hpp"
#include "Locale.hpp"
#include "Panel.hpp"
#include "PageInput.hpp"
#include "PanelView.hpp"
#include "TerminalStream.hpp"
#include "TitleBarWidget.hpp"
#include "Transport.hpp"

#include <actions/ActionRouter.hpp>
#include <json/ValueJson.hpp>
#include <lattice-messages/Messages.hpp>
#include <lattice-tools/Document.hpp>
#include <lattice-tools/FileVariants.hpp>
#include <lattice-tools/TableAPI.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <filesystem>
#include <format>
#include <iterator>
#include <random>
#include <ranges>
#include <span>
#include <stdexcept>
#include <thread>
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
constexpr double MaxDataHz = 120;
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
    bool contain = false;
    int unshown = 0; // sent, not yet shown by the page
};

constexpr std::string_view SourceType = "FrameSourceAPI";
constexpr std::string_view TerminalType = "TerminalStreamAPI";
constexpr std::string_view DataStreamType = "DataStreamAPI";
// Frames the page may be behind by: one on the way, one waiting for its screen.
constexpr int MaxUnshown = 2;
constexpr auto IdlePeriod = std::chrono::milliseconds(16);
// A binary message: u32 stream, a, b, kind (0 = frame, 1 = data); u64 number/sequence; then payload (8-byte aligned).
constexpr size_t FrameHeader = 24;

std::string base64Encode(std::string_view input) {
    constexpr std::string_view Alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((input.size() + 2) / 3) * 4);
    for (size_t i = 0; i < input.size(); i += 3) {
        const uint32_t b0 = static_cast<unsigned char>(input[i]);
        const bool has1 = i + 1 < input.size();
        const bool has2 = i + 2 < input.size();
        const uint32_t b1 = has1 ? static_cast<unsigned char>(input[i + 1]) : 0;
        const uint32_t b2 = has2 ? static_cast<unsigned char>(input[i + 2]) : 0;
        const uint32_t chunk = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(Alphabet[(chunk >> 18) & 63]);
        out.push_back(Alphabet[(chunk >> 12) & 63]);
        out.push_back(has1 ? Alphabet[(chunk >> 6) & 63] : '=');
        out.push_back(has2 ? Alphabet[chunk & 63] : '=');
    }
    return out;
}

std::optional<std::string> base64Decode(std::string_view input) {
    if (input.size() % 4 != 0) return std::nullopt;
    std::string out;
    out.reserve((input.size() / 4) * 3);
    auto value = [](unsigned char ch) -> int {
        if (ch >= 'A' && ch <= 'Z') return ch - 'A';
        if (ch >= 'a' && ch <= 'z') return ch - 'a' + 26;
        if (ch >= '0' && ch <= '9') return ch - '0' + 52;
        if (ch == '+') return 62;
        if (ch == '/') return 63;
        return -1;
    };
    for (size_t i = 0; i < input.size(); i += 4) {
        const int v0 = value(static_cast<unsigned char>(input[i]));
        const int v1 = value(static_cast<unsigned char>(input[i + 1]));
        const bool pad2 = input[i + 2] == '=';
        const bool pad3 = input[i + 3] == '=';
        if (pad2 && !pad3) return std::nullopt;
        const int v2 = pad2 ? 0 : value(static_cast<unsigned char>(input[i + 2]));
        const int v3 = pad3 ? 0 : value(static_cast<unsigned char>(input[i + 3]));
        if (v0 < 0 || v1 < 0 || v2 < 0 || v3 < 0) return std::nullopt;
        if ((pad2 || pad3) && i + 4 != input.size()) return std::nullopt;
        const uint32_t chunk = (uint32_t(v0) << 18) | (uint32_t(v1) << 12) | (uint32_t(v2) << 6) | uint32_t(v3);
        out.push_back(static_cast<char>((chunk >> 16) & 0xff));
        if (!pad2) out.push_back(static_cast<char>((chunk >> 8) & 0xff));
        if (!pad3) out.push_back(static_cast<char>(chunk & 0xff));
    }
    return out;
}

struct TerminalLink {
    uint64_t client = 0;
    uint32_t id = 0;
    uint32_t cols = 80;
    uint32_t rows = 24;
    Lattice::BlueprintId implementation = Lattice::InvalidBlueprintId;
    bool initialized = false;
    bool closedSent = false;
};

struct DataLink {
    uint64_t client = 0;
    uint32_t id = 0;
    double hz = 60;
    Clock::duration period{};
    Clock::time_point next{};
    int unshown = 0;
    uint64_t sequence = 0;
    uint64_t stamp = 0;
    std::vector<std::byte> buffer;
    NodeId node = Lattice::InvalidNodeId;
    uint64_t generation = 0;
    Lattice::ExportId viewExport = Lattice::InvalidExportId;
    const Lattice::Table* table = nullptr;
    uint32_t first = 0;
    uint32_t count = 0;
    std::string panel;
    std::string source;
    Lattice::BlueprintId implementation = Lattice::InvalidBlueprintId;
    std::string paramsJson = "{}";
};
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
    std::deque<Transport::Event> deferredEvents;
    uint64_t nextScreenshot = 0;
    std::unordered_map<std::string, Stream> streams;
    uint32_t nextStream = 1;
    std::unordered_map<std::string, TerminalLink> terminalStreams;
    uint32_t nextTerminalStream = 1;
    std::unordered_map<uint32_t, DataLink> dataStreams;
    uint32_t nextDataStream = 1;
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
    std::unique_ptr<BarCatalog> bars;
    std::unique_ptr<IconCatalog> icons;

    Lattice::NodeSystem& nodes;
    ActionRouter& router;
    PageInput& input;
    std::optional<uint64_t> viewsRevision;
    uint64_t lastBindsRevision = 0;
    bool rulesChanged = false;
    std::unordered_set<Lattice::ExportId> changedParams;
    bool recordingLayout = false;
    uint64_t layoutEdits = 0;
    uint64_t layoutStructureEdit = 0;
    uint64_t nextWindow = 1;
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
    struct FoldMetrics {
        uint64_t generation;
        std::array<double, 2> extent;
        std::unordered_map<std::string, std::array<double, 2>> strips;
    };
    std::unordered_map<NodeId, FoldMetrics> foldMetrics;
    uint64_t geometryRevision = 0;
    bool observingWindow = false;
    std::optional<NodeId> selectedNode;
    uint64_t selectedGeneration = 0;
    uint64_t parameterObserver;

    State(Lattice::NodeSystem& system, Inspector view, Instances children, ActionRouter& binds, PageInput& page)
        : inspector(std::move(view)), instances(std::move(children)), nodes(system), router(binds), input(page),
          parameterObserver(nodes.exports.observeParameters([this](auto id, Lattice::ParamChange change) {
              if (!clients.empty()) changedParams.insert(id);
              if (change == Lattice::ParamChange::Range || change == Lattice::ParamChange::Lock) rulesChanged = true;
              if (!observingWindow && change != Lattice::ParamChange::Remove && change != Lattice::ParamChange::Range &&
                  change != Lattice::ParamChange::Lock)
                  windowParameterChanged(id);
              if (!recordingLayout && change != Lattice::ParamChange::Remove && change != Lattice::ParamChange::Range &&
                  change != Lattice::ParamChange::Lock)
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
        request.values[entry->name] = Json::toJson(nodes.exports.value(id));
        nextStructure = {};
    }

    void recordWindow(const std::string& name, const json& observed, std::optional<uint64_t> applied = {}) {
        auto suppress = nodes.mutations.suppress();
        struct Restore {
            bool& flag;
            bool previous;
            ~Restore() { flag = previous; }
        } restore{observingWindow, std::exchange(observingWindow, true)};
        if (!instances.has("Window", name)) instances.add("Window", name);
        const auto id = *instances.child("Window", name);
        auto* windowObj = static_cast<Window*>(nodes.registry.require(id).object.ptr);
        const bool wasPlaced = windowObj && windowObj->placed;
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
            if (next && (Json::toJson(current) != Json::toJson(*next) || (entry.key() == "position" && !wasPlaced)))
                geometry[entry.key()] = *entry;
        }
        instances.set("Window", name, geometry);
    }

    json windowStates(const json& panelViews) {
        std::erase_if(geometryRequests, [&](const auto& entry) {
            const auto* node = nodes.registry.get(entry.first);
            return !node || node->state != NodeState::Active ||
                   nodes.registry.generation(entry.first) != entry.second.generation;
        });
        auto windows = instances.list("Window");
        for (auto& window : windows) {
            const auto windowName = window.at("name").get<std::string>();
            const auto id = *instances.child("Window", windowName);
            const auto* windowObj = static_cast<const Window*>(nodes.registry.require(id).object.ptr);
            window["placed"] = windowObj && windowObj->placed;
            if (windowObj && windowObj->openWhenEmpty) window["openWhenEmpty"] = true;
            if (bars) {
                if (auto bar = bars->project(Lattice::TreeView{nodes}, ::ExportsView{nodes}, instances.id(), "window",
                                             windowName, panelViews,
                                             [this](Lattice::ExportId exportId) { return describeLink(exportId); });
                    !bar.is_null())
                    window["titleBar"] = std::move(bar);
            }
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
        NodeId owner = Lattice::InvalidNodeId;
        GroupBounds bounds{};
        std::array<Lattice::ExportId, 4> sides{};
        bool occupied = false;
    };

    struct FoldChange {
        NodeId owner;
        int side;
        double threshold;
        double strip;
        double extent;
        double minimum;
        bool opening;
    };

    struct FoldPlan {
        std::vector<FoldChange> changes;
        double threshold;
        double strip;
        bool opening;
        std::array<double, 2> range;
    };

    std::vector<GroupGeometry> windowGroups(Lattice::ExportId source,
                                            const std::unordered_set<std::string>* moved = nullptr) const {
        const auto window = nodes.registry.require(nodes.exports.get(source)->owner).parent;
        const auto groupType = nodes.blueprints.find<Group>();
        const auto panelType = nodes.blueprints.find<Panel>();
        std::vector<GroupGeometry> result;
        for (const auto group : children(window, groupType)) {
            auto& geometry = result.emplace_back();
            geometry.owner = group;
            for (size_t index = 0; index < GroupSides.size(); ++index) {
                const auto id = nodes.exports.find(group, GroupSides[index]);
                geometry.sides[index] = id;
                geometry.bounds.sides[index] = nodes.exports.value(id).get<double>();
                geometry.bounds.moves[index] = moved ? moved->contains(sideAddress(id)) : followsSide(id, source);
            }
            const auto [left, top, right, bottom] = geometry.bounds.sides;
            geometry.occupied = left < right && top < bottom && !children(group, panelType).empty();
        }
        return result;
    }

    double openMinimum(NodeId window, int axis) const {
        if (const auto found = groupMinimum.find(window);
            found != groupMinimum.end() && found->second.generation == nodes.registry.generation(window))
            return found->second.size[axis];
        return 0.0;
    }

    json foldedState(NodeId group) const { return inspector.value(nodes.exports.find(group, "collapsed")); }

    static bool foldedAlong(const json& state, int axis) {
        if (!state.is_object()) return false;
        if (state.contains("axis")) return state.value("axis", "") == (axis == 0 ? "x" : "y");
        return state.value("letter", "") == (axis == 0 ? "h" : "v");
    }

    std::array<double, 2> sideRange(Lattice::ExportId source, std::span<const GroupGeometry> groups,
                                    std::span<const FoldChange> changes, bool includeOwnRules = true) const {
        const auto axis = sideAxis(nodes.exports.get(source)->name);
        const auto window = nodes.registry.require(nodes.exports.get(source)->owner).parent;
        const auto minimum = openMinimum(window, axis);
        std::vector<GroupBounds> rectangles;
        std::array<double, 2> range{0.0, 1.0};
        for (const auto& group : groups) {
            if (group.occupied) rectangles.push_back(group.bounds);
            for (size_t index = 0; index < GroupSides.size(); ++index) {
                const auto id = group.sides[index];
                if (!group.bounds.moves[index] || (!includeOwnRules && id == source)) continue;
                const auto rules = nodes.exports.rules(id);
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

    std::array<double, 2> sideRange(Lattice::ExportId source, bool includeOwnRules = true) const {
        return sideRange(source, windowGroups(source), {}, includeOwnRules);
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
        if (!isActiveParameter(id)) return {id, LinkState::Ready};
        bool stale = false;
        Lattice::Value value = nodes.exports.value(id);
        while (const auto* link = nodes.exports.link(id)) {
            if (!isActiveParameter(link->target)) return {Lattice::InvalidExportId, LinkState::Broken, link->name};
            if (!respectsLayout(id, link->target))
                return {Lattice::InvalidExportId, LinkState::Incompatible, link->name};
            Lattice::Value target = nodes.exports.value(link->target);
            const auto expected = Lattice::Exports::coerceLinkValue(target, link->component, value);
            stale |= !expected || Json::toJson(*expected) != Json::toJson(value);
            value = std::move(target);
            id = link->target;
        }
        return {id, stale ? LinkState::Stale : LinkState::Ready};
    }

    std::optional<json> linkChoices(Lattice::ExportId id, Lattice::ExportId source) const {
        std::optional<json> choices;
        const auto constrain = [&](Lattice::ExportId parameter) {
            auto declared = nodes.exports.rules(parameter).choices;
            if (declared.empty()) return;
            const auto options = Json::toJson(Lattice::Value{std::move(declared)});
            if (!choices) {
                choices = options;
                return;
            }
            std::erase_if(choices->get_ref<json::array_t&>(),
                          [&](const json& value) { return !std::ranges::contains(options, value); });
        };
        constrain(source);
        for (; id != source; id = nodes.exports.link(id)->target) constrain(id);
        return choices;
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
            through["node"] = nodes.exports.get(source)->owner;
            through["path"] = exportPath(source);
            if (auto choices = linkChoices(id, source)) through["choices"] = std::move(*choices);
        }
        return description;
    }

    void describeGroupSide(json& entry, Lattice::ExportId id) const {
        const auto& link = entry.at("link");
        const auto source = link.is_null() ? id : link.at("through").value("source", id);
        entry["effectiveRange"] = resizeRange(source);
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

    std::optional<FoldChange> foldCandidate(const GroupGeometry& group, int side, bool opening) const {
        const auto axis = side % 2;
        if (!group.occupied || !group.bounds.moves[side] || group.bounds.moves[(side + 2) % 4]) return std::nullopt;
        const auto window = nodes.registry.require(group.owner).parent;
        const auto found = foldMetrics.find(window);
        if (found == foldMetrics.end() || found->second.generation != nodes.registry.generation(window))
            return std::nullopt;
        const auto& [generation, extents, strips] = found->second;
        const auto measured = strips.find(nodes.registry.require(group.owner).name);
        if (measured == strips.end()) return std::nullopt;
        const auto state = foldedState(group.owner);
        if (opening ? !foldedAlong(state, axis) : !state.empty()) return std::nullopt;
        if (!opening && nodes.exports.value(nodes.exports.find(group.owner, "tabs")).get<std::string>() == "none")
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

    std::optional<FoldPlan> boundaryFold(Lattice::ExportId source, bool increasing,
                                         std::span<const GroupGeometry> groups,
                                         std::optional<NodeId> preferred = std::nullopt) const {
        const auto axis = sideAxis(nodes.exports.get(source)->name);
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

    std::optional<FoldPlan> boundaryFold(Lattice::ExportId source, bool increasing) const {
        return boundaryFold(source, increasing, windowGroups(source));
    }

    std::array<double, 2> resizeRange(Lattice::ExportId source) const {
        auto range = sideRange(source);
        for (const bool increasing : {false, true}) {
            if (const auto change = boundaryFold(source, increasing)) {
                const int limit = increasing ? 1 : 0;
                range[limit] = change->opening ? change->range[limit] : change->strip;
            }
        }
        return range;
    }

    json describeFold(const FoldChange& change, std::optional<double> gestureStart = std::nullopt) const {
        const auto& group = nodes.registry.require(change.owner);
        const auto axis = change.side % 2;
        const auto trailing = change.side >= 2;
        const auto previous =
            nodes.exports.value(nodes.exports.find(change.owner, GroupSides[change.side])).get<double>();
        const auto opposite = nodes.exports.find(change.owner, GroupSides[(change.side + 2) % 4]);
        const auto fixed = nodes.exports.value(opposite).get<double>();
        const auto currentSize = std::abs(previous - fixed);
        const auto start = gestureStart.value_or(previous);
        const auto startingSize = (start - fixed) * (trailing ? 1 : -1);
        const auto floor = openMinimum(group.parent, axis);
        const auto restoreSize = (inSideRange(start, {0.0, 1.0}) && startingSize >= std::max(currentSize, floor) - 1e-9)
                                     ? startingSize
                                     : currentSize;
        const auto previousEdge = inspector.value(nodes.exports.find(change.owner, "edge")).get<std::string>();
        const auto previousTabs = inspector.value(nodes.exports.find(change.owner, "tabs"));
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

    json describeFoldPlan(const FoldPlan& plan) const {
        json groups = json::array();
        for (const auto& change : plan.changes) groups.push_back(describeFold(change));
        return {{"threshold", plan.threshold}, {"position", plan.strip}, {"groups", std::move(groups)}};
    }

    void applyFold(Lattice::ExportId source, const FoldPlan& plan, double position,
                   std::optional<double> gestureStart = std::nullopt) {
        std::vector<json> descriptions;
        for (const auto& change : plan.changes) descriptions.push_back(describeFold(change, gestureStart));
        struct Restore {
            bool& flag;
            bool previous;
            ~Restore() { flag = previous; }
        } restore{recordingLayout, std::exchange(recordingLayout, true)};
        inspector.set(source, position);
        for (size_t i = 0; i < plan.changes.size(); ++i) {
            for (const auto name : {"tabs", "edge", "collapsed"}) {
                const auto target = nodes.exports.find(plan.changes[i].owner, name);
                if (const auto& next = descriptions[i].at(name); inspector.value(target) != next)
                    inspector.set(target, next);
            }
        }
        ++layoutEdits;
        nextStructure = {};
    }

    bool resizeFold(Lattice::ExportId source, double value, std::optional<double> gestureStart = std::nullopt) {
        if (!inSideRange(value, {0.0, 1.0})) return false;
        const auto previous = nodes.exports.value(source).get<double>();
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
        applyFold(source, *change, change->opening ? value : change->strip, gestureStart);
        return true;
    }

    bool snapBoundary(Lattice::ExportId id, Lattice::ExportId expectedSource, double value,
                      const std::string& coalesce = {}) {
        if (!isGroupSide(id)) return false;
        const auto link = traceParamLink(id);
        if (link.state != LinkState::Ready || link.source != expectedSource || hasIncompatibleFollower(link.source))
            return false;
        // A refused write, a fold, or another editor may have changed where the gesture ended.
        if (nodes.exports.value(link.source).get<double>() != value) return false;
        const auto reach = nodes.exports.value(nodes.exports.find(instances.id(), "snap_px")).get<int64_t>();
        const auto& source = *nodes.exports.get(link.source);
        const auto axis = sideAxis(source.name);
        const auto window = nodes.registry.require(source.owner).parent;
        const auto metrics = foldMetrics.find(window);
        if (metrics == foldMetrics.end() || metrics->second.generation != nodes.registry.generation(window))
            return false;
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
        auto group = nodes.mutations.group("layout", "layout", coalesce);
        if (*target != value) inspector.set(link.source, *target);
        const bool joined = joinBoundaryContacts(link.source);
        return *target != value || joined;
    }

    void recordFoldMetrics(const json& metrics) {
        for (const auto& item : metrics) {
            const auto window = instances.child("Window", item.at("window").get<std::string>());
            if (!window) continue;
            const auto extent = item.at("extent").get<std::array<double, 2>>();
            const auto minimum = item.at("minimum").get<std::array<double, 2>>();
            const auto positive = [](double value) { return std::isfinite(value) && value > 0; };
            if (!std::ranges::all_of(extent, positive) || !std::ranges::all_of(minimum, positive)) continue;
            const std::array normalized{minimum[0] / extent[0], minimum[1] / extent[1]};
            const auto generation = nodes.registry.generation(*window);
            FoldMetrics updated{generation, extent, {}};
            for (const auto& [group, strip] : item.at("strips").items()) {
                if (const auto value = strip.get<std::array<double, 2>>(); std::ranges::all_of(value, positive))
                    updated.strips.emplace(group, value);
            }
            auto& previous = foldMetrics[*window];
            auto& previousMinimum = groupMinimum[*window];
            if (previous.generation == generation && previous.extent == updated.extent &&
                previous.strips == updated.strips && previousMinimum.size == normalized)
                continue;
            previous = std::move(updated);
            previousMinimum = {generation, normalized};
            rulesChanged = true;
            nextStructure = {};
        }
    }

    json foldGesture(const json& request) {
        if (request.at("layoutEdits").get<uint64_t>() != layoutEdits ||
            request.at("layoutRevision").get<uint64_t>() != layoutRevision)
            return false;
        const auto group = findGroup(request.at("group").get<std::string>());
        if (!group) return false;
        const auto id = nodes.exports.find(group->id(), request.at("side").get<std::string>());
        if (!isGroupSide(id)) return false;
        const auto axis = sideAxis(nodes.exports.get(id)->name);
        const auto window = nodes.registry.require(group->id()).parent;
        const auto metrics = foldMetrics.find(window);
        if (metrics == foldMetrics.end() || metrics->second.generation != nodes.registry.generation(window))
            return false;
        const auto start = request.at("start").get<double>();
        const auto tolerance = 0.5001 / metrics->second.extent[axis];
        const auto& edges = request.at("edges");
        const auto matching = [&](const auto& groups, const auto& expected) {
            size_t moving = 0;
            for (const auto& group : groups) {
                if (!group.occupied) continue;
                for (const auto side : {axis, axis + 2}) {
                    if (!group.bounds.moves[side]) continue;
                    if (!expected.contains(sideAddress(group.sides[side])) ||
                        std::abs(group.bounds.sides[side] - start) > tolerance)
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

        const auto source = traceParamLink(id);
        if (source.state != LinkState::Ready) return false;
        const auto expected = edges.get<std::unordered_set<std::string>>();
        if (!matching(windowGroups(source.source), expected)) return false;
        auto layoutScope = nodes.mutations.group("layout", "layout");
        return resizeFold(source.source, request.at("position").get<double>());
    }

    bool toggleFold(const json& request) {
        if (request.at("layoutEdits").get<uint64_t>() != layoutEdits ||
            request.at("layoutRevision").get<uint64_t>() != layoutRevision)
            return false;
        const auto group = findGroup(request.at("group").get<std::string>());
        return group && toggleFold(group->id(), request.at("side").get<std::string>());
    }

    bool toggleFold(NodeId group, std::string_view side) {
        const auto target = nodes.exports.find(group, side);
        if (!isGroupSide(target)) return false;
        const auto axis = sideAxis(nodes.exports.get(target)->name);
        const auto source = traceParamLink(target);
        if (source.state != LinkState::Ready || hasIncompatibleFollower(source.source)) return false;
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
        auto layoutScope = nodes.mutations.group("layout", "layout");
        applyFold(source.source, *plan, position);
        return true;
    }

    [[noreturn]] static void rejectSideRange() {
        throw Failure(json{{"code", "Range"}, {"message", "Value is outside the layout range"}});
    }

    void setLinked(Lattice::ExportId id, Lattice::ExportId expectedSource, const json& value,
                   std::optional<double> start, const std::string& coalesce = {}) {
        if (!isActiveParameter(id) || !nodes.exports.link(id))
            throw Failure(json{{"code", "Link"}, {"message", "The parameter has no link"}});
        const auto link = traceParamLink(id);
        if (link.state != LinkState::Ready || link.source != expectedSource)
            throw Failure(json{{"code", "Link"}, {"message", "The source cannot be edited through this link"}});
        if (value.is_string() && value.get_ref<const std::string&>().starts_with('&'))
            throw Failure(json{{"code", "Type"}, {"message", "Expected a value for the source"}});
        if (value.is_number() && hasIncompatibleFollower(link.source))
            throw Failure(json{{"code", "Link"}, {"message", "A dependent boundary uses an incompatible link"}});
        std::optional<Lattice::Mutations::GroupScope> group;
        if (isGroupSide(link.source)) {
            group.emplace(nodes.mutations.group("layout", "layout", coalesce));
        } else if (!coalesce.empty()) {
            const auto* entry = nodes.exports.get(link.source);
            group.emplace(nodes.mutations.group(entry ? entry->name : "param", "param", coalesce));
        }
        if (isGroupSide(link.source)) {
            if (!value.is_number()) throw Failure(json{{"code", "Type"}, {"message", "Expected a coordinate"}});
            if (resizeFold(link.source, value.get<double>(), start)) return;
            if (!inSideRange(value.get<double>(), sideRange(link.source))) rejectSideRange();
        } else if (value.is_object() && value.contains("range") && inspector.value(link.source).is_number()) {
            throw Failure(json{{"code", "Type"}, {"message", "Expected a value for the source"}});
        }
        inspector.set(link.source, value);
        if (!start && isGroupSide(link.source)) joinBoundaryContacts(link.source);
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

    bool joinContact(Lattice::ExportId source, const GroupGeometry& group, int side,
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

    bool joinBoundaryContacts(Lattice::ExportId source) {
        const auto axis = sideAxis(nodes.exports.get(source)->name);
        const auto groups = windowGroups(source);
        bool joined = false;
        for (const auto& group : groups) {
            if (!group.occupied) continue;
            joined |= joinContact(source, group, axis, groups);
            joined |= joinContact(source, group, axis + 2, groups);
        }
        return joined;
    }

    void setGroupSide(Lattice::ExportId id, const json& value, std::optional<double> start,
                      const std::string& coalesce = {}) {
        auto group = nodes.mutations.group("layout", "layout", coalesce);
        const auto* next = &value;
        const bool rangeEdit = value.is_object() && value.contains("range") && value.contains("value");
        if (rangeEdit) next = &value.at("value");
        bool joins = false;
        if (next->is_number()) {
            const auto coordinate = next->get<double>();
            if (!rangeEdit && !nodes.exports.link(id) && resizeFold(id, coordinate, start)) return;
            const auto [min, max] = sideRange(id, !rangeEdit);
            if (!inSideRange(coordinate, {min, max})) rejectSideRange();
            joins = !start && !rangeEdit && !nodes.exports.link(id);
        }
        inspector.set(id, value);
        if (joins) joinBoundaryContacts(id);
    }

    json panelTree(json& groups, const json* panelViews = nullptr) const {
        // A pre-hierarchy profile has its panels directly under Wgui until its saved grid is restored.
        auto panels = instances.list("Panel");
        for (auto& panel : panels) {
            panel.erase("group");
            panel["generation"] =
                nodes.registry.generation(*instances.child("Panel", panel.at("name").get<std::string>()));
        }
        for (const auto window : children(instances.id(), nodes.blueprints.id<Window>())) {
            const auto windowName = nodes.registry.require(window).name;
            const Instances parent{nodes, window};
            for (auto group : parent.list("Group")) {
                const auto name = group.at("name").get<std::string>();
                const auto contents = *parent.under("Group", name);
                for (auto panel : contents.list("Panel")) {
                    panel["group"] = name;
                    panel["window"] = windowName;
                    panel["generation"] =
                        nodes.registry.generation(*contents.child("Panel", panel.at("name").get<std::string>()));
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
                if (panelViews && bars) {
                    if (auto bar = bars->project(Lattice::TreeView{nodes}, ::ExportsView{nodes}, instances.id(),
                                                 "group", name, *panelViews,
                                                 [this](Lattice::ExportId exportId) { return describeLink(exportId); });
                        !bar.is_null())
                        group["titleBar"] = std::move(bar);
                }
                groups.push_back(std::move(group));
            }
        }
        return panels;
    }

    Instances ensure(const Instances& owner, std::string_view type, const std::string& name) const {
        if (!owner.has(type, name)) owner.add(type, name);
        return *owner.under(type, name);
    }

    bool hasSelected() const {
        if (!selectedNode) return false;
        const auto* node = nodes.registry.get(*selectedNode);
        return node && node->state == NodeState::Active &&
               nodes.registry.generation(*selectedNode) == selectedGeneration;
    }

    std::string selectedPath() const {
        if (!hasSelected()) return {};
        const Lattice::TreeView tree{nodes};
        const auto root = tree.root(instances.id());
        const auto full = tree.path(*selectedNode);
        const auto prefix = tree.path(root);
        if (full.size() <= prefix.size()) return "/";
        return full.substr(prefix.size());
    }

    void removeEmptyWindow(NodeId window) {
        const auto& model = *static_cast<const Window*>(nodes.registry.require(window).object.ptr);
        if (!model.openWhenEmpty && children(window, nodes.blueprints.id<Group>()).empty())
            nodes.builder.del(instances.id(), window);
    }

    void newWindow() {
        std::string name;
        do { name = std::format("window-{}", nextWindow++); } while (instances.has("Window", name));
        instances.add("Window", name);
        const auto id = *instances.child("Window", name);
        static_cast<Window*>(nodes.registry.require(id).object.ptr)->openWhenEmpty = true;
        nextStructure = {};
    }

    void windowCommand(const std::string& name, std::string_view command) {
        if (name.empty() || !instances.child("Window", name)) throw std::invalid_argument("Unknown window");
        for (const auto& [id, client] : clients)
            send(id, json{{"event", "windowCommand"}, {"window", name}, {"command", std::string(command)}});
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
                    (!nodes.exports.link(id) && Json::toJson(nodes.exports.value(id)) == params.at(side)))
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
            if (!windowNames.contains(nodes.registry.require(window).name)) removeEmptyWindow(window);
        }
        nextStructure = {};
    }

    void addPanel(const std::string& name, const std::string& kind, const std::string& groupName,
                  const std::string& windowName) {
        if (findPanel(name)) throw std::invalid_argument("The panel already exists");
        auto group = findGroup(groupName);
        if (!group) group.emplace(ensure(ensure(instances, "Window", windowName), "Group", groupName));
        group->add("Panel", name);
        group->set("Panel", name, json{{"kind", kind}});
    }

    std::optional<NodeId> removePanel(const std::string& name, std::optional<uint64_t> generation = {}) {
        const auto panel = findPanel(name);
        if (!panel || (generation && nodes.registry.generation(panel->id()) != *generation)) return std::nullopt;
        const auto parent = nodes.registry.require(panel->id()).parent;
        nodes.builder.del(parent, panel->id());
        return parent;
    }

    void closePanel(const std::string& name, int64_t generation) {
        const auto parent = removePanel(name, uint64_t(generation));
        if (!parent) throw std::invalid_argument("The panel instance is no longer open");
        const auto active = nodes.exports.find(*parent, "active");
        if (active != Lattice::InvalidExportId && nodes.exports.value(active).get<std::string>() == name) {
            const auto remaining = children(*parent, nodes.blueprints.id<Panel>());
            const auto next = remaining.empty() ? std::string{} : nodes.registry.require(remaining.front()).name;
            (void)nodes.exports.set(active, Lattice::Value{next});
        }
        layoutStructureEdit = ++layoutEdits;
        nextStructure = {};
    }

    std::string activatePanel(const std::string& kind, const std::string& preferredGroup, const std::string& windowName,
                              bool newInstance) {
        const auto views = catalogViews();
        if (!std::ranges::any_of(views, [&](const auto& view) { return view.value("kind", "") == kind; }))
            throw std::invalid_argument("Unknown panel kind");
        const auto window = ensure(instances, "Window", windowName);
        const auto groupType = nodes.blueprints.id<Group>();
        const auto panelType = nodes.blueprints.id<Panel>();
        const auto panelIn = [&](NodeId windowId) -> std::optional<std::pair<NodeId, std::string>> {
            for (const auto group : children(windowId, groupType))
                for (const auto id : children(group, panelType)) {
                    if (nodes.exports.value(nodes.exports.find(id, "kind")).get<std::string>() == kind)
                        return std::pair{group, nodes.registry.require(id).name};
                }
            return std::nullopt;
        };
        if (!newInstance) {
            auto existing = panelIn(window.id());
            for (const auto other : children(instances.id(), nodes.blueprints.id<Window>())) {
                if (existing) break;
                if (other != window.id()) existing = panelIn(other);
            }
            if (existing) {
                const auto& [owner, name] = *existing;
                const auto& group = nodes.registry.require(owner);
                Instances{nodes, group.parent}.set("Group", group.name, json{{"active", name}});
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
                groupName = nodes.registry.require(groups.front()).name;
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

    static std::optional<double> gestureStart(const json& request) {
        if (const auto start = request.find("gestureStart"); start != request.end() && start->is_number())
            return start->get<double>();
        return std::nullopt;
    }

    static std::string gestureKey(const json& request) {
        if (const auto key = request.find("gesture"); key != request.end() && key->is_string())
            return key->get<std::string>();
        return {};
    }

    void selectHistoryStack(std::string_view name) {
        const NodeId treeRoot = nodes.ops.root(instances.id());
        for (const NodeId child : nodes.registry.children(treeRoot)) {
            const auto& info = nodes.registry.require(child);
            if (info.state != Lattice::NodeState::Active) continue;
            const std::string_view type = info.type() == Lattice::InvalidBlueprintId
                                              ? std::string_view{}
                                              : nodes.blueprints.require(info.type()).name;
            if (type != "History" && info.name != "History") continue;
            const Lattice::ExportId action = nodes.exports.find(child, "select");
            if (action == Lattice::InvalidExportId) return;
            Lattice::ActionContext ctx{child};
            const std::vector<Lattice::Value> args{Lattice::Value{std::string{name}}};
            nodes.exports.invoke(action, ctx, args);
            return;
        }
    }

    json dispatch(uint64_t id, Client& client, const json& request) {
        const std::string op = request.value("op", "");
        if (op == "hello") {
            if (request.value("protocol", 0) != ProtocolVersion)
                throw Failure(
                    json{{"code", "Protocol"}, {"message", std::format("Server speaks protocol {}", ProtocolVersion)}});
            return json{{"protocol", ProtocolVersion}, {"snapshot", snapshot}};
        }
        if (op == "screenshotResult") return nullptr;
        if (op == "tree") return snapshot;
        if (op == "addPanel") {
            addPanel(request.at("name").get<std::string>(), request.at("kind").get<std::string>(),
                     request.value("group", std::string("unassigned")), request.value("window", std::string("main")));
            return nullptr;
        }
        if (op == "removePanel") {
            removePanel(request.at("name").get<std::string>());
            return nullptr;
        }
        if (op == "arrangeTree") {
            if (request.value("layoutEdits", layoutEdits) != layoutEdits ||
                request.value("layoutRevision", layoutRevision) != layoutRevision)
                throw Failure(json{{"code", "StaleLayout"}, {"message", "The workspace has changed"}});
            {
                auto layoutScope = nodes.mutations.group("layout", "layout");
                arrangeTree(request.at("windows"));
            }
            if (const auto metrics = request.find("foldMetrics"); metrics != request.end()) recordFoldMetrics(*metrics);
            if (const auto changes = request.find("layoutChanges"); changes != request.end())
                layoutChanges = std::max<int64_t>(0, changes->get<int64_t>());
            return nullptr;
        }
        if (op == "foldBoundary") return foldGesture(request);
        if (op == "toggleFold") return toggleFold(request);
        if (op == "snapBoundary")
            return snapBoundary(request.at("id").get<Lattice::ExportId>(),
                                request.at("source").get<Lattice::ExportId>(), request.at("value").get<double>(),
                                gestureKey(request));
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
                    const auto metrics = foldMetrics.find(window);
                    // Once reported, a viewport and its minima follow the same saved geometry.
                    if (metrics == foldMetrics.end() || metrics->second.generation != generation) {
                        auto& previous = groupMinimum[window];
                        if (previous.generation != generation || previous.size != limits) {
                            previous = {generation, limits};
                            rulesChanged = true;
                            nextStructure = {};
                        }
                    }
                }
            }
            return nullptr;
        }
        if (op == "removeWindow") {
            const auto name = request.at("name").get<std::string>();
            if (const auto window = instances.under("Window", name)) {
                const auto groups = children(window->id(), nodes.blueprints.id<Group>());
                if (std::ranges::any_of(
                        groups, [&](auto group) { return !children(group, nodes.blueprints.id<Panel>()).empty(); }))
                    throw std::invalid_argument("The window still contains panels");
                for (const auto group : groups) nodes.builder.del(window->id(), group);
                static_cast<Window*>(nodes.registry.require(window->id()).object.ptr)->openWhenEmpty = false;
                removeEmptyWindow(window->id());
                nextStructure = {};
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
        if (op == "streamOpen") return openTerminalStream(id, request);
        if (op == "streamWrite") {
            const auto panel = request.at("panel").get<std::string>();
            const auto decoded = base64Decode(request.at("data").get_ref<const std::string&>());
            if (!decoded) throw Failure(json{{"code", "Protocol"}, {"message", "Invalid base64 stream data"}});
            if (auto* source = terminalSource(panel)) source->write(*decoded);
            return nullptr;
        }
        if (op == "streamResize") {
            const auto panel = request.at("panel").get<std::string>();
            const auto cols = std::clamp<uint32_t>(request.at("cols").get<uint32_t>(), 1, 1024);
            const auto rows = std::clamp<uint32_t>(request.at("rows").get<uint32_t>(), 1, 512);
            if (const auto found = terminalStreams.find(panel); found != terminalStreams.end()) {
                found->second.cols = cols;
                found->second.rows = rows;
                if (auto* source = terminalSource(panel, found->second)) source->resize(cols, rows);
            }
            return nullptr;
        }
        if (op == "streamClose") {
            terminalStreams.erase(request.at("panel").get<std::string>());
            return nullptr;
        }
        if (op == "dataOpen") return openDataStream(id, request);
        if (op == "dataConfigure") {
            const auto streamId = request.at("stream").get<uint32_t>();
            if (const auto found = dataStreams.find(streamId); found != dataStreams.end() && found->second.client == id)
                configureDataLink(found->second, request);
            return nullptr;
        }
        if (op == "dataAck") {
            const auto streamId = request.at("stream").get<uint32_t>();
            if (const auto found = dataStreams.find(streamId); found != dataStreams.end() && found->second.client == id)
                found->second.unshown = std::max(0, found->second.unshown - 1);
            return nullptr;
        }
        if (op == "dataClose") {
            const auto streamId = request.at("stream").get<uint32_t>();
            if (const auto found = dataStreams.find(streamId); found != dataStreams.end() && found->second.client == id)
                dataStreams.erase(found);
            return nullptr;
        }
        if (op == "select") {
            const auto target = request.value("id", json(nullptr));
            if (target.is_null()) {
                selectedNode.reset();
                selectedGeneration = 0;
            } else {
                const auto nodeId = target.get<NodeId>();
                const auto* node = nodes.registry.get(nodeId);
                if (node && node->state == NodeState::Active) {
                    selectedNode = nodeId;
                    selectedGeneration = nodes.registry.generation(nodeId);
                } else {
                    selectedNode.reset();
                    selectedGeneration = 0;
                }
            }
            for (const auto name : {"selected", "selected_path"})
                if (const auto exportId = nodes.exports.find(instances.id(), name);
                    exportId != Lattice::InvalidExportId)
                    changedParams.insert(exportId);
            nextStructure = {};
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
                entry["path"] = exportPath(exportId);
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
                      request.at("value"), gestureStart(request), gestureKey(request));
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
        if (op == "setLock") {
            const auto exportId = request.at("id").get<Lattice::ExportId>();
            inspector.setLocked(exportId, request.at("locked").get<bool>());
            changedParams.insert(exportId);
            nextStructure = {};
            return nullptr;
        }
        if (op == "set") {
            const auto exportId = request.at("id").get<Lattice::ExportId>();
            const auto& value = request.at("value");
            const auto gesture = gestureKey(request);
            if (isGroupSide(exportId)) {
                setGroupSide(exportId, value, gestureStart(request), gesture);
            } else {
                std::optional<Lattice::Mutations::GroupScope> editScope;
                if (!gesture.empty()) {
                    const auto* entry = nodes.exports.get(exportId);
                    editScope.emplace(nodes.mutations.group(entry ? entry->name : "param", "param", gesture));
                }
                inspector.set(exportId, value);
            }
            return nullptr;
        }
        if (op == "reset") {
            inspector.reset(request.at("id").get<Lattice::ExportId>());
            return nullptr;
        }
        if (op == "rows")
            return inspector.rows(request.at("id").get<NodeId>(), request.value("first", int64_t{0}),
                                  request.value("count", int64_t{32}));
        if (op == "setCell") {
            const auto column = request.at("column").get<std::string>();
            const auto gesture = gestureKey(request);
            std::optional<Lattice::Mutations::GroupScope> editScope;
            if (!gesture.empty()) editScope.emplace(nodes.mutations.group(column, "table", gesture));
            inspector.setCell(request.at("id").get<NodeId>(), request.at("row").get<int64_t>(), column,
                              request.at("value"));
            return nullptr;
        }
        if (op == "invoke")
            return inspector.invoke(request.at("id").get<Lattice::ExportId>(), request.value("args", json::array()));
        if (op == "historyStack") {
            selectHistoryStack(request.at("stack").get_ref<const std::string&>());
            return nullptr;
        }
        if (op == "locale") {
            if (locales) return locales->payload();
            return json{{"locale", "en"},
                        {"fallback", "en"},
                        {"revision", 0},
                        {"locales", json::array()},
                        {"messages", json::object()}};
        }
        if (op == "icons") {
            if (icons) return icons->payload();
            return json{{"revision", 0}, {"icons", json::object()}};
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
        const auto width = request.at("width").get<uint32_t>();
        const auto height = request.at("height").get<uint32_t>();
        const bool panel = request.value("panel", false);
        const bool shareable = request.value("shared", false);
        const double hz = std::clamp(request.value("hz", 60.0), 10.0, 500.0);
        const bool resized = opened || stream.client != client || stream.implementation != implementation ||
                             stream.panel != panel || stream.shareable != shareable || stream.width != width ||
                             stream.height != height;
        stream.implementation = implementation;
        stream.panel = panel;
        stream.shareable = shareable;
        streamAreas[stream.id] = {found->first, stream.panel};
        stream.client = client;
        stream.width = width;
        stream.height = height;
        stream.hz = hz;
        if (resized) stream.sized = false;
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

    Lattice::BlueprintId terminalImplementation(const std::string& name) const {
        const auto api = nodes.blueprints.find<TerminalStreamAPI>();
        if (api != Lattice::InvalidBlueprintId)
            for (const auto implementation : nodes.blueprints.implementations(api))
                if (name.empty() || nodes.blueprints.get(implementation)->name == name) return implementation;
        throw Failure(json{{"code", "NotFound"},
                           {"message", name.empty() ? std::string("No package provides terminal streams")
                                                    : std::format("No terminal stream '{}'", name)}});
    }

    TerminalStreamAPI* terminalSource(const std::string& panel, const TerminalLink& link, bool build = false) const {
        const auto at = findPanel(panel);
        if (!at) return nullptr;
        const auto api = nodes.blueprints.find<TerminalStreamAPI>();
        const std::string name = "terminal-" + panel;
        if (build && !at->has(TerminalType, name)) at->addImplementation(link.implementation, name);
        return static_cast<TerminalStreamAPI*>(at->object(TerminalType, name, api));
    }

    TerminalStreamAPI* terminalSource(const std::string& panel) const {
        const auto found = terminalStreams.find(panel);
        return found == terminalStreams.end() ? nullptr : terminalSource(panel, found->second);
    }

    json openTerminalStream(uint64_t client, const json& request) {
        const auto panel = request.at("panel").get<std::string>();
        const auto implementation = terminalImplementation(request.value("source", std::string{}));
        auto [found, opened] = terminalStreams.try_emplace(panel);
        auto& link = found->second;
        if (opened) link.id = nextTerminalStream++;
        link.client = client;
        link.implementation = implementation;
        link.cols = std::clamp<uint32_t>(request.value("cols", 80u), 1, 1024);
        link.rows = std::clamp<uint32_t>(request.value("rows", 24u), 1, 512);
        link.initialized = false;
        link.closedSent = false;

        std::string snapshotBytes;
        bool isClosed = false;
        int code = 0;
        if (auto* source = terminalSource(panel, link, true)) {
            source->resize(link.cols, link.rows);
            (void)source->read();
            snapshotBytes = source->snapshot();
            isClosed = source->closed();
            code = source->exitCode();
            link.initialized = true;
            link.closedSent = isClosed;
        }
        return json{
            {"stream", link.id}, {"snapshot", base64Encode(snapshotBytes)}, {"closed", isClosed}, {"exitCode", code}};
    }

    void pushTerminalStreams() {
        for (auto& [panel, link] : terminalStreams) {
            auto* source = terminalSource(panel, link, true);
            if (!source) continue;
            if (!link.initialized) {
                source->resize(link.cols, link.rows);
                (void)source->read();
                const auto snapshotBytes = source->snapshot();
                if (!snapshotBytes.empty())
                    send(link.client,
                         json{{"event", "streamData"}, {"stream", link.id}, {"data", base64Encode(snapshotBytes)}});
                link.initialized = true;
            } else {
                const auto chunk = source->read();
                if (!chunk.empty())
                    send(link.client,
                         json{{"event", "streamData"}, {"stream", link.id}, {"data", base64Encode(chunk)}});
            }
            const bool isClosed = source->closed();
            if (isClosed && !link.closedSent) {
                link.closedSent = true;
                send(link.client,
                     json{{"event", "streamClosed"}, {"stream", link.id}, {"exitCode", source->exitCode()}});
            } else if (!isClosed && link.closedSent) {
                link.closedSent = false;
            }
        }
    }

    Lattice::BlueprintId dataImplementation(const std::string& name) const {
        const auto api = nodes.blueprints.find<DataStreamAPI>();
        if (api != Lattice::InvalidBlueprintId)
            for (const auto implementation : nodes.blueprints.implementations(api))
                if (name.empty() || nodes.blueprints.get(implementation)->name == name) return implementation;
        throw Failure(json{{"code", "NotFound"},
                           {"message", name.empty() ? std::string("No package provides data streams")
                                                    : std::format("No data stream '{}'", name)}});
    }

    DataStreamAPI* dataSource(const DataLink& link, bool build = false) const {
        const auto at = findPanel(link.panel);
        if (!at) return nullptr;
        const auto api = nodes.blueprints.find<DataStreamAPI>();
        const std::string name = link.source.empty() ? "data-" + link.panel : "data-" + link.panel + "-" + link.source;
        if (build && !at->has(DataStreamType, name)) at->addImplementation(link.implementation, name);
        return static_cast<DataStreamAPI*>(at->object(DataStreamType, name, api));
    }

    void configureDataLink(DataLink& link, const json& request) {
        if (const auto hzIt = request.find("hz"); hzIt != request.end() && hzIt->is_number()) {
            link.hz = std::clamp(hzIt->get<double>(), 1.0, MaxDataHz);
            link.period = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / link.hz));
        }
        const auto paramsIt = request.find("params");
        if (paramsIt != request.end() && paramsIt->is_object()) {
            if (link.table) {
                if (const auto f = paramsIt->find("first"); f != paramsIt->end() && f->is_number_integer())
                    link.first = static_cast<uint32_t>(std::max<int64_t>(0, f->get<int64_t>()));
                if (const auto c = paramsIt->find("count"); c != paramsIt->end() && c->is_number_integer())
                    link.count = static_cast<uint32_t>(std::max<int64_t>(0, c->get<int64_t>()));
            } else {
                link.paramsJson = paramsIt->dump();
                if (auto* source = dataSource(link)) source->configure(link.paramsJson);
            }
        }
        link.stamp = 0;
        link.next = {};
    }

    json openDataStream(uint64_t client, const json& request) {
        DataLink link;
        link.client = client;
        link.id = nextDataStream++;
        link.hz = std::clamp(request.value("hz", MaxHz), 1.0, MaxDataHz);
        link.period = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / link.hz));
        const auto params = request.value("params", json::object());

        if (request.contains("node")) {
            const auto nodeId = request.at("node").get<NodeId>();
            const auto* node = nodes.registry.get(nodeId);
            if (!node || node->state != NodeState::Active)
                throw Failure(json{{"code", "NotFound"}, {"message", std::format("No node #{}", nodeId)}});
            const auto viewId = nodes.exports.find(nodeId, "view");
            if (viewId == Lattice::InvalidExportId) return json{{"stream", 0}, {"supported", false}};
            Lattice::ActionContext ctx{nodeId};
            nodes.exports.invoke(viewId, ctx, {});
            if (ctx.output().empty() || !std::holds_alternative<Lattice::ActionView>(ctx.output().front()))
                return json{{"stream", 0}, {"supported", false}};
            const auto& view = std::get<Lattice::ActionView>(ctx.output().front());
            if (!view.is<Lattice::Table>()) return json{{"stream", 0}, {"supported", false}};
            const auto* table = &view.as<Lattice::Table>();
            link.node = nodeId;
            link.generation = nodes.registry.generation(nodeId);
            link.viewExport = viewId;
            link.table = table;
            link.first = static_cast<uint32_t>(std::max<int64_t>(0, params.value("first", int64_t{0})));
            link.count = static_cast<uint32_t>(std::max<int64_t>(0, params.value("count", int64_t{32})));

            std::vector<std::byte> probe;
            uint64_t probeStamp = 0;
            if (!table->readBinaryWindow(link.first, std::min<uint32_t>(link.count, 1u), probe, probeStamp))
                return json{{"stream", 0}, {"supported", false}};
        } else {
            link.panel = request.at("panel").get<std::string>();
            link.source = request.value("source", std::string{});
            link.implementation = dataImplementation(link.source);
            link.paramsJson = params.dump();
            if (auto* source = dataSource(link, true))
                source->configure(link.paramsJson);
            else
                return json{{"stream", 0}, {"supported", false}};
        }

        const uint32_t id = link.id;
        dataStreams.emplace(id, std::move(link));
        return json{{"stream", id}, {"supported", true}};
    }

    void pushDataStreams() {
        const auto now = Clock::now();
        for (auto it = dataStreams.begin(); it != dataStreams.end();) {
            auto& link = it->second;
            bool alive = true;
            bool ok = true;
            if (link.table) {
                const auto* node = nodes.registry.get(link.node);
                const auto* exp = nodes.exports.get(link.viewExport);
                alive = node && node->state == NodeState::Active &&
                        nodes.registry.generation(link.node) == link.generation && exp && exp->owner == link.node;
                if (alive && link.unshown < MaxUnshown && now >= link.next) {
                    link.next = now + link.period;
                    ok = link.table->readBinaryWindow(link.first, link.count, link.buffer, link.stamp);
                }
            } else {
                auto* source = dataSource(link);
                alive = source != nullptr;
                if (alive && link.unshown < MaxUnshown && now >= link.next) {
                    link.next = now + link.period;
                    ok = source->poll(link.buffer, link.stamp);
                }
            }
            if (!alive || !ok) {
                send(link.client, json{{"event", "dataClosed"}, {"stream", link.id}});
                it = dataStreams.erase(it);
                continue;
            }
            if (!link.buffer.empty()) {
                ++link.sequence;
                std::string message(FrameHeader + link.buffer.size(), '\0');
                const uint32_t header[4]{link.id, static_cast<uint32_t>(link.buffer.size()), 0u, 1u};
                std::memcpy(message.data(), header, sizeof(header));
                std::memcpy(message.data() + sizeof(header), &link.sequence, sizeof(link.sequence));
                std::memcpy(message.data() + FrameHeader, link.buffer.data(), link.buffer.size());
                transport.sendBinary(link.client, std::move(message));
                ++link.unshown;
                link.buffer.clear();
            }
            ++it;
        }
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
            if ((frame.shared.handle >= 0 || !frame.pixels.empty()) && frame.contain != stream.contain) {
                stream.contain = frame.contain;
                send(stream.client, json{{"event", "frameFit"}, {"stream", stream.id}, {"contain", stream.contain}});
            }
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
            Lattice::Message::exception("Wgui", error);
            reply["ok"] = false;
            reply["error"] = json{{"code", "Invalid"}, {"message", error.what()}};
        }
        send(id, reply);
    }

    json routerBinds() const {
        json result = json::object();
        for (const auto& entry : router.bindings())
            if (!entry.verb.empty()) result[entry.verb] = entry.triggers;
        return result;
    }

    void publishStructure(Clock::time_point now, int64_t snapPx) {
        if (now < nextStructure) return;
        nextStructure = now + StructurePeriod;
        auto panelViews = catalogViews();
        auto floatingViewsJson = catalogFloatingViews();
        auto tree = inspector.tree();
        auto stylesheet = styleFile(tree);
        auto groups = json::array();
        const auto linkDesc = [this](Lattice::ExportId exportId) { return describeLink(exportId); };
        auto panels = panelTree(groups, &panelViews);
        auto windows = windowStates(panelViews);
        const Lattice::TreeView treeView{nodes};
        const ::ExportsView exportsView{nodes};
        auto panelBarsJson =
            bars ? bars->projectPanels(treeView, exportsView, instances.id(), panelViews, linkDesc) : json::object();
        auto contextMenusJson =
            bars ? bars->projectContexts(treeView, exportsView, instances.id(), panelViews, linkDesc) : json::object();
        auto defaultWindowBar =
            bars ? bars->project(treeView, exportsView, instances.id(), "window", "default", panelViews, linkDesc)
                 : json(nullptr);
        json next{{"nodes", std::move(tree)},
                  {"pending", inspector.pending()},
                  {"panels", std::move(panels)},
                  {"panelViews", std::move(panelViews)},
                  {"floatingViews", std::move(floatingViewsJson)},
                  {"panelBars", std::move(panelBarsJson)},
                  {"contextMenus", std::move(contextMenusJson)},
                  {"windowBar", std::move(defaultWindowBar)},
                  {"selectedPath", selectedPath()},
                  {"windows", std::move(windows)},
                  {"styleFile", std::move(stylesheet)},
                  {"locale", locales ? locales->current() : std::string("en")},
                  {"localeRevision", locales ? locales->revision() : uint64_t{0}},
                  {"iconsRevision", icons ? icons->revision() : uint64_t{0}},
                  {"binds", routerBinds()},
                  {"bindsRevision", router.revision()},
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
        const auto type = nodes.blueprints.find<Lattice::FileVariants>();
        if (type == Lattice::InvalidBlueprintId) return nullptr;
        for (const auto& node : tree) {
            if (node.at("type") != "Theme") continue;
            for (const auto child : nodes.registry.children(node.at("id").get<Lattice::NodeId>())) {
                const auto* variants = static_cast<const Lattice::FileVariants*>(nodes.query.resolve(child, type));
                if (variants && variants->name == "style" && !variants->selected().empty()) {
                    const auto path = variants->selected().generic_u8string();
                    return std::string(path.begin(), path.end());
                }
            }
        }
        return nullptr;
    }

    // Null until every package panel view, header widget, and floating view has its child: the interface waits.
    json catalogViews() {
        const auto catalog = instances.under("PanelCatalog", "catalog");
        if (!catalog) return json::array();
        const auto panelApi = nodes.blueprints.find<PanelView>();
        const auto widgetApi = nodes.blueprints.find<TitleBarWidget>();
        const auto floatingApi = nodes.blueprints.find<FloatingView>();
        const uint64_t rev = nodes.blueprints.revision();
        if (viewsRevision != rev) {
            catalog->addEach("PanelView", panelApi);
            catalog->addEach("TitleBarWidget", widgetApi);
            catalog->addEach("FloatingView", floatingApi);
            viewsRevision = rev;
        }
        return (catalog->hasEach("PanelView", panelApi) && catalog->hasEach("TitleBarWidget", widgetApi) &&
                catalog->hasEach("FloatingView", floatingApi))
                   ? catalog->list("PanelView")
                   : json(nullptr);
    }

    json catalogFloatingViews() {
        const auto catalog = instances.under("PanelCatalog", "catalog");
        return catalog ? catalog->list("FloatingView") : json::array();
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

Lattice::ParamResult Bridge::loadLayout(Lattice::DocumentIO& io, const std::filesystem::path& file) {
    try {
        const auto document = io.read(file);
        auto layout = parseLayout(Json::toJson(Lattice::Value(document.root())));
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

Lattice::Document Bridge::captureLayout() const {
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
    return Lattice::Document{Json::valueFromJson(tree)->get<Lattice::Object>()};
}

int64_t Bridge::layoutChanges() const noexcept { return state_->layoutChanges; }

void Bridge::useLocales(Lattice::DocumentIO& io, std::string fallback) {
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

void Bridge::useBars(Lattice::DocumentIO& io, std::vector<std::filesystem::path> roots) {
    state_->bars = std::make_unique<BarCatalog>(io, std::move(roots));
    state_->nextLocalePoll = {};
    state_->nextStructure = {};
}

void Bridge::reloadBars() {
    if (!state_->bars) return;
    state_->bars->reload();
    state_->rulesChanged = true;
    state_->nextStructure = {};
}

void Bridge::useIcons(std::vector<std::filesystem::path> roots) {
    state_->icons = std::make_unique<IconCatalog>(std::move(roots));
    state_->nextLocalePoll = {};
    state_->nextStructure = {};
}

void Bridge::reloadIcons() {
    if (!state_->icons) return;
    state_->icons->reload();
    state_->rulesChanged = true;
    state_->nextStructure = {};
}

std::optional<Platform::WindowBox> Bridge::windowBox(const std::string& name) const {
    const auto id = state_->instances.child("Window", name);
    if (!id) return std::nullopt;
    const auto* window = static_cast<const Window*>(state_->nodes.registry.require(*id).object.ptr);
    if (!window || !window->placed) return std::nullopt;
    return Platform::WindowBox{window->position.x, window->position.y, window->size.x, window->size.y};
}

void Bridge::moveWindow(const std::string& name, double x, double y) {
    state_->recordWindow(name, json{{"position", {x, y}}});
}

std::string Bridge::activatePanel(const std::string& kind, const std::string& group, const std::string& window,
                                  bool newInstance) {
    return state_->activatePanel(kind, group, window, newInstance);
}

void Bridge::closePanel(const std::string& name, int64_t generation) { state_->closePanel(name, generation); }

bool Bridge::hasSelected() const { return state_->hasSelected(); }

std::string Bridge::selectedPath() const { return state_->selectedPath(); }

void Bridge::newWindow() { state_->newWindow(); }

void Bridge::windowCommand(const std::string& name, std::string_view command) { state_->windowCommand(name, command); }

namespace {
bool isSupportedScreenshotExt(const std::filesystem::path& path) {
    const auto u8 = path.extension().u8string();
    std::string ext(u8.begin(), u8.end());
    for (char& ch : ext) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".bmp" || ext == ".tga";
}
}

Bridge::ScreenshotResult Bridge::screenshot(const std::string& path, std::optional<std::string> target,
                                            std::optional<ScreenshotRect> rect, std::chrono::milliseconds timeout) {
    if (path.empty()) throw std::invalid_argument("Screenshot path cannot be empty");
    const std::filesystem::path outputPath(path);
    if (!isSupportedScreenshotExt(outputPath)) {
        const auto u8 = outputPath.extension().u8string();
        throw std::invalid_argument(
            std::format("Unsupported image extension '{}'; supported formats: .png, .jpg, .jpeg, .bmp, .tga",
                        std::string(u8.begin(), u8.end())));
    }
    if (rect && (!std::isfinite(rect->x) || !std::isfinite(rect->y) || !std::isfinite(rect->width) ||
                 !std::isfinite(rect->height) || rect->width <= 0.0 || rect->height <= 0.0))
        throw std::invalid_argument("Screenshot rect must have finite coordinates and positive width/height");
    if (state_->clients.empty()) throw std::runtime_error("No connected Wgui window");

    const auto u8Abs = std::filesystem::absolute(outputPath).lexically_normal().u8string();
    const std::string resolvedPath(u8Abs.begin(), u8Abs.end());
    const uint64_t targetClient = state_->clients.begin()->first;
    const uint64_t reqId = ++state_->nextScreenshot;

    json message{
        {"event", "screenshot"}, {"id", reqId}, {"path", resolvedPath}, {"target", target.value_or(std::string{})}};
    if (rect)
        message["rect"] = {{"x", rect->x}, {"y", rect->y}, {"width", rect->width}, {"height", rect->height}};
    else
        message["rect"] = nullptr;
    state_->send(targetClient, message);

    const auto deadline = Clock::now() + std::max(timeout, std::chrono::milliseconds(1));
    while (Clock::now() < deadline) {
        std::vector<Transport::Event> events;
        events.reserve(state_->deferredEvents.size());
        while (!state_->deferredEvents.empty()) {
            events.push_back(std::move(state_->deferredEvents.front()));
            state_->deferredEvents.pop_front();
        }
        for (auto& event : state_->transport.receive()) events.push_back(std::move(event));

        for (auto& event : events) {
            if (event.kind == Transport::Event::Kind::Text) {
                const json parsed = json::parse(event.text, nullptr, false);
                if (parsed.is_object() && parsed.value("op", "") == "screenshotResult" &&
                    parsed.value("id", uint64_t{0}) == reqId) {
                    state_->send(event.client,
                                 json{{"req", parsed.value("req", json())}, {"ok", true}, {"result", nullptr}});
                    if (parsed.value("ok", false)) {
                        return ScreenshotResult{
                            parsed.value("path", resolvedPath),
                            parsed.value("width", uint32_t{0}),
                            parsed.value("height", uint32_t{0}),
                        };
                    }
                    throw std::runtime_error(parsed.value("error", std::string("Screenshot failed")));
                }
            }
            const bool closedTarget = event.kind == Transport::Event::Kind::Closed && event.client == targetClient;
            state_->deferredEvents.push_back(std::move(event));
            if (closedTarget) throw std::runtime_error("Wgui window closed before screenshot completed");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    throw std::runtime_error("Timed out waiting for Wgui screenshot");
}

void Bridge::frame() {
    state_->router.tick();
    state_->input.beginFrame();
    state_->returnBuffers();
    state_->pushFrames();
    state_->pushDataStreams();
}

std::chrono::steady_clock::duration Bridge::period() const {
    double hz = 0;
    for (const auto& [name, stream] : state_->streams) hz = std::max(hz, stream.hz);
    for (const auto& [id, stream] : state_->dataStreams) hz = std::max(hz, stream.hz);
    return hz > 0 ? std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / hz))
                  : Clock::duration(IdlePeriod);
}

void Bridge::tick() {
    const auto start = Clock::now();
    if (!state_->clients.empty() && (state_->locales || state_->bars || state_->icons) &&
        start >= state_->nextLocalePoll) {
        state_->nextLocalePoll = start + LocalePollPeriod;
        bool reloaded = state_->locales && state_->locales->poll();
        if (state_->bars && state_->bars->poll()) reloaded = true;
        if (state_->icons && state_->icons->poll()) reloaded = true;
        if (reloaded) {
            state_->rulesChanged = true;
            state_->nextStructure = {};
        }
    }
    std::vector<Transport::Event> events;
    events.reserve(state_->deferredEvents.size());
    while (!state_->deferredEvents.empty()) {
        events.push_back(std::move(state_->deferredEvents.front()));
        state_->deferredEvents.pop_front();
    }
    for (auto& event : state_->transport.receive()) events.push_back(std::move(event));

    for (auto& event : events) {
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
            std::erase_if(state_->terminalStreams,
                          [&](const auto& entry) { return entry.second.client == event.client; });
            std::erase_if(state_->dataStreams, [&](const auto& entry) { return entry.second.client == event.client; });
            if (state_->clients.empty()) state_->input.releaseAll();
        } else if (const auto client = state_->clients.find(event.client); client != state_->clients.end()) {
            if (state_->snapshot.empty()) state_->publishStructure(start, snapPx);
            state_->handle(event.client, client->second, event.text);
        }
    }
    if (!state_->clients.empty()) {
        if (state_->router.revision() != state_->lastBindsRevision) {
            state_->lastBindsRevision = state_->router.revision();
            state_->nextStructure = {};
        }
        state_->publishStructure(start, snapPx);
        state_->publishValues(start);
        state_->pushTerminalStreams();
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
