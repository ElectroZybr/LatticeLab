#include "Bridge.hpp"
#include "Inspector.hpp"
#include "LayoutStore.hpp"
#include "Transport.hpp"

#include <stdio/Json.hpp>

#include <algorithm>
#include <chrono>
#include <format>
#include <optional>
#include <random>
#include <unordered_map>

namespace Wgui {
namespace {
using nlohmann::json;
using Clock = std::chrono::steady_clock;

constexpr int ProtocolVersion = 1;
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
};

struct Client { std::unordered_map<Lattice::ExportId, Watch> watches; };
}

struct Bridge::State {
    std::string token = randomToken();
    Transport transport{token};
    Inspector inspector;
    std::unordered_map<uint64_t, Client> clients;
    uint64_t revision = 0;
    std::string structure;
    json snapshot = json::object();
    json composition = json::object();
    std::optional<LayoutStore> layouts;
    Clock::time_point nextStructure{};
    Clock::time_point peakStart = Clock::now();

    explicit State(Inspector view) : inspector(std::move(view)) {}

    void send(uint64_t client, const json& message) {
        transport.send(client, message.dump(-1, ' ', false, json::error_handler_t::replace));
    }

    json dispatch(Client& client, const json& request) {
        const std::string op = request.value("op", "");
        if (op == "hello") {
            if (request.value("protocol", 0) != ProtocolVersion)
                throw Failure(
                    json{{"code", "Protocol"}, {"message", std::format("Server speaks protocol {}", ProtocolVersion)}});
            return json{{"protocol", ProtocolVersion},
                        {"snapshot", snapshot},
                        {"composition", composition},
                        {"layout", savedLayout()}};
        }
        if (op == "tree") return snapshot;
        if (op == "saveLayout") return saveLayout(request.at("layout"));
        if (op == "clearLayout") {
            if (layouts) layouts->clear();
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

    // A file that cannot be read is the same as none: the client falls back to the composition.
    json savedLayout() const {
        if (!layouts) return nullptr;
        try {
            const auto layout = layouts->load();
            return layout ? StdIo::toJson(Lattice::Value(*layout)) : json();
        } catch (const std::exception&) { return nullptr; }
    }

    json saveLayout(const json& layout) {
        const auto value = StdIo::valueFromJson(layout);
        if (!layouts || !value || !value->is<Lattice::Object>())
            throw Failure(json{{"code", "Invalid"}, {"message", "The layout cannot be stored"}});
        layouts->save(value->get<Lattice::Object>());
        return nullptr;
    }

    json watch(Client& client, const json& request) {
        const double hz = std::clamp(request.value("hz", DefaultHz), 0.1, MaxHz);
        const auto period = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / hz));
        for (const auto exportId : request.at("ids"))
            client.watches[exportId.get<Lattice::ExportId>()] = Watch{period, Clock::now(), {}};
        return nullptr;
    }

    void handle(uint64_t id, Client& client, const std::string& text) {
        const json request = json::parse(text, nullptr, false);
        json reply{{"req", request.is_object() ? request.value("req", json()) : json()}};
        try {
            if (!request.is_object()) throw Failure(json{{"code", "Protocol"}, {"message", "Expected a JSON object"}});
            reply["result"] = dispatch(client, request);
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
        json next{{"nodes", inspector.tree()}, {"pending", inspector.pending()}};
        std::string text = next.dump(-1, ' ', false, json::error_handler_t::replace);
        if (text == structure) return;
        structure = std::move(text);
        snapshot = std::move(next);
        snapshot["revision"] = ++revision;
        for (const auto& [id, client] : clients) send(id, json{{"event", "tree"}, {"snapshot", snapshot}});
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
            for (auto& [exportId, watch] : client.watches) {
                if (now < watch.next) continue;
                watch.next = now + watch.period;
                const json value = readValue(exportId, cache);
                std::string text = value.dump(-1, ' ', false, json::error_handler_t::replace);
                if (text == watch.last) continue;
                watch.last = std::move(text);
                changed[std::to_string(exportId)] = value;
            }
            if (!changed.empty()) send(id, json{{"event", "values"}, {"values", std::move(changed)}});
        }
    }
};

Bridge::Bridge(ExportsView exports, Lattice::TreeView tree, Lattice::StatusView statuses, Lattice::NodeId root)
    : state_(std::make_unique<State>(Inspector(exports, tree, statuses, root))) {}

Bridge::~Bridge() = default;

std::string Bridge::url() const { return std::format("ws://127.0.0.1:{}", state_->transport.port()); }

const std::string& Bridge::token() const noexcept { return state_->token; }

void Bridge::setComposition(const Lattice::Object& composition) {
    state_->composition = StdIo::toJson(Lattice::Value(composition));
}

void Bridge::setLayoutStore(LayoutStore store) { state_->layouts.emplace(std::move(store)); }

void Bridge::tick() {
    const auto start = Clock::now();
    for (auto& event : state_->transport.receive()) {
        if (event.kind == Transport::Event::Kind::Connected) {
            state_->clients.try_emplace(event.client);
            state_->nextStructure = {};
        } else if (event.kind == Transport::Event::Kind::Closed) {
            state_->clients.erase(event.client);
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
