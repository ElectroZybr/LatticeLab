#include "Variants.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <system_error>

namespace Serialization {
using namespace Lattice;
namespace {
const Object* asObject(const Value& value) {
    return value.is<ObjectPtr>() ? std::get<ObjectPtr>(value).get() : nullptr;
}

std::string dotted(const std::vector<std::string>& keys) {
    std::string result;
    for (const auto& key : keys) result += (result.empty() ? "" : ".") + key;
    return result;
}

Value copy(const Value& value) {
    if (const auto* object = asObject(value)) {
        Object result;
        for (const auto& [key, item] : *object) result.emplace(key, copy(item));
        return Value{std::make_shared<Object>(std::move(result))};
    }
    if (value.is<ArrayPtr>()) {
        Array result;
        for (const auto& item : *std::get<ArrayPtr>(value)) result.push_back(copy(item));
        return Value{std::make_shared<Array>(std::move(result))};
    }
    if (value.is<StringPtr>()) return Value{*std::get<StringPtr>(value)};
    return value;
}

/// `over` written into `target`: tables merge, other values replace.
void overlay(Object& target, const Object& over) {
    for (const auto& [key, value] : over) {
        const auto found = target.find(key);
        const auto* nested = asObject(value);
        if (found != target.end() && nested && asObject(found->second)) {
            overlay(*std::get<ObjectPtr>(found->second), *nested);
            continue;
        }
        target.insert_or_assign(key, copy(value));
    }
}

/// Keys of `previous` that `next` lacks, by dotted path.
void lacking(const Object& previous, const Object& next, const std::string& keys, std::vector<std::string>& out) {
    for (const auto& [key, value] : previous) {
        const auto path = keys.empty() ? key : keys + "." + key;
        const auto found = next.find(key);
        if (found == next.end()) {
            out.push_back(path);
            continue;
        }
        const auto* left = asObject(value);
        const auto* right = asObject(found->second);
        if (left && right) lacking(*left, *right, path, out);
    }
}

/// The outermost tables with values of their own, or a table addressed by the file's directory.
void collect(const Object& object, const std::filesystem::path& folder, std::vector<std::string>& keys,
             std::vector<std::vector<std::string>>& out) {
    if (object.empty() || (!keys.empty() && Variants::folder(dotted(keys)) == folder) ||
        std::ranges::any_of(object, [](const auto& entry) { return !asObject(entry.second); })) {
        out.push_back(keys);
        return;
    }
    for (const auto& [key, value] : object) {
        keys.push_back(key);
        collect(*asObject(value), folder, keys, out);
        keys.pop_back();
    }
}

const Object* at(const Object& root, const std::vector<std::string>& keys) {
    const Object* node = &root;
    for (const auto& key : keys) {
        const auto found = node->find(key);
        if (found == node->end()) return nullptr;
        node = asObject(found->second);
        if (!node) return nullptr;
    }
    return node;
}

bool readable(const std::filesystem::path& file) {
    const auto extension = file.extension();
    return extension == ".toml" || extension == ".yaml" || extension == ".yml" || extension == ".json";
}

std::optional<Object> read(DocumentIO& io, const Variants::Section& section, const Variants::Source& source) {
    try {
        const auto document = io.read(source.file);
        if (const auto* table = at(document.root(), section.keys)) return *table;
    } catch (const std::exception&) {}
    return std::nullopt;
}

void mergeSource(std::vector<Variants::Source>& sources, std::string& packageDefault, std::string_view path,
                 const Variants::Source& source, std::vector<std::string>& warnings) {
    if (source.package && (packageDefault.empty() || source.name < packageDefault)) packageDefault = source.name;
    const auto same = std::ranges::find(sources, source.name, &Variants::Source::name);
    if (same == sources.end()) {
        sources.push_back(source);
    } else if (same->root == source.root || (same->package && source.package)) {
        // A later root replaces a variant of that name; one root, or two packages, may not define it twice.
        warnings.push_back(std::format("'{}' as '{}' is defined by {} and {}: the first is kept", path, source.name,
                                       same->shown, source.shown));
    } else {
        *same = source;
    }
}

}

std::string Variants::folder(std::string path) {
    std::ranges::replace(path, '.', '/');
    std::ranges::transform(path, path.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return path;
}

void Variants::index(const std::vector<Root>& roots, DocumentIO& io,
                     const std::function<bool(std::string_view)>& branch, const FileSections& fileSections,
                     std::vector<std::string>& warnings) {
    sections_.clear();
    resources_.clear();
    const auto addSection = [&](const std::vector<std::string>& keys, const Source& source) {
        const auto path = dotted(keys);
        auto& section = sections_[path];
        section.keys = keys;
        mergeSource(section.sources, section.packageDefault, path, source, warnings);
    };
    const auto addResource = [&](const std::vector<std::string>& keys, const Source& source, bool multi) {
        const auto path = dotted(keys);
        auto& resource = resources_[path];
        resource.keys = keys;
        resource.multi = multi;
        mergeSource(resource.sources, resource.packageDefault, path, source, warnings);
    };
    for (size_t rootIndex = 0; rootIndex < roots.size(); ++rootIndex) {
        const auto& root = roots[rootIndex];
        std::error_code error;
        if (!std::filesystem::is_directory(root.folder, error)) continue;
        using Candidate = std::pair<std::filesystem::path, const FileSection*>;
        std::vector<Candidate> files;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(root.folder, error)) {
            if (!entry.is_regular_file(error)) continue;
            const auto& file = entry.path();
            const auto section = fileSections.find(file.lexically_relative(root.folder).parent_path());
            const auto* resource = section != fileSections.end() &&
                                           std::ranges::contains(section->second.extensions, file.extension().string())
                                       ? &section->second
                                       : nullptr;
            if (resource || readable(file)) files.emplace_back(file, resource);
        }
        std::ranges::sort(files, {}, &Candidate::first);
        for (const auto& [file, resource] : files) {
            const Source source{file.stem().string(), std::filesystem::absolute(file),
                                file.lexically_proximate(std::filesystem::current_path()).generic_string(),
                                root.package, rootIndex};
            if (resource) {
                addResource(resource->keys, source, resource->multi);
                continue;
            }
            Document document;
            try {
                document = io.read(file);
            } catch (const std::exception& failure) {
                warnings.push_back(std::format("{}: {}", file.generic_string(), failure.what()));
                continue;
            }
            const auto& top = document.root();
            if (top.empty() || !std::ranges::any_of(top, [&](const auto& entry) { return branch(entry.first); }))
                continue; // data
            std::vector<std::string> keys;
            std::vector<std::vector<std::string>> found;
            collect(top, file.lexically_relative(root.folder).parent_path(), keys, found);
            for (const auto& keys : found) addSection(keys, source);
        }
    }
    for (auto& [path, section] : sections_) {
        std::ranges::sort(section.sources, {}, &Source::name);
        section.chosen = section.packageDefault.empty() ? section.sources.front().name : section.packageDefault;
    }
    for (auto& [path, resource] : resources_) std::ranges::sort(resource.sources, {}, &Source::name);
}

Variants::Section* Variants::find(const std::string& path) {
    const auto found = sections_.find(path);
    return found == sections_.end() ? nullptr : &found->second;
}

const Variants::Section* Variants::find(const std::string& path) const {
    const auto found = sections_.find(path);
    return found == sections_.end() ? nullptr : &found->second;
}

Variants::Resource* Variants::findResource(const std::string& path) {
    const auto found = resources_.find(path);
    return found == resources_.end() ? nullptr : &found->second;
}

const Variants::Resource* Variants::findResource(const std::string& path) const {
    const auto found = resources_.find(path);
    return found == resources_.end() ? nullptr : &found->second;
}

std::vector<std::string> Variants::options(const std::string& path) const {
    std::vector<std::string> result;
    if (const auto* section = find(path))
        for (const auto& source : section->sources) result.push_back(source.name);
    else if (const auto* resource = findResource(path))
        for (const auto& source : resource->sources) result.push_back(source.name);
    return result;
}

void Variants::compose(DocumentIO& io, Object& tree, std::unordered_map<std::string, std::string>& origins,
                       std::vector<std::string>& warnings) const {
    tree.clear();
    origins.clear();
    std::vector<const Section*> order;
    order.reserve(sections_.size());
    for (const auto& [path, section] : sections_) order.push_back(&section);
    std::ranges::stable_sort(order, {}, [](const Section* section) { return section->keys.size(); });
    std::unordered_map<std::string, Document> documents;
    for (const auto* section : order) {
        const auto source = std::ranges::find(section->sources, section->chosen, &Source::name);
        if (source == section->sources.end()) continue;
        const auto& file = source->shown;
        auto cached = documents.find(file);
        if (cached == documents.end()) {
            try {
                cached = documents.emplace(file, io.read(source->file)).first;
            } catch (const std::exception& failure) {
                warnings.push_back(std::format("{}: {}", file, failure.what()));
                continue;
            }
        }
        const auto* table = at(cached->second.root(), section->keys);
        if (!table) continue;
        Object* node = &tree;
        for (const auto& key : section->keys) {
            auto found = node->find(key);
            if (found == node->end() || !asObject(found->second))
                found = node->insert_or_assign(key, Value{std::make_shared<Object>()}).first;
            node = std::get<ObjectPtr>(found->second).get();
        }
        overlay(*node, *table);
        // Where each key comes from, for warnings: `file:line:column`.
        const auto prefix = dotted(section->keys);
        for (const auto& [where, line] : cached->second.locations)
            if (where == prefix || where.starts_with(prefix + ".")) origins.insert_or_assign(where, file + ":" + line);
        origins.try_emplace(prefix, file);
    }
}

std::optional<Object> Variants::change(DocumentIO& io, const Section& section, const Source& previous,
                                       const Source& next, std::vector<std::string>& kept) const {
    const auto selected = read(io, section, next);
    if (!selected) return std::nullopt;
    Object result;
    const auto fallback = std::ranges::find(section.sources, section.packageDefault, &Source::name);
    if (fallback != section.sources.end())
        if (const auto defaults = read(io, section, *fallback)) overlay(result, *defaults);
    overlay(result, *selected);
    if (const auto old = read(io, section, previous)) lacking(*old, result, dotted(section.keys), kept);
    return result;
}

}
