#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <Lattice/kernel/Revision.hpp>
#include <lattice-messages/Messages.hpp>
#include <lattice-tools/Param.hpp>
#include <lattice-tools/Value.hpp>

#include "Filter.hpp"

namespace Journal {

/**
 * Single captured entry inside the Journal ring buffer.
 */
struct Entry {
    uint64_t id = 0;
    int64_t timestampMs = 0;
    std::string time;
    Lattice::MessageLevel level = Lattice::MessageLevel::Info;
    std::string source;
    std::string text;
    std::string code;
    std::string location;
    uint64_t scopeId = 0;
    uint64_t count = 1;
    bool unread = true;
    bool active = false;
    bool systemNotified = false;
};

/**
 * Thread-safe subscriber to Lattice::Message maintaining history, toast state, and filters.
 */
class Manager {
public:
    int64_t limit = 500;
    bool deduplicate = true;
    bool includeScopes = false;
    std::string logLevels = "all";
    std::string notifyLevels = "problems";
    std::string systemLevels = "none";
    std::string mutedSources;
    std::string allowedSources;

    Manager();
    ~Manager();
    Manager(const Manager&) = delete;
    Manager& operator=(const Manager&) = delete;

    Lattice::Revision revision;
    void setOnChanged(std::function<void()> callback);

    Lattice::ParamResult setLimit(int64_t next);
    Lattice::ParamResult setIncludeScopes(bool next);
    Lattice::ParamResult setLogLevels(const std::string& next);
    Lattice::ParamResult setNotifyLevels(const std::string& next);
    Lattice::ParamResult setSystemLevels(const std::string& next);
    Lattice::ParamResult setMutedSources(const std::string& next);
    Lattice::ParamResult setAllowedSources(const std::string& next);

    void onMessage(const Lattice::Message& msg);
    void maintain();

    bool dismiss(int64_t id);
    void dismissAll();
    void markRead();
    void clear();

    std::vector<Entry> activeEntries() const;
    std::vector<Entry> recentEntries(size_t maxCount) const;

    static Lattice::ParamResult post(std::string_view levelName, std::string_view text,
                                     std::string_view source = "Journal");

    size_t size() const noexcept { return entries_.size(); }
    const Entry& entry(size_t index) const;
    uint64_t stamp() const noexcept { return stamp_; }
    size_t totalCount() const noexcept { return entries_.size(); }
    size_t unreadCount() const noexcept { return unreadCount_; }
    size_t unreadWarnings() const noexcept { return unreadWarnings_; }
    size_t unreadErrors() const noexcept { return unreadErrors_; }
    size_t activeCount() const noexcept { return activeCount_; }
    const std::vector<Entry>& entries() const noexcept { return entries_; }

private:
    struct PendingMessage {
        uint64_t id = 0;
        std::chrono::system_clock::time_point time{};
        Lattice::MessageLevel level = Lattice::MessageLevel::Info;
        Lattice::MessageKind kind = Lattice::MessageKind::Event;
        std::string source;
        std::string text;
        std::string code;
        std::string location;
        uint64_t scopeId = 0;
    };

    void updateSubscriptionFilter();
    void trimLimit();
    void recomputeCounters() noexcept;
    void bumpChanged();

    static constexpr size_t MaxPending = 4096;

    Lattice::MessageLevelMask logMask_ = Lattice::MessageLevelMask::All;
    Lattice::MessageLevelMask notifyMask_ = Lattice::MessageLevelMask::Problems;
    Lattice::MessageLevelMask systemMask_ = Lattice::MessageLevelMask::None;
    SourceFilter sourceFilter_;

    std::mutex pendingMutex_;
    std::vector<PendingMessage> pending_;
    std::vector<Entry> entries_;
    size_t unreadCount_ = 0;
    size_t unreadWarnings_ = 0;
    size_t unreadErrors_ = 0;
    size_t activeCount_ = 0;
    uint64_t stamp_ = 1;
    std::function<void()> onChanged_;
    Lattice::MessageSubscription subscription_;
};

} // namespace Journal
