#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <wgui/Inspector.hpp>
#include <wgui/Instances.hpp>
#include <wgui/Transport.hpp>

namespace Wgui {

// Generic WebSocket JSON + binary channel protocol for Lattice primitives: tree inspection, watches, parameter edits,
// links, actions, tables, batched mutation groups, and multiplexed binary/control channels. Holds no UI domain logic.
// Host thread only.
class Protocol final {
public:
    using Clock = std::chrono::steady_clock;

    static constexpr int Version = 2;

    struct Channel {
        std::function<void(const nlohmann::json& request, Channel& self)> onSend;
        std::function<void(std::string_view payload)> onBinary;
        std::function<bool(Clock::time_point now, int& unshown)> poll;
        std::function<void()> onClose;
        double hz = 0.0;
        bool onFrame = true;
    };

    using ChannelFactory = std::function<std::optional<Channel>(uint64_t client, uint32_t id,
                                                                const nlohmann::json& request, nlohmann::json& reply)>;

    struct Hooks {
        std::function<bool(Lattice::ExportId from, Lattice::ExportId to)> respectsLink;
        std::function<void()> prepareSnapshot;
        std::function<void(nlohmann::json& snapshot)> extendSnapshot;
        std::function<void(nlohmann::json& snapshot)> decorateSnapshot;
        std::function<void(Lattice::NodeId id, nlohmann::json& description)> decorateNode;
        std::function<bool(Lattice::ExportId id, const nlohmann::json& value, const nlohmann::json& request)> trySet;
        std::function<std::optional<nlohmann::json>(uint64_t client, std::string_view op,
                                                    const nlohmann::json& request)>
            customOp;
        std::function<void()> onFirstClient;
        std::function<void(uint64_t client, bool lastClient)> onClientClosed;
    };

    Protocol(Runtime rt, Lattice::NodeId root, Hooks hooks = {});
    ~Protocol();

    Protocol(const Protocol&) = delete;
    Protocol& operator=(const Protocol&) = delete;

    uint16_t port() const noexcept { return transport_.port(); }
    const std::string& token() const noexcept { return token_; }
    std::string url() const;

    bool hasClients() const noexcept { return !clients_.empty(); }
    std::optional<uint64_t> firstClient() const noexcept;

    Inspector& inspector() noexcept { return inspector_; }
    const Inspector& inspector() const noexcept { return inspector_; }

    void registerChannel(std::string kind, ChannelFactory factory);
    void sendChannelBinary(uint64_t client, uint32_t id, uint32_t a, uint32_t b, uint32_t kind, uint64_t seq,
                           const void* data, size_t size);
    void pushChannels(Clock::time_point now, bool frameLoop);
    double maxChannelHz() const noexcept;

    void send(uint64_t client, const nlohmann::json& message);
    void broadcast(const nlohmann::json& message);
    void sendBinary(uint64_t client, std::string bytes);

    void notifyParamChanged(Lattice::ExportId id);
    void invalidateStructure() noexcept { nextStructure_ = {}; }
    void markRulesChanged() noexcept { rulesChanged_ = true; }

    void publishStructure(Clock::time_point now);
    void tick(Clock::time_point now);

    // Drains transport events until `match(parsed)` matches an object message from any client or `targetClient` closes.
    // Returns nullopt on timeout; throws std::runtime_error if `targetClient` disconnects first.
    std::optional<nlohmann::json> waitForText(uint64_t targetClient,
                                              const std::function<bool(const nlohmann::json&)>& match,
                                              std::chrono::milliseconds timeout);

    bool isActiveParameter(Lattice::ExportId id) const;
    std::string exportPath(Lattice::ExportId id) const;

    enum class LinkState { Ready, Broken, Stale, Incompatible };

    struct ParamLink {
        Lattice::ExportId source = Lattice::InvalidExportId;
        LinkState state = LinkState::Ready;
        std::string_view lostPath{};
    };

    ParamLink traceParamLink(Lattice::ExportId id) const;
    nlohmann::json describeLink(Lattice::ExportId id) const;
    nlohmann::json describeReferences(Lattice::ExportId source) const;

    static std::string gestureKey(const nlohmann::json& request);

private:
    struct Watch {
        Clock::duration period;
        Clock::time_point next;
        std::string last;
        std::string link;
        std::optional<size_t> referenceCount = std::nullopt;
    };

    struct Client { std::unordered_map<Lattice::ExportId, Watch> watches; };

    struct ChannelEntry {
        uint64_t client = 0;
        uint32_t id = 0;
        int unshown = 0;
        Channel channel;
    };

    using ReferenceCounts = std::unordered_map<Lattice::ExportId, size_t>;

    Runtime rt_;
    Hooks hooks_;
    std::string token_;
    Transport transport_;
    Inspector inspector_;
    std::unordered_map<uint64_t, Client> clients_;
    std::unordered_map<std::string, ChannelFactory> channelFactories_;
    std::unordered_map<uint32_t, ChannelEntry> channels_;
    uint32_t nextChannel_ = 1;
    std::deque<Transport::Event> deferredEvents_;
    uint64_t revision_ = 0;
    std::string structure_;
    nlohmann::json snapshot_;
    Clock::time_point nextStructure_{};
    bool rulesChanged_ = false;
    std::unordered_set<Lattice::ExportId> changedParams_;
    uint64_t buildObserver_ = 0;
    uint64_t statusObserver_ = 0;

    nlohmann::json currentSnapshot() const;

    template<typename Visit>
    void forEachReference(Visit visit) const;
    bool isReferenceSource(Lattice::ExportId source) const;
    size_t referenceCount(Lattice::ExportId source, std::optional<ReferenceCounts>& counts) const;
    std::optional<nlohmann::json> linkChoices(Lattice::ExportId id, Lattice::ExportId source) const;

    std::optional<Channel> openTableChannel(uint64_t clientId, uint32_t id, const nlohmann::json& request,
                                            nlohmann::json& reply);
    nlohmann::json openChannel(uint64_t clientId, const nlohmann::json& request);
    nlohmann::json dispatchMutationOp(std::string_view op, const nlohmann::json& request, bool insideBatch);
    nlohmann::json dispatch(uint64_t clientId, Client& client, const nlohmann::json& request);
    void handle(uint64_t clientId, Client& client, const std::string& text);
    void handleBinary(uint64_t clientId, std::string_view bytes);

    nlohmann::json readLink(Lattice::ExportId id) const;
    nlohmann::json readValue(Lattice::ExportId id, std::unordered_map<Lattice::ExportId, nlohmann::json>& cache) const;
    void publishValues(Clock::time_point now);
};

} // namespace Wgui
