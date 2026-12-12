#include "Bridge.hpp"
#include "BarCatalog.hpp"
#include "DataStream.hpp"
#include "FloatingView.hpp"
#include "FrameSource.hpp"
#include "HandleChannel.hpp"
#include "IconCatalog.hpp"
#include "Instances.hpp"
#include "Locale.hpp"
#include "PageInput.hpp"
#include "PanelView.hpp"
#include "Protocol.hpp"
#include "TerminalStream.hpp"
#include "TitleBarWidget.hpp"
#include "WorkspaceLayout.hpp"

#include <Lattice/kernel/TreeView.hpp>
#include <actions/ActionRouter.hpp>
#include <json/ValueJson.hpp>
#include <lattice-tools/Document.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <memory>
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

constexpr double MaxHz = 60;
constexpr double MaxDataHz = 120;
constexpr auto LocalePollPeriod = std::chrono::milliseconds(500);
constexpr auto PeakPeriod = std::chrono::seconds(1);

constexpr std::string_view SourceType = "FrameSourceAPI";
constexpr std::string_view TerminalType = "TerminalStreamAPI";
constexpr std::string_view DataStreamType = "DataStreamAPI";
constexpr int MaxUnshown = 2;
constexpr auto IdlePeriod = std::chrono::milliseconds(16);
} // namespace

struct Bridge::State {
    Lattice::NodeSystem& nodes;
    Instances instances;
    ActionRouter& router;
    PageInput& input;
    int64_t& snapPx;

    // Area of every frame channel ever opened: shared GPU buffers may return after a channel closes.
    std::unordered_map<uint32_t, std::pair<std::string, bool>> frameAreas;
    std::unordered_set<std::string> activeWindowFrames;
    uint64_t nextScreenshot = 0;

    json cachedPanelViews = json::array();
    Clock::time_point nextLocalePoll{};
    Clock::time_point peakStart = Clock::now();
    std::unique_ptr<LocaleCatalog> locales;
    std::unique_ptr<BarCatalog> bars;
    std::unique_ptr<IconCatalog> icons;

    std::optional<uint64_t> viewsRevision;
    uint64_t lastBindsRevision = 0;
    std::optional<NodeId> selectedNode;
    uint64_t selectedGeneration = 0;

    Protocol protocol;
    WorkspaceLayout layout;
    HandleChannel handles{protocol.token()};
    uint64_t parameterObserver;

    State(Lattice::NodeSystem& system, Lattice::NodeId root, ActionRouter& binds, PageInput& page, int64_t& snap)
        : nodes(system), instances(system, root), router(binds), input(page), snapPx(snap),
          protocol(system, root,
                   Protocol::Hooks{
                       .respectsLink = [this](Lattice::ExportId from,
                                              Lattice::ExportId to) { return layout.respectsLayout(from, to); },
                       .prepareSnapshot = [this] { cachedPanelViews = catalogViews(); },
                       .extendSnapshot = [this](json& next) { extendSnapshot(next); },
                       .decorateNode = [this](NodeId id, json& description) { layout.decorateNode(id, description); },
                       .trySet = [this](Lattice::ExportId id, const json& value,
                                        const json& request) { return layout.trySet(id, value, request); },
                       .customOp = [this](uint64_t, std::string_view op,
                                          const json& request) { return dispatchWgui(op, request); },
                       .onFirstClient = [this] { dropStaleSources(); },
                       .onClientClosed =
                           [this](uint64_t, bool lastClient) {
                               if (lastClient) input.releaseAll();
                           },
                   }),
          layout(
              system, instances, protocol, snap, [this] { return catalogViews(); }, [this] { return bars.get(); }),
          parameterObserver(nodes.exports.observeParameters([this](auto id, Lattice::ParamChange change) {
              protocol.notifyParamChanged(id);
              if (change == Lattice::ParamChange::Range || change == Lattice::ParamChange::Lock)
                  protocol.markRulesChanged();
              layout.onParamChanged(id, change);
          })) {
        registerChannels();
        router.registerInput(input);
    }

    ~State() {
        nodes.exports.unobserveParameters(parameterObserver);
        router.unregisterInput(input);
    }

    template<typename API>
    Lattice::BlueprintId findImplementation(const std::string& name, std::string_view noneMessage,
                                            std::string_view missingPrefix) const {
        const auto api = nodes.blueprints.find<API>();
        if (api != Lattice::InvalidBlueprintId)
            for (const auto implementation : nodes.blueprints.implementations(api))
                if (name.empty() || nodes.blueprints.get(implementation)->name == name) return implementation;
        throw Failure("NotFound",
                      name.empty() ? std::string(noneMessage) : std::format("{} '{}'", missingPrefix, name));
    }

    template<typename API>
    API* resolveSource(const std::optional<Instances>& owner, std::string_view typeName, const std::string& name,
                       Lattice::BlueprintId implementation = Lattice::InvalidBlueprintId, bool build = false) const {
        if (!owner) return nullptr;
        const auto api = nodes.blueprints.find<API>();
        if (build && implementation != Lattice::InvalidBlueprintId && !owner->has(typeName, name))
            owner->addImplementation(implementation, name);
        return static_cast<API*>(owner->object(typeName, name, api));
    }

    std::optional<Instances> frameOwner(const std::string& area, bool panel) const {
        return panel ? layout.findPanel(area) : std::optional{instances};
    }

    static std::string frameSourceName(const std::string& area, bool panel) { return panel ? "frames-" + area : area; }

    void registerChannels() {
        protocol.registerChannel("frame", [this](uint64_t clientId, uint32_t id, const json& request, json&) {
            struct FrameState {
                std::string area;
                bool panel = false;
                bool shareable = false;
                bool sharing = false;
                Lattice::BlueprintId implementation = Lattice::InvalidBlueprintId;
                uint32_t width = 0;
                uint32_t height = 0;
                bool sized = false;
                bool contain = false;
            };
            auto st = std::make_shared<FrameState>();
            st->implementation = findImplementation<FrameSourceAPI>(request.value("source", std::string{}),
                                                                    "No package draws frames", "No source of frames");
            st->area = request.at("area").get<std::string>();
            st->panel = request.value("panel", false);
            st->shareable = request.value("shared", false);
            st->width = request.at("width").get<uint32_t>();
            st->height = request.at("height").get<uint32_t>();
            frameAreas[id] = {st->area, st->panel};
            if (!st->panel) activeWindowFrames.insert(st->area);

            Protocol::Channel channel;
            channel.hz = std::clamp(request.value("hz", 60.0), 10.0, 500.0);
            channel.onFrame = true;
            channel.onSend = [this, st](const json& req, Protocol::Channel& self) {
                if (const auto x = req.find("x"); x != req.end()) {
                    if (auto* source = resolveSource<FrameSourceAPI>(frameOwner(st->area, st->panel), SourceType,
                                                                     frameSourceName(st->area, st->panel)))
                        source->pointer(x->get<float>(), req.at("y").get<float>());
                }
                if (req.contains("width")) {
                    const auto width = req.at("width").get<uint32_t>();
                    const auto height = req.at("height").get<uint32_t>();
                    const bool shareable = req.value("shared", st->shareable);
                    self.hz = std::clamp(req.value("hz", self.hz), 10.0, 500.0);
                    if (st->width != width || st->height != height || st->shareable != shareable) {
                        st->width = width;
                        st->height = height;
                        st->shareable = shareable;
                        st->sized = false;
                    }
                }
            };
            channel.poll = [this, clientId, id, st](Clock::time_point, int& unshown) -> bool {
                auto* source =
                    resolveSource<FrameSourceAPI>(frameOwner(st->area, st->panel), SourceType,
                                                  frameSourceName(st->area, st->panel), st->implementation, true);
                if (!source) return true;
                if (!st->sized) {
                    source->resize(st->width, st->height);
                    st->sharing = source->share(st->shareable && handles.connected());
                    st->sized = true;
                }
                const auto frame = source->tick(unshown < MaxUnshown);
                if ((frame.shared.handle >= 0 || !frame.pixels.empty()) && frame.contain != st->contain) {
                    st->contain = frame.contain;
                    protocol.send(clientId, json{{"event", "channelMeta"}, {"channel", id}, {"contain", st->contain}});
                }
                if (frame.shared.handle >= 0) {
                    if (handles.send(id, frame))
                        ++unshown;
                    else
                        source->released(frame.shared.buffer);
                    return true;
                }
                if (!frame.pixels.empty()) {
                    protocol.sendChannelBinary(clientId, id, frame.width, frame.height, 0u, frame.number,
                                               frame.pixels.data(), frame.pixels.size());
                    ++unshown;
                }
                return true;
            };
            channel.onClose = [this, st] {
                if (!st->panel) {
                    activeWindowFrames.erase(st->area);
                    instances.remove(SourceType, st->area);
                }
            };
            return std::optional{std::move(channel)};
        });

        protocol.registerChannel("terminal", [this](uint64_t clientId, uint32_t id, const json& request, json& reply) {
            struct TermState {
                std::string panel;
                Lattice::BlueprintId implementation = Lattice::InvalidBlueprintId;
                uint32_t cols = 80;
                uint32_t rows = 24;
                bool initialized = false;
                bool closedSent = false;
                uint64_t seq = 0;
            };
            auto st = std::make_shared<TermState>();
            st->panel = request.at("panel").get<std::string>();
            st->implementation = findImplementation<TerminalStreamAPI>(
                request.value("source", std::string{}), "No package provides terminal streams", "No terminal stream");
            st->cols = std::clamp<uint32_t>(request.value("cols", 80u), 1, 1024);
            st->rows = std::clamp<uint32_t>(request.value("rows", 24u), 1, 512);
            const std::string nodeName = "terminal-" + st->panel;
            if (auto* source = resolveSource<TerminalStreamAPI>(layout.findPanel(st->panel), TerminalType, nodeName,
                                                                st->implementation, true))
                source->resize(st->cols, st->rows);
            reply["supported"] = true;

            Protocol::Channel channel;
            channel.onFrame = false;
            channel.onBinary = [this, st, nodeName](std::string_view payload) {
                if (auto* source =
                        resolveSource<TerminalStreamAPI>(layout.findPanel(st->panel), TerminalType, nodeName))
                    source->write(payload);
            };
            channel.onSend = [this, st, nodeName](const json& req, Protocol::Channel&) {
                if (!req.contains("cols")) return;
                st->cols = std::clamp<uint32_t>(req.at("cols").get<uint32_t>(), 1, 1024);
                st->rows = std::clamp<uint32_t>(req.at("rows").get<uint32_t>(), 1, 512);
                if (auto* source =
                        resolveSource<TerminalStreamAPI>(layout.findPanel(st->panel), TerminalType, nodeName))
                    source->resize(st->cols, st->rows);
            };
            channel.poll = [this, clientId, id, st, nodeName](Clock::time_point, int&) -> bool {
                auto* source = resolveSource<TerminalStreamAPI>(layout.findPanel(st->panel), TerminalType, nodeName,
                                                                st->implementation, true);
                if (!source) return true;
                if (!st->initialized) {
                    source->resize(st->cols, st->rows);
                    (void)source->read();
                    const auto snap = source->snapshot();
                    if (!snap.empty())
                        protocol.sendChannelBinary(clientId, id, static_cast<uint32_t>(snap.size()), 1u, 2u, ++st->seq,
                                                   snap.data(), snap.size());
                    st->initialized = true;
                } else {
                    const auto chunk = source->read();
                    if (!chunk.empty())
                        protocol.sendChannelBinary(clientId, id, static_cast<uint32_t>(chunk.size()), 0u, 2u, ++st->seq,
                                                   chunk.data(), chunk.size());
                }
                const bool isClosed = source->closed();
                if (isClosed && !st->closedSent) {
                    st->closedSent = true;
                    protocol.send(clientId, json{{"event", "channelMeta"},
                                                 {"channel", id},
                                                 {"closed", true},
                                                 {"exitCode", source->exitCode()}});
                } else if (!isClosed && st->closedSent) {
                    st->closedSent = false;
                }
                return true;
            };
            return std::optional{std::move(channel)};
        });

        protocol.registerChannel("data", [this](uint64_t clientId, uint32_t id, const json& request, json& reply) {
            struct DataState {
                Clock::duration period{};
                Clock::time_point next{};
                uint64_t sequence = 0;
                uint64_t stamp = 0;
                std::vector<std::byte> buffer;
                std::string panel;
                std::string nodeName;
            };
            auto st = std::make_shared<DataState>();
            const double hz = std::clamp(request.value("hz", MaxHz), 1.0, MaxDataHz);
            st->period = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / hz));
            st->panel = request.at("panel").get<std::string>();
            const std::string src = request.value("source", std::string{});
            const auto implementation =
                findImplementation<DataStreamAPI>(src, "No package provides data streams", "No data stream");
            st->nodeName = src.empty() ? "data-" + st->panel : "data-" + st->panel + "-" + src;
            const std::string paramsJson = request.value("params", json::object()).dump();
            if (auto* source = resolveSource<DataStreamAPI>(layout.findPanel(st->panel), DataStreamType, st->nodeName,
                                                            implementation, true)) {
                source->configure(paramsJson);
            } else {
                reply = json{{"channel", 0}, {"supported", false}};
                return std::optional<Protocol::Channel>{};
            }
            reply["supported"] = true;

            Protocol::Channel channel;
            channel.hz = hz;
            channel.onFrame = true;
            channel.onSend = [this, st](const json& req, Protocol::Channel& self) {
                if (const auto hzIt = req.find("hz"); hzIt != req.end() && hzIt->is_number()) {
                    self.hz = std::clamp(hzIt->get<double>(), 1.0, MaxDataHz);
                    st->period =
                        std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / self.hz));
                }
                if (const auto paramsIt = req.find("params"); paramsIt != req.end() && paramsIt->is_object()) {
                    if (auto* source =
                            resolveSource<DataStreamAPI>(layout.findPanel(st->panel), DataStreamType, st->nodeName))
                        source->configure(paramsIt->dump());
                }
                st->stamp = 0;
                st->next = {};
            };
            channel.poll = [this, clientId, id, st](Clock::time_point now, int& unshown) -> bool {
                auto* source = resolveSource<DataStreamAPI>(layout.findPanel(st->panel), DataStreamType, st->nodeName);
                if (!source) return false;
                if (unshown < MaxUnshown && now >= st->next) {
                    st->next = now + st->period;
                    if (!source->poll(st->buffer, st->stamp)) return false;
                }
                if (!st->buffer.empty()) {
                    protocol.sendChannelBinary(clientId, id, static_cast<uint32_t>(st->buffer.size()), 0u, 1u,
                                               ++st->sequence, st->buffer.data(), st->buffer.size());
                    ++unshown;
                    st->buffer.clear();
                }
                return true;
            };
            return std::optional{std::move(channel)};
        });
    }

    bool hasSelected() const {
        if (!selectedNode) return false;
        const auto* node = nodes.registry.get(*selectedNode);
        return node && node->state == NodeState::Active &&
               nodes.registry.generation(*selectedNode) == selectedGeneration;
    }

    int64_t selectedNodeId() const { return hasSelected() ? static_cast<int64_t>(*selectedNode) : -1; }

    Lattice::ParamResult setSelected(int64_t id) {
        if (id < 0) {
            selectedNode.reset();
            selectedGeneration = 0;
        } else {
            const auto nodeId = static_cast<NodeId>(id);
            const auto* node = nodes.registry.get(nodeId);
            if (!node || node->state != NodeState::Active)
                return Lattice::reject(Lattice::ParamError::Invalid, "Unknown node");
            selectedNode = nodeId;
            selectedGeneration = nodes.registry.generation(nodeId);
        }
        for (const auto name : {"selected", "selected_path"})
            if (const auto exportId = nodes.exports.find(instances.id(), name); exportId != Lattice::InvalidExportId)
                protocol.notifyParamChanged(exportId);
        protocol.invalidateStructure();
        return {};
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

    std::optional<json> dispatchWgui(std::string_view op, const json& request) {
        if (op == "screenshotResult") return json(nullptr);
        if (op == "input") return applyInput(request);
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
        return std::nullopt;
    }

    // {"buttons": {"KeyW": true}, "move": [dx, dy, x, y], "wheel": 1}: what changed since the page's last frame.
    json applyInput(const json& request) {
        for (const auto& [name, down] : request.value("buttons", json::object()).items())
            input.button(name, down.get<bool>());
        if (const auto move = request.find("move"); move != request.end() && move->size() == 4)
            input.move({(*move)[0].get<float>(), (*move)[1].get<float>()},
                       {(*move)[2].get<float>(), (*move)[3].get<float>()});
        if (const auto wheel = request.find("wheel"); wheel != request.end() && wheel->is_number())
            input.wheel(wheel->get<double>());
        return nullptr;
    }

    void returnBuffers() {
        for (const auto& [streamId, buffer] : handles.poll()) {
            const auto area = frameAreas.find(streamId);
            if (area == frameAreas.end()) continue;
            if (auto* source =
                    resolveSource<FrameSourceAPI>(frameOwner(area->second.first, area->second.second), SourceType,
                                                  frameSourceName(area->second.first, area->second.second)))
                source->released(buffer);
        }
    }

    void dropStaleSources() {
        for (const auto& entry : instances.list(SourceType))
            if (const auto name = entry.at("name").get<std::string>(); !activeWindowFrames.contains(name))
                instances.remove(SourceType, name);
    }

    json routerBinds() const {
        json result = json::object();
        for (const auto& entry : router.bindings())
            if (!entry.verb.empty()) result[entry.verb] = entry.triggers;
        return result;
    }

    void extendSnapshot(json& next) {
        const auto linkDesc = [this](Lattice::ExportId exportId) { return protocol.describeLink(exportId); };
        auto groups = json::array();
        auto panels = layout.panelTree(groups, &cachedPanelViews);
        auto windows = layout.windowStates(cachedPanelViews);
        const Lattice::TreeView treeView{nodes};
        const ::ExportsView exportsView{nodes};
        next["panels"] = std::move(panels);
        next["panelViews"] = cachedPanelViews;
        next["floatingViews"] = catalogFloatingViews();
        next["panelBars"] = bars
                                ? bars->projectPanels(treeView, exportsView, instances.id(), cachedPanelViews, linkDesc)
                                : json::object();
        next["contextMenus"] =
            bars ? bars->projectContexts(treeView, exportsView, instances.id(), cachedPanelViews, linkDesc)
                 : json::object();
        next["windowBar"] =
            bars ? bars->project(treeView, exportsView, instances.id(), "window", "default", cachedPanelViews, linkDesc)
                 : json(nullptr);
        next["selected"] = hasSelected() ? json(*selectedNode) : json(nullptr);
        next["selectedPath"] = selectedPath();
        next["windows"] = std::move(windows);
        next["locale"] = locales ? locales->current() : std::string("en");
        next["localeRevision"] = locales ? locales->revision() : uint64_t{0};
        next["iconsRevision"] = icons ? icons->revision() : uint64_t{0};
        next["binds"] = routerBinds();
        next["bindsRevision"] = router.revision();
        next["layout"] = layout.layout();
        next["snapPx"] = snapPx;
        next["groups"] = std::move(groups);
        next["layoutEdits"] = layout.layoutEdits();
        next["layoutStructureEdit"] = layout.layoutStructureEdit();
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

    json catalogFloatingViews() const {
        const auto catalog = instances.under("PanelCatalog", "catalog");
        return catalog ? catalog->list("FloatingView") : json::array();
    }
};

Bridge::Bridge(Lattice::NodeSystem& nodes, Lattice::NodeId root, ActionRouter& router, PageInput& input)
    : state_(std::make_unique<State>(nodes, root, router, input, snapPx)) {}

Bridge::~Bridge() = default;

Lattice::ParamResult Bridge::setSnapPx(int64_t value) {
    if (value < 0) return Lattice::reject(Lattice::ParamError::Range, "Snap distance must be nonnegative");
    snapPx = value;
    state_->protocol.invalidateStructure();
    return {};
}

std::string Bridge::url() const { return state_->protocol.url(); }

const std::string& Bridge::token() const noexcept { return state_->protocol.token(); }

const std::string& Bridge::handles() const noexcept { return state_->handles.address(); }

Lattice::ParamResult Bridge::loadLayout(Lattice::DocumentIO& io, const std::filesystem::path& file) {
    return state_->layout.loadLayout(io, file);
}

Lattice::Document Bridge::captureLayout() const { return state_->layout.captureLayout(); }

int64_t Bridge::layoutChanges() const noexcept { return state_->layout.layoutChanges(); }

void Bridge::useLocales(Lattice::DocumentIO& io, std::string fallback) {
    state_->locales = std::make_unique<LocaleCatalog>(io, std::move(fallback));
    state_->nextLocalePoll = {};
    state_->protocol.invalidateStructure();
}

std::string Bridge::locale() const { return state_->locales ? state_->locales->current() : std::string("en"); }

Lattice::ParamResult Bridge::setLocale(std::string_view code) {
    if (!state_->locales) return Lattice::reject(Lattice::ParamError::Invalid, "Locales are not configured");
    if (auto result = state_->locales->select(code); !result) return result;
    state_->protocol.invalidateStructure();
    return {};
}

std::vector<std::string> Bridge::localeChoices() const {
    return state_->locales ? state_->locales->choices() : std::vector<std::string>{"en"};
}

void Bridge::reloadLocales() {
    if (!state_->locales) return;
    state_->locales->reload();
    state_->protocol.markRulesChanged();
    state_->protocol.invalidateStructure();
}

void Bridge::useBars(Lattice::DocumentIO& io, std::vector<std::filesystem::path> roots) {
    state_->bars = std::make_unique<BarCatalog>(io, std::move(roots));
    state_->nextLocalePoll = {};
    state_->protocol.invalidateStructure();
}

void Bridge::reloadBars() {
    if (!state_->bars) return;
    state_->bars->reload();
    state_->protocol.markRulesChanged();
    state_->protocol.invalidateStructure();
}

void Bridge::useIcons(std::vector<std::filesystem::path> roots) {
    state_->icons = std::make_unique<IconCatalog>(std::move(roots));
    state_->nextLocalePoll = {};
    state_->protocol.invalidateStructure();
}

void Bridge::reloadIcons() {
    if (!state_->icons) return;
    state_->icons->reload();
    state_->protocol.markRulesChanged();
    state_->protocol.invalidateStructure();
}

std::optional<Platform::WindowBox> Bridge::windowBox(const std::string& name) const {
    return state_->layout.windowBox(name);
}

void Bridge::moveWindow(const std::string& name, double x, double y) {
    state_->layout.recordWindow(name, json{{"position", {x, y}}});
}

void Bridge::reportWindowState(const std::string& name, const Lattice::Value& state, std::optional<int64_t> revision,
                               const std::optional<Lattice::Value>& groupMinimum) {
    std::optional<uint64_t> rev;
    if (revision && *revision >= 0) rev = static_cast<uint64_t>(*revision);
    std::optional<std::array<double, 2>> minimum;
    if (groupMinimum) {
        const auto parsed = Json::toJson(*groupMinimum);
        if (parsed.is_array() && parsed.size() == 2 && parsed[0].is_number() && parsed[1].is_number())
            minimum = std::array<double, 2>{parsed[0].get<double>(), parsed[1].get<double>()};
    }
    state_->layout.reportWindowState(name, Json::toJson(state), rev, minimum);
}

void Bridge::addPanel(const std::string& name, const std::string& kind, const std::string& group,
                      const std::string& window) {
    state_->layout.addPanel(name, kind, group, window);
}

void Bridge::removePanel(const std::string& name) { state_->layout.removePanel(name); }

void Bridge::arrange(const Lattice::Value& spec) { state_->layout.arrange(Json::toJson(spec)); }

Lattice::Value Bridge::foldBoundary(const Lattice::Value& spec) {
    return Json::valueFromJson(state_->layout.foldGesture(Json::toJson(spec))).value_or(Lattice::Value{});
}

bool Bridge::toggleFold(const std::string& group, const std::string& side, int64_t layoutEdits,
                        int64_t layoutRevision) {
    return state_->layout.toggleFold(group, side, static_cast<uint64_t>(std::max<int64_t>(0, layoutEdits)),
                                     static_cast<uint64_t>(std::max<int64_t>(0, layoutRevision)));
}

bool Bridge::snapBoundary(int64_t id, int64_t source, double value, const std::string& gesture) {
    return state_->layout.snapBoundary(static_cast<Lattice::ExportId>(id), static_cast<Lattice::ExportId>(source),
                                       value, gesture);
}

void Bridge::removeWindow(const std::string& name) { state_->layout.removeWindow(name); }

std::string Bridge::activatePanel(const std::string& kind, const std::string& group, const std::string& window,
                                  bool newInstance) {
    return state_->layout.activatePanel(kind, group, window, newInstance);
}

void Bridge::closePanel(const std::string& name, int64_t generation) { state_->layout.closePanel(name, generation); }

int64_t Bridge::selectedNode() const { return state_->selectedNodeId(); }

Lattice::ParamResult Bridge::setSelected(int64_t id) { return state_->setSelected(id); }

bool Bridge::hasSelected() const { return state_->hasSelected(); }

std::string Bridge::selectedPath() const { return state_->selectedPath(); }

void Bridge::newWindow() { state_->layout.newWindow(); }

void Bridge::windowCommand(const std::string& name, std::string_view command) {
    state_->layout.windowCommand(name, command);
}

namespace {
bool isSupportedScreenshotExt(const std::filesystem::path& path) {
    const auto u8 = path.extension().u8string();
    std::string ext(u8.begin(), u8.end());
    for (char& ch : ext) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".bmp" || ext == ".tga";
}
} // namespace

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
    const auto targetClient = state_->protocol.firstClient();
    if (!targetClient) throw std::runtime_error("No connected Wgui window");

    const auto u8Abs = std::filesystem::absolute(outputPath).lexically_normal().u8string();
    const std::string resolvedPath(u8Abs.begin(), u8Abs.end());
    const uint64_t reqId = ++state_->nextScreenshot;

    json message{
        {"event", "screenshot"}, {"id", reqId}, {"path", resolvedPath}, {"target", target.value_or(std::string{})}};
    if (rect)
        message["rect"] = {{"x", rect->x}, {"y", rect->y}, {"width", rect->width}, {"height", rect->height}};
    else
        message["rect"] = nullptr;
    state_->protocol.send(*targetClient, message);

    const auto reply = state_->protocol.waitForText(
        *targetClient,
        [reqId](const json& parsed) {
            return parsed.value("op", "") == "screenshotResult" && parsed.value("id", uint64_t{0}) == reqId;
        },
        timeout);
    if (!reply) throw std::runtime_error("Timed out waiting for Wgui screenshot");
    if (reply->value("ok", false)) {
        return ScreenshotResult{
            reply->value("path", resolvedPath),
            reply->value("width", uint32_t{0}),
            reply->value("height", uint32_t{0}),
        };
    }
    throw std::runtime_error(reply->value("error", std::string("Screenshot failed")));
}

void Bridge::frame() {
    state_->router.tick();
    state_->input.beginFrame();
    state_->returnBuffers();
    state_->protocol.pushChannels(Clock::now(), true);
}

std::chrono::steady_clock::duration Bridge::period() const {
    const double hz = state_->protocol.maxChannelHz();
    return hz > 0 ? std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / hz))
                  : Clock::duration(IdlePeriod);
}

void Bridge::tick() {
    const auto start = Clock::now();
    if (state_->protocol.hasClients() && (state_->locales || state_->bars || state_->icons) &&
        start >= state_->nextLocalePoll) {
        state_->nextLocalePoll = start + LocalePollPeriod;
        bool reloaded = state_->locales && state_->locales->poll();
        if (state_->bars && state_->bars->poll()) reloaded = true;
        if (state_->icons && state_->icons->poll()) reloaded = true;
        if (reloaded) {
            state_->protocol.markRulesChanged();
            state_->protocol.invalidateStructure();
        }
    }
    if (state_->protocol.hasClients() && state_->router.revision() != state_->lastBindsRevision) {
        state_->lastBindsRevision = state_->router.revision();
        state_->protocol.invalidateStructure();
    }
    state_->protocol.tick(start);

    tickMs = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    if (start - state_->peakStart >= PeakPeriod) {
        state_->peakStart = start;
        peakMs = tickMs;
    } else {
        peakMs = std::max(peakMs, tickMs);
    }
}

} // namespace Wgui
