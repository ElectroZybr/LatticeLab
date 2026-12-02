#include "Bridge.hpp"
#include "FrameSource.hpp"
#include "HandleChannel.hpp"
#include "Inspector.hpp"
#include "Instances.hpp"
#include "Panel.hpp"
#include "PageInput.hpp"
#include "PanelSet.hpp"
#include "Transport.hpp"

#include <actions/ActionRouter.hpp>
#include <stdio/FileVariants.hpp>
#include <stdio/Json.hpp>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <format>
#include <random>
#include <unordered_map>
#include <utility>

namespace Wgui {
namespace {
using nlohmann::json;
using Clock = std::chrono::steady_clock;

constexpr int ProtocolVersion = 2;
constexpr double DefaultHz = 5;
constexpr double MaxHz = 60;
constexpr auto StructurePeriod = std::chrono::milliseconds(250);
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
};

struct Client { std::unordered_map<Lattice::ExportId, Watch> watches; };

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
    json composition = json::object();
    Clock::time_point nextStructure{};
    Clock::time_point peakStart = Clock::now();

    Lattice::NodeSystem& nodes;
    ActionRouter& router;
    PageInput& input;
    bool panelSetsAdded = false;
    bool rulesChanged = false;
    uint64_t parameterObserver;

    State(Lattice::NodeSystem& system, Inspector view, Instances children, ActionRouter& binds, PageInput& page)
        : inspector(std::move(view)), instances(std::move(children)), nodes(system), router(binds), input(page),
          parameterObserver(nodes.exports.observeParameters([this](auto, Lattice::ParamChange change) {
              if (change == Lattice::ParamChange::Range) rulesChanged = true;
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

    json dispatch(uint64_t id, Client& client, const json& request) {
        const std::string op = request.value("op", "");
        if (op == "hello") {
            if (request.value("protocol", 0) != ProtocolVersion)
                throw Failure(
                    json{{"code", "Protocol"}, {"message", std::format("Server speaks protocol {}", ProtocolVersion)}});
            return json{{"protocol", ProtocolVersion}, {"snapshot", snapshot}, {"composition", composition}};
        }
        if (op == "tree") return snapshot;
        if (op == "addPanel") {
            const auto name = request.at("name").get<std::string>();
            instances.add("Panel", name);
            instances.set("Panel", name, json{{"kind", request.at("kind")}});
            return nullptr;
        }
        if (op == "removePanel") {
            instances.remove("Panel", request.at("name").get<std::string>());
            return nullptr;
        }
        if (op == "setWindow") {
            const auto name = request.at("name").get<std::string>();
            if (!instances.has("Window", name)) instances.add("Window", name);
            instances.set("Window", name, request.at("state"));
            return nullptr;
        }
        if (op == "removeWindow") {
            instances.remove("Window", request.at("name").get<std::string>());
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
        if (op == "node") return inspector.node(request.at("id").get<Lattice::NodeId>());
        if (op == "watch") return watch(client, request);
        if (op == "unwatch") {
            for (const auto exportId : request.at("ids")) client.watches.erase(exportId.get<Lattice::ExportId>());
            return nullptr;
        }
        if (op == "set") {
            inspector.set(request.at("id").get<Lattice::ExportId>(), request.at("value"));
            return nullptr;
        }
        if (op == "reset") {
            inspector.reset(request.at("id").get<Lattice::ExportId>());
            return nullptr;
        }
        if (op == "invoke")
            return inspector.invoke(request.at("id").get<Lattice::ExportId>(), request.value("args", json::array()));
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
        return stream.panel ? instances.under("Panel", area) : std::optional{instances};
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
        for (const auto exportId : request.at("ids"))
            client.watches[exportId.get<Lattice::ExportId>()] = Watch{period, Clock::now(), {}, "null"};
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

    void publishStructure(Clock::time_point now) {
        if (now < nextStructure) return;
        nextStructure = now + StructurePeriod;
        auto tree = inspector.tree();
        auto stylesheet = styleFile(tree);
        json next{
            {"nodes", std::move(tree)}, {"pending", inspector.pending()},      {"panels", instances.list("Panel")},
            {"panelSets", panelSets()}, {"windows", instances.list("Window")}, {"styleFile", std::move(stylesheet)}};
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
        const auto api = nodes.blueprints.find<PanelSet>();
        if (!panelSetsAdded) instances.addEach("PanelSet", api);
        panelSetsAdded = true;
        return instances.hasEach("PanelSet", api) ? instances.list("PanelSet") : json(nullptr);
    }

    json readLink(Lattice::ExportId id) {
        try {
            return inspector.link(id);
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
        std::unordered_map<Lattice::ExportId, json> cache;
        for (auto& [id, client] : clients) {
            json changed = json::object();
            json links = json::object();
            for (auto& [exportId, watch] : client.watches) {
                if (now < watch.next) continue;
                watch.next = now + watch.period;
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
            }
            if (changed.empty() && links.empty()) continue;
            json event{{"event", "values"}, {"values", std::move(changed)}};
            if (!links.empty()) event["links"] = std::move(links);
            send(id, std::move(event));
        }
    }
};

Bridge::Bridge(Lattice::NodeSystem& nodes, Lattice::NodeId root, ActionRouter& router, PageInput& input)
    : state_(std::make_unique<State>(
          nodes, Inspector(ExportsView(nodes), Lattice::TreeView(nodes), Lattice::StatusView(nodes), root),
          Instances(nodes, root), router, input)) {}

Bridge::~Bridge() = default;

std::string Bridge::url() const { return std::format("ws://127.0.0.1:{}", state_->transport.port()); }

const std::string& Bridge::token() const noexcept { return state_->token; }

const std::string& Bridge::handles() const noexcept { return state_->handles.address(); }

void Bridge::setComposition(const Lattice::Object& composition) {
    state_->composition = StdIo::toJson(Lattice::Value(composition));
}

std::optional<Platform::WindowBox> Bridge::windowBox(const std::string& name) const {
    for (const auto& window : state_->instances.list("Window")) {
        if (window.at("name") != name || window.value("x", Window::Unplaced) == Window::Unplaced) continue;
        return Platform::WindowBox{window.at("x"), window.at("y"), window.at("width"), window.at("height")};
    }
    return std::nullopt;
}

void Bridge::moveWindow(const std::string& name, double x, double y) {
    if (!state_->instances.has("Window", name)) state_->instances.add("Window", name);
    state_->instances.set("Window", name, json{{"x", x}, {"y", y}});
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
            if (state_->snapshot.empty()) state_->publishStructure(start);
            state_->handle(event.client, client->second, event.text);
        }
    }
    if (!state_->clients.empty()) {
        state_->publishStructure(start);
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
