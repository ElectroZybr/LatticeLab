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

using TableError = Lattice::Exception<JournalTable>;
using ManagerError = Lattice::Exception<Manager>;

struct ColumnSpec {
    std::string_view name;
    Lattice::TableType type;
    Lattice::BinaryColumnType binaryType;
};

constexpr std::array<ColumnSpec, 9> Columns = {{
    {"id", Lattice::tableType<int64_t>(), Lattice::BinaryColumnType::I64},
    {"time", Lattice::tableType<std::string>(), Lattice::BinaryColumnType::Utf8},
    {"level", Lattice::tableType<std::string>(), Lattice::BinaryColumnType::Utf8},
    {"source", Lattice::tableType<std::string>(), Lattice::BinaryColumnType::Utf8},
    {"text", Lattice::tableType<std::string>(), Lattice::BinaryColumnType::Utf8},
    {"code", Lattice::tableType<std::string>(), Lattice::BinaryColumnType::Utf8},
    {"location", Lattice::tableType<std::string>(), Lattice::BinaryColumnType::Utf8},
    {"count", Lattice::tableType<int64_t>(), Lattice::BinaryColumnType::I64},
    {"state", Lattice::tableType<std::string>(), Lattice::BinaryColumnType::Utf8},
}};

constexpr size_t align8(size_t bytes) noexcept { return (bytes + 7u) & ~size_t{7u}; }

void appendBytes(std::vector<std::byte>& out, const void* data, size_t size) {
    const auto* bytes = static_cast<const std::byte*>(data);
    out.insert(out.end(), bytes, bytes + size);
}

void pad8(std::vector<std::byte>& out) {
    const size_t padded = align8(out.size());
    if (padded > out.size()) out.resize(padded, std::byte{0});
}

uint64_t mixStamp(uint64_t a, uint64_t b, uint64_t c) noexcept {
    uint64_t h = a * 0x9e3779b97f4a7c15ull;
    h ^= (b + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2));
    h ^= (c + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2));
    h ^= h >> 30;
    h *= 0xbf58476d1ce4e5b9ull;
    h ^= h >> 27;
    return h == 0 ? 1ull : h;
}

std::string_view entryState(const Entry& entry) noexcept {
    if (entry.active) return "active";
    if (entry.unread) return "unread";
    return "read";
}

std::string_view readUtf8Column(const Manager& manager, size_t column, size_t row) {
    const auto& item = manager.entry(row);
    switch (column) {
    case 1: return item.time;
    case 2: return Lattice::messageLevelName(item.level);
    case 3: return item.source;
    case 4: return item.text;
    case 5: return item.code;
    case 6: return item.location;
    case 8: return entryState(item);
    default: return {};
    }
}

void appendI64Column(std::vector<std::byte>& out, const Manager& manager, size_t begin, size_t rowCount,
                     size_t column) {
    for (size_t i = 0; i < rowCount; ++i) {
        const auto& item = manager.entry(begin + i);
        const int64_t value = column == 0 ? static_cast<int64_t>(item.id) : static_cast<int64_t>(item.count);
        appendBytes(out, &value, sizeof(value));
    }
    pad8(out);
}

void appendUtf8Column(std::vector<std::byte>& out, const Manager& manager, size_t begin, size_t rowCount,
                      size_t column) {
    const size_t offsetsAt = out.size();
    out.resize(offsetsAt + (rowCount + 1) * sizeof(uint32_t), std::byte{0});
    uint32_t offset = 0;
    for (size_t i = 0; i < rowCount; ++i) {
        const std::string_view text = readUtf8Column(manager, column, begin + i);
        std::memcpy(out.data() + offsetsAt + i * sizeof(uint32_t), &offset, sizeof(uint32_t));
        if (!text.empty()) appendBytes(out, text.data(), text.size());
        offset += static_cast<uint32_t>(text.size());
    }
    std::memcpy(out.data() + offsetsAt + rowCount * sizeof(uint32_t), &offset, sizeof(uint32_t));
    pad8(out);
}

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

size_t JournalTable::rows() const noexcept { return manager_.size(); }

Lattice::ColumnView JournalTable::column(size_t index) const {
    if (index >= Columns.size()) throw TableError("Column index {} is out of range [0, {})", index, Columns.size());
    return {Columns[index].name, Columns[index].type, nullptr, manager_.size(), 0};
}

void JournalTable::resize(size_t /*rows*/) { throw TableError("Journal table is read-only"); }

Lattice::Value JournalTable::cell(size_t column, size_t row) const {
    if (column >= Columns.size()) throw TableError("Column index {} is out of range [0, {})", column, Columns.size());
    const auto& item = manager_.entry(row);
    switch (column) {
    case 0: return Lattice::Value{static_cast<int64_t>(item.id)};
    case 1: return Lattice::Value{item.time};
    case 2: return Lattice::Value{std::string{Lattice::messageLevelName(item.level)}};
    case 3: return Lattice::Value{item.source};
    case 4: return Lattice::Value{item.text};
    case 5: return Lattice::Value{item.code};
    case 6: return Lattice::Value{item.location};
    case 7: return Lattice::Value{static_cast<int64_t>(item.count)};
    case 8: return Lattice::Value{std::string{entryState(item)}};
    default: return {};
    }
}

bool JournalTable::readBinaryWindow(size_t first, size_t count, std::vector<std::byte>& out, uint64_t& stamp) const {
    const size_t total = manager_.size();
    const size_t begin = std::min(total, first);
    const size_t rowCount = std::min(total - begin, count);
    const uint64_t next = mixStamp(manager_.stamp(), begin, rowCount);
    if (stamp != 0 && stamp == next) {
        out.clear();
        return true;
    }
    stamp = next;

    out.clear();
    out.reserve(32 + rowCount * 96);

    const uint32_t header[4] = {
        static_cast<uint32_t>(total),
        static_cast<uint32_t>(begin),
        static_cast<uint32_t>(rowCount),
        static_cast<uint32_t>(Columns.size()),
    };
    appendBytes(out, header, sizeof(header));
    std::array<uint8_t, Columns.size()> types{};
    for (size_t i = 0; i < Columns.size(); ++i) types[i] = static_cast<uint8_t>(Columns[i].binaryType);
    appendBytes(out, types.data(), types.size());
    pad8(out);

    for (size_t c = 0; c < Columns.size(); ++c) {
        if (Columns[c].binaryType == Lattice::BinaryColumnType::I64)
            appendI64Column(out, manager_, begin, rowCount, c);
        else
            appendUtf8Column(out, manager_, begin, rowCount, c);
    }
    return true;
}

void* JournalTable::mutableElement(size_t /*column*/, size_t /*row*/) {
    throw TableError("Journal table is read-only");
}

void JournalTable::writeElement(size_t /*column*/, size_t /*row*/, const void* /*value*/) {
    throw TableError("Journal table is read-only");
}

Manager::Manager() : table_(std::make_shared<JournalTable>(*this)) {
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
