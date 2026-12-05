#include "IconCatalog.hpp"
#include "platform/Platform.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>

namespace Wgui {
namespace {
using nlohmann::json;

constexpr std::array<std::string_view, 7> ImageExtensions{".svg", ".png", ".webp", ".jpg", ".jpeg", ".gif", ".ico"};

std::string lowercase(std::string value) {
    std::ranges::transform(value, value.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return value;
}

std::string trim(std::string_view value) {
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front()))) value.remove_prefix(1);
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) value.remove_suffix(1);
    return std::string(value);
}

bool isImageExtension(std::string_view ext) {
    return std::ranges::contains(ImageExtensions, lowercase(std::string(ext)));
}

size_t pathDepth(const std::filesystem::path& relative) {
    size_t depth = 0;
    for (const auto& _ : relative) ++depth;
    return depth > 0 ? depth - 1 : 0;
}

std::string normalizeKey(std::string_view raw) {
    std::string cleaned = trim(raw);
    std::ranges::replace(cleaned, '\\', '/');
    std::string out;
    size_t pos = 0;
    while (pos < cleaned.size()) {
        const auto slash = cleaned.find('/', pos);
        const auto len = slash == std::string::npos ? cleaned.size() - pos : slash - pos;
        const auto segment = std::string_view(cleaned).substr(pos, len);
        pos = slash == std::string::npos ? cleaned.size() : slash + 1;
        if (segment.empty()) continue;
        if (segment == "." || segment == "..") return {};
        if (!out.empty()) out.push_back('/');
        out += lowercase(std::string(segment));
    }
    return out;
}

std::optional<std::filesystem::path> relativeInside(const std::filesystem::path& target,
                                                    const std::filesystem::path& base) {
    const auto normTarget = target.lexically_normal();
    const auto normBase = base.lexically_normal();
    const auto rel = normTarget.lexically_relative(normBase);
    if (rel.empty() || rel.has_root_path()) return std::nullopt;
    const auto first = rel.begin();
    if (first == rel.end() || *first == "..") return std::nullopt;
    return rel;
}

std::string assetKindOf(const std::filesystem::path& file) {
    if (lowercase(file.extension().string()) == ".svg") {
        const auto name = lowercase(file.filename().string());
        return name.ends_with(".color.svg") ? "image" : "mask";
    }
    return "image";
}

std::string assetKeyOf(const std::filesystem::path& relative) {
    auto key = normalizeKey(relative.generic_string());
    if (key.empty()) return {};
    if (key.ends_with(".color.svg")) {
        key.resize(key.size() - 10);
        return normalizeKey(key);
    }
    const auto slash = key.rfind('/');
    const auto dot = key.rfind('.');
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) key.resize(dot);
    return normalizeKey(key);
}

std::string assetUrlPath(const std::filesystem::path& file, const std::filesystem::path& rootFolder,
                         const std::filesystem::path& appRoot) {
    if (const auto relApp = relativeInside(file, appRoot)) return relApp->generic_string();
    if (const auto relRoot = relativeInside(file, rootFolder)) return relRoot->generic_string();
    return {};
}

}

IconCatalog::IconCatalog(std::vector<std::filesystem::path> roots) : appRoot_(Platform::applicationDirectory()) {
    for (auto& folder : roots) explicitRoots_.push_back({std::move(folder)});
    reload();
}

std::vector<IconCatalog::Root> IconCatalog::activeRoots() const {
    if (!explicitRoots_.empty()) return explicitRoots_;
    std::vector<Root> roots;
    std::error_code error;
    std::vector<std::filesystem::path> packages;
    if (const auto dir = appRoot_ / "packages"; std::filesystem::is_directory(dir, error)) {
        for (const auto& entry : std::filesystem::directory_iterator(dir, error)) {
            if (!entry.is_directory(error)) continue;
            if (const auto iconsDir = entry.path() / "config" / "wgui" / "icons";
                std::filesystem::is_directory(iconsDir, error))
                packages.push_back(iconsDir);
        }
    }
    std::ranges::sort(packages);
    for (auto& folder : packages) roots.push_back({std::move(folder)});
    roots.push_back({appRoot_ / "config" / "wgui" / "icons"});
    roots.push_back({appRoot_ / "user" / "config" / "wgui" / "icons"});
    return roots;
}

std::vector<IconCatalog::FileEntry> IconCatalog::scan() const {
    std::vector<FileEntry> entries;
    const auto roots = activeRoots();
    for (size_t rootIndex = 0; rootIndex < roots.size(); ++rootIndex) {
        const auto& folder = roots[rootIndex].folder;
        std::error_code error;
        if (!std::filesystem::is_directory(folder, error)) continue;
        const auto options = std::filesystem::directory_options::follow_directory_symlink |
                             std::filesystem::directory_options::skip_permission_denied;
        for (std::filesystem::recursive_directory_iterator it(folder, options, error), end; !error && it != end;
             it.increment(error)) {
            const auto& item = *it;
            if (!item.is_regular_file(error) || error) {
                error.clear();
                continue;
            }
            const auto& file = item.path();
            if (!isImageExtension(file.extension().string())) continue;
            const auto depth = pathDepth(file.lexically_relative(folder));
            const auto size = item.file_size(error);
            const auto mtime = item.last_write_time(error).time_since_epoch().count();
            entries.push_back({file, folder, rootIndex, depth, size, mtime});
        }
    }
    std::ranges::sort(entries, [](const FileEntry& left, const FileEntry& right) {
        return std::tie(left.rootIndex, left.depth, left.file) < std::tie(right.rootIndex, right.depth, right.file);
    });
    return entries;
}

void IconCatalog::loadFiles(const std::vector<FileEntry>& entries) {
    json next = json::object();
    for (const auto& entry : entries) {
        const auto key = assetKeyOf(entry.file.lexically_relative(entry.rootFolder));
        const auto urlPath = assetUrlPath(entry.file, entry.rootFolder, appRoot_);
        if (!key.empty() && !urlPath.empty()) next[key] = {{"kind", assetKindOf(entry.file)}, {"path", urlPath}};
    }
    icons_ = std::move(next);
}

bool IconCatalog::poll() {
    const auto entries = scan();
    const bool changed = entries != lastFiles_;
    if (loaded_ && !changed) return false;
    loadFiles(entries);
    lastFiles_ = entries;
    loaded_ = true;
    ++revision_;
    return changed;
}

void IconCatalog::reload() {
    const auto entries = scan();
    loadFiles(entries);
    lastFiles_ = entries;
    loaded_ = true;
    ++revision_;
}

json IconCatalog::payload() const { return {{"revision", revision_}, {"icons", icons_}}; }

}
