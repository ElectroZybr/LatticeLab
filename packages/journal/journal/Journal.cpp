#include "Journal.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <format>
#include <mutex>
#include <utility>

#include <lattice-tools/Exception.hpp>

namespace Journal {
namespace {

using ManagerError = Lattice::Exception<Manager>;

std::string formatLocalTime(std::chrono::system_clock::time_point tp) {
    const std::time_t stamp = std::chrono::system_clock::to_time_t(tp);
    std::tm local{};
    {
        static std::mutex timeMutex;
        std::scoped_lock lock(timeMutex);
        if (const std::tm* tm = std::localtime(&stamp)) local = *tm;
    }
    return std::format("{:02d}:{:02d}:{:02d}", local.tm_hour, local.tm_min, local.tm_sec);
}

std::string formatLocation(const Lattice::Message& msg) {
    if (!msg.hasLocation || msg.location.line() == 0) return {};
    const std::string_view full = msg.location.file_name() ? std::string_view{msg.location.file_name()} : "";
    if (full.empty()) return {};
    const std::string file = std::filesystem::path(full).filename().string();
    return std::format("{}:{}", file.empty() ? std::string{full} : file, msg.location.line());
}

} // namespace

Manager::Manager() {
    subscription_ = Lattice::MessageSubscription([this](const Lattice::Message& msg) { onMessage(msg); },
                                                 Lattice::MessageFilter{
                                                     .levels = logMask_ | notifyMask_ | systemMask_,
                                                     .kinds = Lattice::MessageKindMask::Event,
                                                 });
}

Manager::~Manager() { subscription_.reset(); }

void Manager::setOnChanged(std::function<void()> callback) { onChanged_ = std::move(callback); }

Lattice::ParamResult Manager::setLimit(int64_t next) {
    if (next < 1 || next > 100000)
        return Lattice::reject(Lattice::ParamError::Range, "Journal limit must be in [1, 100000]");
    limit = next;
    const size_t before = entries_.size();
    trimLimit();
    if (entries_.size() != before) {
        recomputeCounters();
        bumpChanged();
    }
    return {};
}

Lattice::ParamResult Manager::setIncludeScopes(bool next) {
    includeScopes = next;
    updateSubscriptionFilter();
    return {};
}

Lattice::ParamResult Manager::setLogLevels(const std::string& next) {
    const auto parsed = parseLevelPreset(next);
    if (!parsed) return Lattice::reject(Lattice::ParamError::Invalid, std::format("Unknown log preset '{}'", next));
    logMask_ = *parsed;
    logLevels = formatLevelPreset(logMask_);
    updateSubscriptionFilter();
    return {};
}

Lattice::ParamResult Manager::setNotifyLevels(const std::string& next) {
    const auto parsed = parseLevelPreset(next);
    if (!parsed) return Lattice::reject(Lattice::ParamError::Invalid, std::format("Unknown notify preset '{}'", next));
    notifyMask_ = *parsed;
    notifyLevels = formatLevelPreset(notifyMask_);
    updateSubscriptionFilter();
    return {};
}

Lattice::ParamResult Manager::setSystemLevels(const std::string& next) {
    const auto parsed = parseLevelPreset(next);
    if (!parsed)
        return Lattice::reject(Lattice::ParamError::Invalid, std::format("Unknown system notify preset '{}'", next));
    systemMask_ = *parsed;
    systemLevels = formatLevelPreset(systemMask_);
    updateSubscriptionFilter();
    return {};
}

Lattice::ParamResult Manager::setMutedSources(const std::string& next) {
    sourceFilter_.muted = SourceFilter::parseList(next);
    mutedSources = SourceFilter::formatList(sourceFilter_.muted);
    return {};
}

Lattice::ParamResult Manager::setAllowedSources(const std::string& next) {
    sourceFilter_.allowed = SourceFilter::parseList(next);
    allowedSources = SourceFilter::formatList(sourceFilter_.allowed);
    return {};
}

void Manager::onMessage(const Lattice::Message& msg) {
    PendingMessage copy{
        .id = msg.id,
        .time = msg.time == std::chrono::system_clock::time_point{} ? std::chrono::system_clock::now() : msg.time,
        .level = msg.level,
        .kind = msg.kind,
        .source = std::string(msg.source),
        .text = std::string(msg.text),
        .code = std::string(msg.code),
        .location = formatLocation(msg),
        .scopeId = msg.scopeId,
    };
    std::lock_guard lock(pendingMutex_);
    if (pending_.size() >= MaxPending) pending_.erase(pending_.begin());
    pending_.push_back(std::move(copy));
}

void Manager::maintain() {
    std::vector<PendingMessage> batch;
    {
        std::lock_guard lock(pendingMutex_);
        if (pending_.empty()) return;
        batch.swap(pending_);
    }

    bool changed = false;
    for (auto& msg : batch) {
        if (!sourceFilter_.matches(msg.source)) continue;
        const auto bit = Lattice::messageLevelBit(msg.level);
        const bool inLog = (logMask_ & bit) != Lattice::MessageLevelMask::None;
        const bool inNotify = (notifyMask_ & bit) != Lattice::MessageLevelMask::None;
        const bool inSystem = (systemMask_ & bit) != Lattice::MessageLevelMask::None;
        if (!inLog && !inNotify && !inSystem) continue;

        const int64_t tsMs = std::chrono::duration_cast<std::chrono::milliseconds>(msg.time.time_since_epoch()).count();
        std::string formattedTime = formatLocalTime(msg.time);

        if (deduplicate && !entries_.empty()) {
            auto& back = entries_.back();
            if (back.level == msg.level && back.source == msg.source && back.text == msg.text &&
                back.code == msg.code) {
                ++back.count;
                back.timestampMs = tsMs;
                back.time = std::move(formattedTime);
                if (back.location.empty() && !msg.location.empty()) back.location = std::move(msg.location);
                back.unread = true;
                if (inNotify) back.active = true;
                if (inSystem) back.systemNotified = true;
                changed = true;
                continue;
            }
        }

        entries_.push_back(Entry{
            .id = msg.id,
            .timestampMs = tsMs,
            .time = std::move(formattedTime),
            .level = msg.level,
            .source = std::move(msg.source),
            .text = std::move(msg.text),
            .code = std::move(msg.code),
            .location = std::move(msg.location),
            .scopeId = msg.scopeId,
            .count = 1,
            .unread = true,
            .active = inNotify,
            .systemNotified = inSystem,
        });
        changed = true;
    }

    if (!changed) return;
    trimLimit();
    recomputeCounters();
    bumpChanged();
}

bool Manager::dismiss(int64_t id) {
    maintain();
    for (auto& entry : entries_) {
        if (static_cast<int64_t>(entry.id) != id) continue;
        if (!entry.active && !entry.unread) return false;
        entry.active = false;
        entry.unread = false;
        recomputeCounters();
        bumpChanged();
        return true;
    }
    return false;
}

void Manager::dismissAll() {
    maintain();
    bool changed = false;
    for (auto& entry : entries_) {
        if (entry.active) {
            entry.active = false;
            changed = true;
        }
    }
    if (!changed) return;
    recomputeCounters();
    bumpChanged();
}

void Manager::markRead() {
    maintain();
    bool changed = false;
    for (auto& entry : entries_) {
        if (entry.unread) {
            entry.unread = false;
            changed = true;
        }
    }
    if (!changed) return;
    recomputeCounters();
    bumpChanged();
}

void Manager::clear() {
    {
        std::lock_guard lock(pendingMutex_);
        pending_.clear();
    }
    if (entries_.empty() && unreadCount_ == 0 && activeCount_ == 0) return;
    entries_.clear();
    recomputeCounters();
    bumpChanged();
}

std::vector<Entry> Manager::activeEntries() const {
    std::vector<Entry> out;
    for (const auto& entry : entries_)
        if (entry.active) out.push_back(entry);
    return out;
}

std::vector<Entry> Manager::recentEntries(size_t maxCount) const {
    if (maxCount == 0 || entries_.empty()) return {};
    const size_t take = std::min(maxCount, entries_.size());
    return {entries_.end() - static_cast<std::ptrdiff_t>(take), entries_.end()};
}

Lattice::ParamResult Manager::post(std::string_view levelName, std::string_view text, std::string_view source) {
    const auto level = detail::parseSingleLevel(levelName);
    if (!level)
        return Lattice::reject(Lattice::ParamError::Invalid, std::format("Unknown message level '{}'", levelName));
    Lattice::Message::emit(*level, source.empty() ? std::string_view{"Journal"} : source, text);
    return {};
}

const Entry& Manager::entry(size_t index) const {
    if (index >= entries_.size()) throw ManagerError("Journal row {} is out of range [0, {})", index, entries_.size());
    return entries_[index];
}

void Manager::updateSubscriptionFilter() {
    subscription_.setFilter(Lattice::MessageFilter{
        .levels = logMask_ | notifyMask_ | systemMask_,
        .kinds = includeScopes ? Lattice::MessageKindMask::All : Lattice::MessageKindMask::Event,
    });
}

void Manager::trimLimit() {
    const size_t maxEntries = limit > 0 ? static_cast<size_t>(limit) : size_t{1};
    if (entries_.size() > maxEntries)
        entries_.erase(entries_.begin(), entries_.begin() + static_cast<std::ptrdiff_t>(entries_.size() - maxEntries));
}

void Manager::recomputeCounters() noexcept {
    size_t unread = 0;
    size_t warnings = 0;
    size_t errors = 0;
    size_t active = 0;
    for (const auto& entry : entries_) {
        if (entry.unread) {
            ++unread;
            if (entry.level == Lattice::MessageLevel::Warning)
                ++warnings;
            else if (entry.level == Lattice::MessageLevel::Error || entry.level == Lattice::MessageLevel::Exception)
                ++errors;
        }
        if (entry.active) ++active;
    }
    unreadCount_ = unread;
    unreadWarnings_ = warnings;
    unreadErrors_ = errors;
    activeCount_ = active;
}

void Manager::bumpChanged() {
    ++stamp_;
    revision.bump();
    if (onChanged_) onChanged_();
}

} // namespace Journal
