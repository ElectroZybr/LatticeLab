#include "Locale.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <lattice-logger/Logger.hpp>
#include <set>
#include <stdio/IOSubsystem.hpp>
#include <stdio/Json.hpp>
#include <unordered_set>
#include <utility>

namespace Wgui {
namespace {

std::string lowercase(std::string value) {
    std::ranges::transform(value, value.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return value;
}

bool validLocaleCode(std::string_view code) {
    if (code.empty()) return false;
    return std::ranges::all_of(code, [](unsigned char c) { return std::isalnum(c) || c == '-' || c == '_'; });
}

bool supportedExtension(const std::filesystem::path& file) {
    const auto ext = lowercase(file.extension().string());
    return ext == ".toml" || ext == ".yaml" || ext == ".yml" || ext == ".json";
}

bool isPluralCategory(std::string_view key) {
    return key == "zero" || key == "one" || key == "two" || key == "few" || key == "many" || key == "other";
}

bool isPluralTable(const nlohmann::json& value) {
    if (!value.is_object() || value.empty() || !value.contains("other")) return false;
    return std::ranges::all_of(
        value.items(), [](const auto& item) { return isPluralCategory(item.key()) && item.value().is_string(); });
}

void flattenMessages(const nlohmann::json& node, const std::string& prefix,
                     std::map<std::string, nlohmann::json>& out) {
    if (node.is_string() || isPluralTable(node)) {
        if (!prefix.empty()) out.insert_or_assign(prefix, node);
        return;
    }
    if (!node.is_object()) return;
    for (const auto& [key, value] : node.items()) {
        const auto next = prefix.empty() ? key : prefix + "." + key;
        flattenMessages(value, next, out);
    }
}

std::string joinSegments(const std::string& base, const std::vector<std::string>& parts) {
    std::string result = base;
    for (const auto& part : parts) {
        if (part.empty()) continue;
        if (!result.empty()) result += '.';
        result += part;
    }
    return result;
}

std::vector<std::string> pathParts(const std::filesystem::path& relative) {
    std::vector<std::string> parts;
    for (const auto& part : relative) parts.push_back(part.string());
    return parts;
}

}

LocaleCatalog::LocaleCatalog(IOSubsystem& io, std::string fallback, std::vector<Root> roots)
    : io_(io), fallback_(std::move(fallback)), explicitRoots_(std::move(roots)),
      appRoot_(std::filesystem::current_path()), current_(fallback_) {
    const auto entries = scan();
    syncCodes(entries);
    lastEntries_ = entries;
}

std::vector<LocaleCatalog::Root> LocaleCatalog::activeRoots() const {
    if (!explicitRoots_.empty()) return explicitRoots_;
    std::vector<Root> roots;
    std::error_code error;
    std::vector<std::filesystem::path> packages;
    if (const auto dir = appRoot_ / "packages"; std::filesystem::is_directory(dir, error)) {
        for (const auto& entry : std::filesystem::directory_iterator(dir, error)) {
            if (!entry.is_directory(error)) continue;
            if (std::filesystem::is_directory(entry.path() / "config" / "locales", error))
                packages.push_back(entry.path());
        }
    }
    std::ranges::sort(packages);
    for (const auto& pkg : packages) roots.push_back({pkg / "config" / "locales", lowercase(pkg.filename().string())});
    roots.push_back({appRoot_ / "config" / "locales", {}});
    roots.push_back({appRoot_ / "user" / "config" / "locales", {}});
    return roots;
}

std::vector<LocaleCatalog::Entry> LocaleCatalog::scan() const {
    std::vector<Entry> entries;
    const auto roots = activeRoots();
    for (size_t rootIndex = 0; rootIndex < roots.size(); ++rootIndex) {
        const auto& root = roots[rootIndex];
        std::error_code error;
        if (!std::filesystem::is_directory(root.folder, error)) continue;
        const auto options = std::filesystem::directory_options::follow_directory_symlink |
                             std::filesystem::directory_options::skip_permission_denied;
        for (const auto& item : std::filesystem::recursive_directory_iterator(root.folder, options, error)) {
            if (!item.is_regular_file(error)) continue;
            const auto& file = item.path();
            if (!supportedExtension(file)) continue;
            auto parts = pathParts(file.lexically_relative(root.folder));
            if (parts.empty()) continue;

            std::string locale;
            std::vector<std::string> scope;
            if (parts.size() == 1) {
                locale = file.stem().string();
            } else {
                locale = parts.front();
                parts.back() = file.stem().string();
                if (!(parts.size() == 2 && lowercase(parts[1]) == "meta")) scope.assign(parts.begin() + 1, parts.end());
            }
            if (!validLocaleCode(locale)) continue;

            const auto size = item.file_size(error);
            const auto mtime = item.last_write_time(error).time_since_epoch().count();
            entries.push_back(
                {std::move(locale), joinSegments(root.package, scope), file, rootIndex, parts.size() - 1, size, mtime});
        }
    }
    std::ranges::sort(entries, [](const Entry& left, const Entry& right) {
        return std::tie(left.rootIndex, left.depth, left.file) < std::tie(right.rootIndex, right.depth, right.file);
    });
    return entries;
}

void LocaleCatalog::syncCodes(const std::vector<Entry>& entries) {
    std::set<std::string> found;
    for (const auto& entry : entries) found.insert(entry.locale);
    if (found.empty()) found.insert(fallback_);
    codes_.assign(found.begin(), found.end());
    if (!found.contains(current_)) current_ = found.contains(fallback_) ? fallback_ : codes_.front();
}

std::vector<std::string> LocaleCatalog::choices() const { return codes_; }

Lattice::ParamResult LocaleCatalog::select(std::string_view code) {
    if (!std::ranges::contains(codes_, code)) poll();
    if (!std::ranges::contains(codes_, code))
        return Lattice::reject(Lattice::ParamError::Choice, std::format("Unknown locale '{}'", code), 0, 0, codes_);
    if (current_ == code) return {};
    current_ = std::string(code);
    ++revision_;
    return {};
}

bool LocaleCatalog::poll() {
    const auto entries = scan();
    const bool changed = entries != lastEntries_;
    if (loaded_ && !changed) return false;
    syncCodes(entries);
    loadEntries(entries);
    lastEntries_ = entries;
    const bool firstLoad = !std::exchange(loaded_, true);
    if (!changed && firstLoad) return false;
    ++revision_;
    return true;
}

void LocaleCatalog::reload() {
    const auto entries = scan();
    syncCodes(entries);
    loadEntries(entries);
    lastEntries_ = entries;
    loaded_ = true;
    ++revision_;
}

void LocaleCatalog::ensureLoaded() const {
    if (loaded_) return;
    loadEntries(lastEntries_);
    loaded_ = true;
}

void LocaleCatalog::loadEntries(const std::vector<Entry>& entries) const {
    std::map<std::string, Bundle> next;
    for (const auto& entry : entries) {
        try {
            const auto document = io_.read(entry.file);
            const auto jsonDoc = StdIo::toJson(Lattice::Value(document.root()));
            if (!jsonDoc.is_object()) continue;
            auto& bundle = next[entry.locale];
            if (const auto meta = jsonDoc.find("meta"); meta != jsonDoc.end() && meta->is_object()) {
                if (const auto name = meta->find("name"); name != meta->end() && name->is_string())
                    bundle.name = name->get<std::string>();
                if (const auto fb = meta->find("fallback"); fb != meta->end() && fb->is_string())
                    bundle.fallback = fb->get<std::string>();
            }
            if (const auto messages = jsonDoc.find("messages"); messages != jsonDoc.end() && messages->is_object())
                flattenMessages(*messages, entry.prefix, bundle.messages);
        } catch (const std::exception& error) {
            Logger::warning("Wgui", "Locale file '{}' skipped: {}", entry.file.generic_string(), error.what());
        }
    }
    bundles_ = std::move(next);
}

nlohmann::json LocaleCatalog::payload() const {
    ensureLoaded();
    std::vector<std::string> chain;
    std::unordered_set<std::string> visited;
    for (std::string code = current_; !code.empty() && visited.insert(code).second;) {
        chain.push_back(code);
        const auto found = bundles_.find(code);
        code = (found != bundles_.end() && !found->second.fallback.empty()) ? found->second.fallback : std::string{};
    }
    if (visited.insert(fallback_).second) chain.push_back(fallback_);
    std::ranges::reverse(chain);

    nlohmann::json messages = nlohmann::json::object();
    for (const auto& code : chain) {
        const auto found = bundles_.find(code);
        if (found == bundles_.end()) continue;
        for (const auto& [key, value] : found->second.messages) messages[key] = value;
    }

    nlohmann::json locales = nlohmann::json::array();
    for (const auto& code : codes_) {
        const auto found = bundles_.find(code);
        const auto& display = (found != bundles_.end() && !found->second.name.empty()) ? found->second.name : code;
        locales.push_back({{"code", code}, {"name", display}});
    }
    return {{"locale", current_},
            {"fallback", fallback_},
            {"revision", revision_},
            {"locales", std::move(locales)},
            {"messages", std::move(messages)}};
}

}
