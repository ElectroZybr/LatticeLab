#include "Protocol.hpp"

#include <Lattice/kernel/TreeView.hpp>
#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <json/ValueJson.hpp>
#include <lattice-messages/Messages.hpp>
#include <lattice-tools/TableAPI.hpp>
#include <memory>
#include <random>
#include <ranges>
#include <stdexcept>
#include <thread>
#include <vector>

namespace Wgui {
namespace {
using Lattice::NodeState;
using nlohmann::json;

constexpr double DefaultHz = 5.0;
constexpr double MaxHz = 60.0;
constexpr double MaxDataHz = 120.0;
constexpr auto StructurePeriod = std::chrono::milliseconds(1000);
constexpr int MaxUnshown = 2;
constexpr size_t BinaryHeaderSize = 24;

std::string randomToken() {
    std::random_device device;
    std::string token;
    for (int i = 0; i < 8; ++i) token += std::format("{:08x}", static_cast<uint32_t>(device()));
    return token;
}

json failureToJson(const Failure& failure) {
    json result{{"code", failure.code}, {"message", failure.message}};
    if (failure.hasRejectionDetails) {
        result["begin"] = failure.begin;
        result["end"] = failure.end;
        result["expected"] = failure.expected;
    }
    return result;
}
} // namespace

Protocol::Protocol(Runtime rt, Lattice::NodeId root, Hooks hooks)
    : rt_(std::move(rt)), hooks_(std::move(hooks)), token_(randomToken()), transport_(token_),
      inspector_(rt_.exports, rt_.tree, rt_.statuses, root), snapshot_(json::object()),
      buildObserver_(rt_.tree.observeBuilds([this] { invalidateStructure(); })),
      statusObserver_(
          rt_.statuses.observe([this](Lattice::NodeId, const Lattice::Status::Snapshot&) { invalidateStructure(); })) {}

Protocol::~Protocol() {
    if (statusObserver_ != 0) rt_.statuses.unobserve(statusObserver_);
    if (buildObserver_ != 0) rt_.tree.unobserveBuilds(buildObserver_);
}

json Protocol::currentSnapshot() const {
    json copy = snapshot_;
    if (hooks_.decorateSnapshot) hooks_.decorateSnapshot(copy);
    return copy;
}

std::string Protocol::url() const { return std::format("ws://127.0.0.1:{}", transport_.port()); }

std::optional<uint64_t> Protocol::firstClient() const noexcept {
    if (clients_.empty()) return std::nullopt;
    return clients_.begin()->first;
}

void Protocol::registerChannel(std::string kind, ChannelFactory factory) {
    channelFactories_.insert_or_assign(std::move(kind), std::move(factory));
}

void Protocol::send(uint64_t client, const json& message) {
    transport_.send(client, message.dump(-1, ' ', false, json::error_handler_t::replace));
}

void Protocol::broadcast(const json& message) {
    for (const auto& [id, client] : clients_) send(id, message);
}

void Protocol::sendBinary(uint64_t client, std::string bytes) { transport_.sendBinary(client, std::move(bytes)); }

void Protocol::sendChannelBinary(uint64_t client, uint32_t id, uint32_t a, uint32_t b, uint32_t kind, uint64_t seq,
                                 const void* data, size_t size) {
    std::string message(BinaryHeaderSize + size, '\0');
    const uint32_t header[4]{id, a, b, kind};
    std::memcpy(message.data(), header, sizeof(header));
    std::memcpy(message.data() + sizeof(header), &seq, sizeof(seq));
    if (size > 0 && data) std::memcpy(message.data() + BinaryHeaderSize, data, size);
    transport_.sendBinary(client, std::move(message));
}

void Protocol::notifyParamChanged(Lattice::ExportId id) {
    if (!clients_.empty()) changedParams_.insert(id);
}

std::string Protocol::gestureKey(const json& request) {
    if (const auto key = request.find("gesture"); key != request.end() && key->is_string())
        return key->get<std::string>();
    return {};
}

bool Protocol::isActiveParameter(Lattice::ExportId id) const {
    const auto owner = rt_.exports.owner(id);
    return owner != Lattice::InvalidNodeId && rt_.tree.contains(owner) &&
           rt_.tree.info(owner).state == NodeState::Active && rt_.exports.kind(id) == Lattice::ExportKind::Param;
}

std::string Protocol::exportPath(Lattice::ExportId id) const {
    const auto owner = rt_.exports.owner(id);
    const auto name = rt_.exports.name(id);
    return rt_.tree.path(owner).substr(rt_.tree.path(rt_.tree.root(owner)).size()) + '/' + std::string(name);
}

template<typename Visit>
void Protocol::forEachReference(Visit visit) const {
    for (Lattice::ExportId id = 0; id < rt_.exports.size(); ++id) {
        const auto* link = rt_.exports.link(id);
        if (!link || !isActiveParameter(id)) continue;
        auto target = link->target;
        while (isActiveParameter(target)) {
            const auto* next = rt_.exports.link(target);
            if (!next) {
                visit(target, id);
                break;
            }
            target = next->target;
        }
    }
}

bool Protocol::isReferenceSource(Lattice::ExportId source) const {
    return rt_.exports.hasIncomingLinks(source) && !rt_.exports.link(source) && isActiveParameter(source);
}

size_t Protocol::referenceCount(Lattice::ExportId source, std::optional<ReferenceCounts>& counts) const {
    if (!isReferenceSource(source)) return 0;
    if (!counts) {
        counts.emplace();
        forEachReference([&](auto target, auto) { ++(*counts)[target]; });
    }
    const auto found = counts->find(source);
    return found == counts->end() ? 0 : found->second;
}

Protocol::ParamLink Protocol::traceParamLink(Lattice::ExportId id) const {
    if (!isActiveParameter(id)) return {id, LinkState::Ready};
    bool stale = false;
    Lattice::Value value = rt_.exports.value(id).value_or(Lattice::Value{});
    while (const auto* link = rt_.exports.link(id)) {
        if (!isActiveParameter(link->target)) return {Lattice::InvalidExportId, LinkState::Broken, link->name};
        if (hooks_.respectsLink && !hooks_.respectsLink(id, link->target))
            return {Lattice::InvalidExportId, LinkState::Incompatible, link->name};
        Lattice::Value target = rt_.exports.value(link->target).value_or(Lattice::Value{});
        const auto expected = Lattice::ExportsView::coerceLinkValue(target, link->component, value);
        stale |= !expected || Json::toJson(*expected) != Json::toJson(value);
        value = std::move(target);
        id = link->target;
    }
    return {id, stale ? LinkState::Stale : LinkState::Ready};
}

std::optional<json> Protocol::linkChoices(Lattice::ExportId id, Lattice::ExportId source) const {
    std::optional<json> choices;
    const auto constrain = [&](Lattice::ExportId parameter) {
        auto declared = rt_.exports.rules(parameter).choices;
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
    for (; id != source; id = rt_.exports.link(id)->target) constrain(id);
    return choices;
}

json Protocol::describeLink(Lattice::ExportId id) const {
    const auto lnk = inspector_.link(id);
    if (!lnk) return nullptr;
    auto description = Json::toJson(*lnk);
    if (!isActiveParameter(id)) return description;
    const auto [source, state, lostPath] = traceParamLink(id);
    constexpr std::array states{"ready", "broken", "stale", "incompatible"};
    auto& through = description["through"];
    through["state"] = states[static_cast<size_t>(state)];
    if (source == Lattice::InvalidExportId) {
        through["path"] = lostPath;
    } else {
        through["source"] = source;
        through["node"] = rt_.exports.owner(source);
        through["path"] = exportPath(source);
        if (auto choices = linkChoices(id, source)) through["choices"] = std::move(*choices);
    }
    return description;
}

json Protocol::describeReferences(Lattice::ExportId source) const {
    json result = json::array();
    if (!isReferenceSource(source)) return result;
    forEachReference([&](auto target, auto id) {
        if (target != source) return;
        result.push_back({{"id", id},
                          {"node", rt_.exports.owner(id)},
                          {"name", std::string(rt_.exports.name(id))},
                          {"path", exportPath(id)}});
    });
    return result;
}

std::optional<Protocol::Channel> Protocol::openTableChannel(uint64_t clientId, uint32_t id, const json& request,
                                                            json& reply) {
    const auto tableId = request.at("table").get<Lattice::ExportId>();
    const auto ownerId = rt_.exports.owner(tableId);
    if (ownerId == Lattice::InvalidNodeId || !rt_.tree.contains(ownerId) ||
        rt_.tree.info(ownerId).state != NodeState::Active)
        throw Failure("NotFound", std::format("No table #{}", tableId));
    if (rt_.exports.kind(tableId) != Lattice::ExportKind::Table) {
        reply = json{{"channel", 0}, {"supported", false}};
        return std::nullopt;
    }

    struct TableState {
        Clock::duration period{};
        Clock::time_point next{};
        uint64_t sequence = 0;
        uint64_t stamp = 0;
        std::vector<std::byte> buffer;
        Lattice::ExportId table = Lattice::InvalidExportId;
        Lattice::NodeId owner = Lattice::InvalidNodeId;
        uint64_t generation = 0;
        size_t first = 0;
        size_t count = 32;
        size_t firstCol = 0;
        size_t colCount = std::numeric_limits<size_t>::max();
    };

    auto st = std::make_shared<TableState>();
    const double hz = std::clamp(request.value("hz", MaxHz), 1.0, MaxDataHz);
    st->period = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / hz));
    const auto params = request.value("params", json::object());
    st->table = tableId;
    st->owner = ownerId;
    st->generation = rt_.tree.generation(ownerId);
    st->first = static_cast<size_t>(std::max<int64_t>(0, params.value("first", int64_t{0})));
    st->count = static_cast<size_t>(std::max<int64_t>(0, params.value("count", int64_t{32})));
    st->firstCol = static_cast<size_t>(std::max<int64_t>(0, params.value("firstCol", int64_t{0})));
    if (params.contains("colCount") && params.at("colCount").is_number_integer())
        st->colCount = static_cast<size_t>(std::max<int64_t>(0, params.at("colCount").get<int64_t>()));

    std::vector<std::byte> probe;
    uint64_t probeStamp = 0;
    const Lattice::TableWindow probeWin{.firstRow = st->first,
                                        .rowCount = std::min<size_t>(st->count, 1u),
                                        .firstCol = st->firstCol,
                                        .colCount = st->colCount};
    if (!rt_.exports.readTableBinary(tableId, probeWin, probe, probeStamp)) {
        reply = json{{"channel", 0}, {"supported", false}};
        return std::nullopt;
    }

    reply = json{{"channel", id}, {"supported", true}};
    Channel channel;
    channel.hz = hz;
    channel.onFrame = true;
    channel.onSend = [st](const json& req, Channel& self) {
        if (const auto hzIt = req.find("hz"); hzIt != req.end() && hzIt->is_number()) {
            self.hz = std::clamp(hzIt->get<double>(), 1.0, MaxDataHz);
            st->period = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / self.hz));
        }
        if (const auto paramsIt = req.find("params"); paramsIt != req.end() && paramsIt->is_object()) {
            if (const auto f = paramsIt->find("first"); f != paramsIt->end() && f->is_number_integer())
                st->first = static_cast<size_t>(std::max<int64_t>(0, f->get<int64_t>()));
            if (const auto c = paramsIt->find("count"); c != paramsIt->end() && c->is_number_integer())
                st->count = static_cast<size_t>(std::max<int64_t>(0, c->get<int64_t>()));
            if (const auto fc = paramsIt->find("firstCol"); fc != paramsIt->end() && fc->is_number_integer())
                st->firstCol = static_cast<size_t>(std::max<int64_t>(0, fc->get<int64_t>()));
            if (const auto cc = paramsIt->find("colCount"); cc != paramsIt->end() && cc->is_number_integer())
                st->colCount = static_cast<size_t>(std::max<int64_t>(0, cc->get<int64_t>()));
        }
        st->stamp = 0;
        st->next = {};
    };
    channel.poll = [this, clientId, id, st](Clock::time_point now, int& unshown) -> bool {
        if (!rt_.control.isAlive(st->owner, st->generation) || rt_.exports.owner(st->table) != st->owner ||
            rt_.exports.kind(st->table) != Lattice::ExportKind::Table)
            return false;
        if (unshown < MaxUnshown && now >= st->next) {
            st->next = now + st->period;
            const Lattice::TableWindow win{
                .firstRow = st->first, .rowCount = st->count, .firstCol = st->firstCol, .colCount = st->colCount};
            if (!rt_.exports.readTableBinary(st->table, win, st->buffer, st->stamp)) return false;
        }
        if (!st->buffer.empty()) {
            ++st->sequence;
            sendChannelBinary(clientId, id, static_cast<uint32_t>(st->buffer.size()), 0u, 1u, st->sequence,
                              st->buffer.data(), st->buffer.size());
            ++unshown;
            st->buffer.clear();
        }
        return true;
    };
    return channel;
}

json Protocol::openChannel(uint64_t clientId, const json& request) {
    const std::string kind = request.at("kind").get<std::string>();
    const uint32_t id = nextChannel_++;
    json reply{{"channel", id}};
    std::optional<Channel> channel;
    if (kind == "data" && request.contains("table")) {
        channel = openTableChannel(clientId, id, request, reply);
    } else if (const auto found = channelFactories_.find(kind); found != channelFactories_.end()) {
        channel = found->second(clientId, id, request, reply);
    } else {
        throw Failure("Protocol", std::format("Unknown channel kind '{}'", kind));
    }
    if (!channel) return reply;
    channels_.emplace(id, ChannelEntry{clientId, id, 0, std::move(*channel)});
    reply["channel"] = id;
    return reply;
}

void Protocol::pushChannels(Clock::time_point now, bool frameLoop) {
    for (auto it = channels_.begin(); it != channels_.end();) {
        auto& entry = it->second;
        if (entry.channel.onFrame != frameLoop || !entry.channel.poll) {
            ++it;
            continue;
        }
        if (!entry.channel.poll(now, entry.unshown)) {
            send(entry.client, json{{"event", "channelClosed"}, {"channel", entry.id}});
            if (entry.channel.onClose) entry.channel.onClose();
            it = channels_.erase(it);
            continue;
        }
        ++it;
    }
}

double Protocol::maxChannelHz() const noexcept {
    double hz = 0.0;
    for (const auto& [id, entry] : channels_) hz = std::max(hz, entry.channel.hz);
    return hz;
}

json Protocol::dispatchMutationOp(std::string_view op, const json& request, bool insideBatch) {
    if (op == "set") {
        auto exportId = request.at("id").get<Lattice::ExportId>();
        const auto& value = request.at("value");
        const bool viaLink = request.contains("source") && !request.at("source").is_null();
        if (viaLink) {
            if (!isActiveParameter(exportId) || !rt_.exports.link(exportId))
                throw Failure("Link", "The parameter has no link");
            const auto link = traceParamLink(exportId);
            if (link.state != LinkState::Ready || link.source != request.at("source").get<Lattice::ExportId>())
                throw Failure("Link", "The source cannot be edited through this link");
            if (value.is_string() && value.get_ref<const std::string&>().starts_with('&'))
                throw Failure("Type", "Expected a value for the source");
            exportId = link.source;
        }
        if (hooks_.trySet && hooks_.trySet(exportId, value, request)) return nullptr;
        if (viaLink && value.is_object() && value.contains("range")) {
            const auto current = inspector_.value(exportId);
            if (current && (current->is<double>() || current->is<int64_t>()))
                throw Failure("Type", "Expected a value for the source");
        }
        if (value.is_object() && value.contains("range") && value.contains("value") && value.at("value").is_null())
            throw Failure("Type", "value must have the parameter's type");
        const auto converted = Json::valueFromJson(value);
        std::optional<Lattice::Mutations::GroupScope> editScope;
        if (!insideBatch) {
            if (const auto gesture = gestureKey(request); !gesture.empty()) {
                const auto name = rt_.exports.name(exportId);
                editScope.emplace(rt_.mutations.group(name.empty() ? "param" : std::string(name), "param", gesture));
            }
        }
        inspector_.set(exportId, converted.value_or(Lattice::Value{}));
        return nullptr;
    }
    if (op == "reset") {
        inspector_.reset(request.at("id").get<Lattice::ExportId>());
        return nullptr;
    }
    if (op == "setLock") {
        const auto exportId = request.at("id").get<Lattice::ExportId>();
        inspector_.setLocked(exportId, request.at("locked").get<bool>());
        changedParams_.insert(exportId);
        nextStructure_ = {};
        return nullptr;
    }
    if (op == "link") {
        const auto exportId = request.at("id").get<Lattice::ExportId>();
        if (!isActiveParameter(exportId)) throw Failure("Link", "Expected a parameter");
        const auto targetIt = request.find("target");
        if (targetIt == request.end() || !targetIt->is_string()) throw Failure("Type", "Expected a target path string");
        std::string expr = targetIt->get<std::string>();
        if (expr.empty() || expr == "&") throw Failure("Link", "Expected a target path");
        if (!expr.starts_with('&')) expr.insert(expr.begin(), '&');
        if (hooks_.trySet && hooks_.trySet(exportId, json(expr), request)) return nullptr;
        std::optional<Lattice::Mutations::GroupScope> editScope;
        if (!insideBatch) {
            if (const auto gesture = gestureKey(request); !gesture.empty()) {
                const auto name = rt_.exports.name(exportId);
                editScope.emplace(rt_.mutations.group(name.empty() ? "param" : std::string(name), "param", gesture));
            }
        }
        inspector_.set(exportId, Lattice::Value{expr});
        return nullptr;
    }
    if (op == "unlink") {
        const auto id = request.at("id").get<Lattice::ExportId>();
        if (!isActiveParameter(id)) throw Failure("Link", "Expected a parameter");
        rt_.exports.unlink(id);
        return nullptr;
    }
    if (op == "setCell") {
        const auto column = request.at("column").get<std::string>();
        const auto converted = Json::valueFromJson(request.at("value"));
        std::optional<Lattice::Mutations::GroupScope> editScope;
        if (!insideBatch) {
            if (const auto gesture = gestureKey(request); !gesture.empty())
                editScope.emplace(rt_.mutations.group(column, "table", gesture));
        }
        inspector_.setCell(request.at("id").get<Lattice::ExportId>(), request.at("row").get<int64_t>(), column,
                           converted.value_or(Lattice::Value{}));
        return nullptr;
    }
    if (op == "invoke") {
        const auto& argsJson = request.value("args", json::array());
        if (!argsJson.is_array()) throw Failure("Type", "Expected arguments array");
        Lattice::Array args;
        args.reserve(argsJson.size());
        for (const auto& item : argsJson) args.push_back(Json::valueFromJson(item).value_or(Lattice::Value{}));
        return Json::toJson(inspector_.invoke(request.at("id").get<Lattice::ExportId>(), args));
    }
    throw Failure("Protocol", insideBatch ? std::format("Op '{}' cannot run inside batch", op)
                                          : std::format("Unknown op '{}'", op));
}

json Protocol::dispatch(uint64_t clientId, Client& client, const json& request) {
    const std::string op = request.value("op", "");
    if (op == "hello") {
        if (request.value("protocol", 0) != Version)
            throw Failure("Protocol", std::format("Server speaks protocol {}", Version));
        return json{{"protocol", Version}, {"snapshot", currentSnapshot()}};
    }
    if (op == "tree") return currentSnapshot();
    if (op == "node") {
        const auto id = request.at("id").get<Lattice::NodeId>();
        auto description = Json::toJson(inspector_.node(id));
        std::optional<ReferenceCounts> counts;
        for (auto& entry : description.at("exports")) {
            const auto exportId = entry.at("id").get<Lattice::ExportId>();
            entry["path"] = exportPath(exportId);
            if (entry.at("kind") != "param") continue;
            if (!entry.at("link").is_null()) entry["link"] = describeLink(exportId);
            if (const auto count = referenceCount(exportId, counts); count > 0) entry["referenceCount"] = count;
        }
        if (hooks_.decorateNode) hooks_.decorateNode(id, description);
        return description;
    }
    if (op == "references") return describeReferences(request.at("id").get<Lattice::ExportId>());
    if (op == "watch") {
        const double hz = std::clamp(request.value("hz", DefaultHz), 0.1, MaxHz);
        const auto period = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / hz));
        const auto now = Clock::now();
        for (const auto exportId : request.at("ids"))
            client.watches[exportId.get<Lattice::ExportId>()] = Watch{period, now, {}, {}, std::nullopt};
        return nullptr;
    }
    if (op == "unwatch") {
        for (const auto exportId : request.at("ids")) client.watches.erase(exportId.get<Lattice::ExportId>());
        return nullptr;
    }
    if (op == "rows")
        return Json::toJson(inspector_.rows(request.at("id").get<Lattice::ExportId>(),
                                            request.value("first", int64_t{0}), request.value("count", int64_t{32})));
    if (op == "channelOpen") return openChannel(clientId, request);
    if (op == "channelSend") {
        const auto channelId = request.at("channel").get<uint32_t>();
        if (const auto found = channels_.find(channelId);
            found != channels_.end() && found->second.client == clientId && found->second.channel.onSend)
            found->second.channel.onSend(request, found->second.channel);
        return nullptr;
    }
    if (op == "channelAck") {
        const auto channelId = request.at("channel").get<uint32_t>();
        if (const auto found = channels_.find(channelId); found != channels_.end() && found->second.client == clientId)
            found->second.unshown = std::max(0, found->second.unshown - 1);
        return nullptr;
    }
    if (op == "channelClose") {
        const auto channelId = request.at("channel").get<uint32_t>();
        if (const auto found = channels_.find(channelId);
            found != channels_.end() && found->second.client == clientId) {
            if (found->second.channel.onClose) found->second.channel.onClose();
            channels_.erase(found);
        }
        return nullptr;
    }
    if (op == "batch") {
        if (!request.contains("ops") || !request.at("ops").is_array())
            throw Failure("Protocol", "Expected 'ops' array");
        const auto label = request.value("label", std::string("batch"));
        const auto kind = request.value("kind", std::string("batch"));
        auto scope = rt_.mutations.group(label, kind, gestureKey(request));
        json results = json::array();
        for (const auto& entry : request.at("ops")) {
            if (!entry.is_object()) throw Failure("Protocol", "Each batch op must be an object");
            results.push_back(dispatchMutationOp(entry.value("op", ""), entry, true));
        }
        return results;
    }
    if (op == "set" || op == "reset" || op == "setLock" || op == "link" || op == "unlink" || op == "setCell" ||
        op == "invoke")
        return dispatchMutationOp(op, request, false);
    if (hooks_.customOp) {
        if (auto result = hooks_.customOp(clientId, op, request)) return std::move(*result);
    }
    throw Failure("Protocol", std::format("Unknown op '{}'", op));
}

void Protocol::handle(uint64_t clientId, Client& client, const std::string& text) {
    const json request = json::parse(text, nullptr, false);
    json reply{{"req", request.is_object() ? request.value("req", json()) : json()}};
    try {
        if (!request.is_object()) throw Failure("Protocol", "Expected a JSON object");
        reply["result"] = dispatch(clientId, client, request);
        reply["ok"] = true;
    } catch (const Failure& failure) {
        reply["ok"] = false;
        reply["error"] = failureToJson(failure);
    } catch (const std::exception& error) {
        Lattice::Message::exception("Wgui", error);
        reply["ok"] = false;
        reply["error"] = json{{"code", "Invalid"}, {"message", error.what()}};
    }
    send(clientId, reply);
}

void Protocol::handleBinary(uint64_t clientId, std::string_view bytes) {
    if (bytes.size() < sizeof(uint32_t)) return;
    uint32_t channelId = 0;
    std::memcpy(&channelId, bytes.data(), sizeof(channelId));
    if (const auto found = channels_.find(channelId);
        found != channels_.end() && found->second.client == clientId && found->second.channel.onBinary)
        found->second.channel.onBinary(bytes.substr(sizeof(channelId)));
}

void Protocol::publishStructure(Clock::time_point now) {
    if (now < nextStructure_) return;
    nextStructure_ = now + StructurePeriod;
    if (hooks_.prepareSnapshot) hooks_.prepareSnapshot();
    json next{{"nodes", Json::toJson(inspector_.tree())}, {"pending", Json::toJson(inspector_.pending())}};
    if (hooks_.extendSnapshot) hooks_.extendSnapshot(next);
    std::string text = next.dump(-1, ' ', false, json::error_handler_t::replace);
    if (!std::exchange(rulesChanged_, false) && text == structure_) return;
    structure_ = std::move(text);
    snapshot_ = std::move(next);
    snapshot_["revision"] = ++revision_;
    broadcast(json{{"event", "tree"}, {"snapshot", currentSnapshot()}});
}

json Protocol::readLink(Lattice::ExportId id) const {
    try {
        return describeLink(id);
    } catch (const std::exception&) { return nullptr; }
}

json Protocol::readValue(Lattice::ExportId id, std::unordered_map<Lattice::ExportId, json>& cache) const {
    if (const auto found = cache.find(id); found != cache.end()) return found->second;
    json value;
    try {
        const auto current = inspector_.value(id);
        value = current ? Json::toJson(*current) : json();
    } catch (const std::exception&) { value = nullptr; }
    cache.emplace(id, value);
    return value;
}

void Protocol::publishValues(Clock::time_point now) {
    const auto edits = std::exchange(changedParams_, {});
    std::unordered_map<Lattice::ExportId, json> cache;
    std::optional<ReferenceCounts> counts;
    for (auto& [id, client] : clients_) {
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
        send(id, event);
    }
}

void Protocol::tick(Clock::time_point now) {
    std::vector<Transport::Event> events;
    events.reserve(deferredEvents_.size());
    while (!deferredEvents_.empty()) {
        events.push_back(std::move(deferredEvents_.front()));
        deferredEvents_.pop_front();
    }
    for (auto& event : transport_.receive()) events.push_back(std::move(event));

    for (auto& event : events) {
        if (event.kind == Transport::Event::Kind::Connected) {
            if (clients_.empty() && hooks_.onFirstClient) hooks_.onFirstClient();
            clients_.try_emplace(event.client);
            nextStructure_ = {};
        } else if (event.kind == Transport::Event::Kind::Closed) {
            clients_.erase(event.client);
            for (auto it = channels_.begin(); it != channels_.end();) {
                if (it->second.client == event.client) {
                    if (it->second.channel.onClose) it->second.channel.onClose();
                    it = channels_.erase(it);
                } else {
                    ++it;
                }
            }
            if (hooks_.onClientClosed) hooks_.onClientClosed(event.client, clients_.empty());
        } else if (event.kind == Transport::Event::Kind::Binary) {
            if (clients_.contains(event.client)) handleBinary(event.client, event.text);
        } else if (const auto client = clients_.find(event.client); client != clients_.end()) {
            if (snapshot_.empty()) publishStructure(now);
            handle(event.client, client->second, event.text);
        }
    }
    if (!clients_.empty()) {
        pushChannels(now, false);
        publishStructure(now);
        publishValues(now);
    }
}

std::optional<json> Protocol::waitForText(uint64_t targetClient, const std::function<bool(const json&)>& match,
                                          std::chrono::milliseconds timeout) {
    const auto deadline = Clock::now() + std::max(timeout, std::chrono::milliseconds(1));
    while (Clock::now() < deadline) {
        std::vector<Transport::Event> events;
        events.reserve(deferredEvents_.size());
        while (!deferredEvents_.empty()) {
            events.push_back(std::move(deferredEvents_.front()));
            deferredEvents_.pop_front();
        }
        for (auto& event : transport_.receive()) events.push_back(std::move(event));

        for (size_t i = 0; i < events.size(); ++i) {
            auto& event = events[i];
            if (event.kind == Transport::Event::Kind::Text) {
                json parsed = json::parse(event.text, nullptr, false);
                if (parsed.is_object() && match(parsed)) {
                    send(event.client, json{{"req", parsed.value("req", json())}, {"ok", true}, {"result", nullptr}});
                    for (size_t j = i + 1; j < events.size(); ++j) deferredEvents_.push_back(std::move(events[j]));
                    return std::optional<json>{std::move(parsed)};
                }
            }
            const bool closedTarget = event.kind == Transport::Event::Kind::Closed && event.client == targetClient;
            deferredEvents_.push_back(std::move(event));
            if (closedTarget) throw std::runtime_error("Wgui window closed before screenshot completed");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return std::nullopt;
}

} // namespace Wgui
