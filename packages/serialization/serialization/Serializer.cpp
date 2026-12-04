#include "Serializer.hpp"
#include <Lattice/kernel/NodeViews.hpp>
#include <Lattice/kernel/Requirements.hpp>
#include <lattice-logger/Logger.hpp>
#include <lattice-tools/Color.hpp>
#include <data/Color.hpp>
#include <stdio/FileVariants.hpp>
#include <algorithm>
#include <cctype>
#include <array>
#include <cmath>
#include <limits>
#include <ranges>

namespace Serialization {
using namespace Lattice;
namespace {
using Error = Exception<Serializer>;

// Value's containers are shared. Copy recursively so a failed save does not mutate
// either the retained document or a parameter's nested values.
Value copy(const Value& value) {
    if (value.is<Object>()) {
        if (!std::get<ObjectPtr>(value)) throw Error("Configuration cannot contain null objects");
        Object result;
        for (const auto& [name, item] : value.require<Object>()) result.emplace(name, copy(item));
        return result;
    }
    if (value.is<Array>()) {
        if (!std::get<ArrayPtr>(value)) throw Error("Configuration cannot contain null arrays");
        Array result;
        for (const auto& item : value.require<Array>()) result.push_back(copy(item));
        return result;
    }
    if (value.is<std::string>()) {
        if (!std::get<StringPtr>(value)) throw Error("Configuration cannot contain null strings");
        return value.require<std::string>();
    }
    return value;
}

const Object* asObject(const Value& value) {
    return value.is<Object>() && std::get<ObjectPtr>(value) ? std::get<ObjectPtr>(value).get() : nullptr;
}

std::string join(const std::string& keys, std::string_view key) {
    return keys.empty() ? std::string(key) : keys + "." + std::string(key);
}

bool atOrBelow(std::string_view path, std::string_view branch) {
    return path == branch || (path.starts_with(branch) && path[branch.size()] == '.');
}

bool isWithin(const std::filesystem::path& file, const std::filesystem::path& folder) {
    const auto rel = file.lexically_normal().lexically_relative(folder.lexically_normal());
    return !rel.empty() && !rel.is_absolute() && *rel.begin() != "..";
}

void collectTables(const Object& tree, const std::string& keys, std::unordered_set<std::string>& tables) {
    for (const auto& [key, value] : tree) {
        if (const auto* child = asObject(value)) {
            const auto path = join(keys, key);
            tables.insert(path);
            collectTables(*child, path, tables);
        }
    }
}

double number(const Value& value, const std::string& path) {
    if (value.is<int64_t>()) return double(value.require<int64_t>());
    if (value.is<double>()) return value.require<double>();
    throw Error("'{}' must be numeric", path);
}

template<class Vector>
Value vector(const Value& value, const std::string& path) {
    if (!value.is<Array>()) throw Error("'{}' must be an array", path);
    const auto& array = value.require<Array>();
    Vector result{};
    if (array.size() != std::size_t(result.length())) throw Error("'{}' has the wrong vector size", path);
    for (int i = 0; i < result.length(); ++i) {
        const auto item = number(array[i], path);
        if (!std::isfinite(item) || std::abs(item) > std::numeric_limits<float>::max())
            throw Error("'{}' contains an out-of-range vector element", path);
        result[i] = float(item);
    }
    return result;
}

/// `&name`: a link to another export, not a value of the param's type.
bool isLink(const Value& value) { return value.is<std::string>() && value.get<std::string>().starts_with('&'); }

Value parameter(const Value& supplied, const Value& current, const std::string& path) {
    if (isLink(supplied)) return copy(supplied);
    if (supplied.index() == current.index()) return copy(supplied);
    if (current.is<double>() && supplied.is<int64_t>()) return double(supplied.require<int64_t>());
    if (current.is<int64_t>() && supplied.is<double>()) {
        const auto value = supplied.require<double>();
        if (std::isfinite(value) && std::trunc(value) == value &&
            static_cast<long double>(value) >= std::numeric_limits<int64_t>::min() &&
            static_cast<long double>(value) <= std::numeric_limits<int64_t>::max())
            return int64_t(value);
    }
    if (current.is<glm::vec2>()) return vector<glm::vec2>(supplied, path);
    if (current.is<glm::vec3>()) return vector<glm::vec3>(supplied, path);
    if (current.is<glm::vec4>()) return vector<glm::vec4>(supplied, path);
    throw Error("Parameter '{}' has an incompatible value type", path);
}

const Object* rangeSettings(const Value& value, const Value& current) {
    if (!current.is<double>() && !current.is<int64_t>()) return nullptr;
    const auto* settings = asObject(value);
    return settings && settings->contains("range") ? settings : nullptr;
}

Value rangeSettings(const std::optional<ParamRange>& bounds, const Value* value) {
    Object result{{"range", bounds ? Array{(*bounds)[0], (*bounds)[1]} : Array{}}};
    if (value) result.emplace("value", copy(*value));
    return result;
}

const Object* recordedRange(const Value& value) {
    const auto* settings = asObject(value);
    return settings && settings->contains("range") ? settings : nullptr;
}

std::optional<Value> rangeBoundary(const Value& current, const ParamRange& bounds, const Value& configured) {
    if (current.is<double>())
        return Value{std::clamp(current.get<double>(), bounds[0].get<double>(), bounds[1].get<double>())};
    if (bounds[0].is<int64_t>())
        return Value{std::clamp(current.get<int64_t>(), bounds[0].get<int64_t>(), bounds[1].get<int64_t>())};
    const auto boundary = std::clamp(double(current.get<int64_t>()), bounds[0].get<double>(), bounds[1].get<double>());
    if (std::abs(boundary) < 0x1p53) return Value{int64_t(boundary)};
    // Composition rules present endpoints as doubles. At this size an integer endpoint can round out of range.
    if (configured.is<int64_t>()) return configured;
    return {};
}

template<class T>
bool cell(std::string& bytes, TableType type, const Value& value) {
    if (!type.is<T>()) return false;
    T result{};
    if constexpr (std::is_same_v<T, bool>) {
        if (!value.is<bool>()) throw Error("expected a bool");
        result = value.get<bool>();
    } else if constexpr (std::is_integral_v<T>) {
        if (!value.is<int64_t>()) throw Error("expected an integer");
        const auto number = value.get<int64_t>();
        if (number < int64_t(std::numeric_limits<T>::min()) ||
            (number > 0 && uint64_t(number) > uint64_t(std::numeric_limits<T>::max())))
            throw Error("{} does not fit the column", number);
        result = static_cast<T>(number);
    } else if constexpr (std::is_floating_point_v<T>) {
        if (!value.is<double>() && !value.is<int64_t>()) throw Error("expected a number");
        result = static_cast<T>(value.is<double>() ? value.get<double>() : double(value.get<int64_t>()));
    } else {
        // Text into a fixed char array, with a terminating zero.
        if (!value.is<std::string>()) throw Error("expected a string");
        const auto text = value.get<std::string>();
        if (text.size() >= result.size()) throw Error("'{}' is longer than {} characters", text, result.size() - 1);
        std::copy(text.begin(), text.end(), result.begin());
    }
    bytes.assign(reinterpret_cast<const char*>(&result), sizeof(T));
    return true;
}

/// A color cell from "#RRGGBB", "#RRGGBBAA" or [r, g, b(, a)] in 0..1.
bool colorCell(std::string& bytes, TableType type, const Value& value) {
    if (!type.is<Data::Color>()) return false;
    std::array<uint8_t, 4> channels{255, 255, 255, 255};
    if (value.is<std::string>()) {
        const auto text = value.get<std::string>();
        const auto rgba = Lattice::parseHexColor(text);
        if (!rgba) throw Error("'{}' is not a color: expected #RRGGBB or #RRGGBBAA", text);
        for (size_t i = 0; i < 4; ++i) channels[i] = uint8_t(*rgba >> (24 - 8 * i));
    } else if (value.is<Array>()) {
        const auto& array = value.require<Array>();
        if (array.size() != 3 && array.size() != 4) throw Error("a color has 3 or 4 channels");
        for (size_t i = 0; i < array.size(); ++i) {
            const auto& item = array[i];
            if (!item.is<double>() && !item.is<int64_t>()) throw Error("expected a channel in 0..1");
            const double channel = item.is<double>() ? item.get<double>() : double(item.get<int64_t>());
            if (!(channel >= 0.0 && channel <= 1.0)) throw Error("{} is not a channel in 0..1", channel);
            channels[i] = uint8_t(std::lround(channel * 255.0));
        }
    } else
        throw Error("expected a color: \"#RRGGBB\" or [r, g, b]");
    const Data::Color color{channels[0], channels[1], channels[2], channels[3]};
    bytes.assign(reinterpret_cast<const char*>(&color), sizeof(color));
    return true;
}

/// The bytes of a cell of `type` from a configuration value.
std::string cell(TableType type, const Value& value) {
    std::string bytes;
    if (!(colorCell(bytes, type, value) || cell<float>(bytes, type, value) || cell<double>(bytes, type, value) ||
          cell<bool>(bytes, type, value) || cell<int8_t>(bytes, type, value) || cell<int16_t>(bytes, type, value) ||
          cell<int32_t>(bytes, type, value) || cell<int64_t>(bytes, type, value) || cell<uint8_t>(bytes, type, value) ||
          cell<uint16_t>(bytes, type, value) || cell<uint32_t>(bytes, type, value) ||
          cell<uint64_t>(bytes, type, value) || cell<std::array<char, 8>>(bytes, type, value) ||
          cell<std::array<char, 16>>(bytes, type, value) || cell<std::array<char, 32>>(bytes, type, value)))
        throw Error("a column of '{}' cannot be read from configuration", type.name);
    return bytes;
}

/// A data column names a table column, or the last part of its type name ("Mass" for "ClassicMD::Mass").
bool sameName(std::string_view column, std::string_view data) {
    if (column == data) return true;
    const auto at = column.rfind("::");
    return at != std::string_view::npos && column.substr(at + 2) == data;
}

/**
 * Rows from `{columns, rows}` (the shape a TSV gives) through the plain Table contract. The
 * first data column is the key: a row with that value is updated, others are added. A column
 * the table lacks is an error; a column the data lacks keeps its value.
 */
void fill(Table& table, const Value& data) {
    const auto* object = asObject(data);
    if (!object || !object->contains("columns") || !object->contains("rows") || !object->at("columns").is<Array>() ||
        !object->at("rows").is<Array>())
        throw Error("rows need 'columns' and 'rows' arrays");
    std::vector<size_t> targets;
    std::vector<std::string> names;
    for (const auto& name : object->at("columns").require<Array>()) {
        if (!name.is<std::string>()) throw Error("column names must be strings");
        names.push_back(name.get<std::string>());
        size_t found = table.columns();
        for (size_t index = 0; index < table.columns(); ++index)
            if (sameName(table.column(index).name(), names.back())) found = index;
        if (found == table.columns()) throw Error("the table has no column '{}'", names.back());
        targets.push_back(found);
    }
    if (targets.empty()) return;
    // The rows by key, once per load: then each row of the data is found at once.
    const auto key = table.column(targets.front());
    std::unordered_map<std::string, size_t> rows;
    for (size_t row = 0; row < table.rows(); ++row)
        rows.emplace(std::string(static_cast<const char*>(key.element(row)), key.type().size), row);
    size_t line = 0;
    for (const auto& item : object->at("rows").require<Array>()) {
        ++line;
        if (!item.is<Array>() || item.require<Array>().size() != targets.size())
            throw Error("row {} must have {} values", line, targets.size());
        const auto& values = item.require<Array>();
        try {
            const auto keyBytes = cell(key.type(), values.front());
            auto [found, added] = rows.try_emplace(keyBytes, table.rows());
            if (added) {
                table.addRows(1);
                table.write(targets.front(), found->second, keyBytes.data(), key.type());
            }
            for (size_t index = 1; index < values.size(); ++index) {
                const auto type = table.column(targets[index]).type();
                table.write(targets[index], found->second, cell(type, values[index]).data(), type);
            }
        } catch (const std::exception& error) { throw Error("row {}: {}", line, error.what()); }
    }
}

}

Serializer::Serializer(NodeSystem& nodes, NodeId root, IOSubsystem& io, std::filesystem::path project)
    : nodes_(nodes), root_(root), generation_(nodes.registry.generation(root)), io_(io),
      projectDirectory_(std::move(project)),
      observer_(nodes.exports.observeParameters([this](ExportId id, ParamChange change) { changed(id, change); })),
      builds_(nodes.ops.observeBuilds([this] { built(); })) {
    project_.project = true;
}

Serializer::~Serializer() {
    nodes_.ops.unobserveBuilds(builds_);
    nodes_.exports.unobserveParameters(observer_);
}

void Serializer::changed(ExportId id, ParamChange change) {
    // A value that came by a link is the link's: the layer keeps `&name`.
    if (change == ParamChange::Follow) return;
    if (change == ParamChange::Reset || change == ParamChange::Remove) {
        if (overrides_.erase(id)) ++revision_;
        if (change == ParamChange::Remove) baseline_.erase(id);
        return;
    }
    // A value of the project layer is not the user's: it is not saved.
    if (applyingProject_) return;
    const auto* root = nodes_.registry.get(root_);
    if (!root || root->state != NodeState::Active || nodes_.registry.generation(root_) != generation_) return;
    const auto* entry = nodes_.exports.get(id);
    if (!entry || entry->owner == InvalidNodeId) return;
    // An accessor projects other state. Choices are writeable selections that the profile must remember.
    if (entry->accessor && nodes_.exports.rules(id).choices.empty() && !entry->awaiting && !choices_.contains(id))
        return;
    auto owner = entry->owner;
    while (owner != InvalidNodeId && owner != root_) owner = nodes_.registry.require(owner).parent;
    if (owner != root_) return;
    const auto previous = overrides_.find(id);
    const bool numericRange = change == ParamChange::Range || nodes_.exports.rules(id).min.has_value();
    const auto* recorded = !numericRange || previous == overrides_.end() ? nullptr : recordedRange(previous->second);
    if (change == ParamChange::Range) {
        const auto* value = previous == overrides_.end() ? nullptr : &previous->second;
        if (recorded) value = recorded->contains("value") ? &recorded->at("value") : nullptr;
        overrides_.insert_or_assign(id, rangeSettings(ExportsView{nodes_}.rangeOverride(id), value));
    } else {
        auto value = saved(id);
        if (recorded) value = rangeSettings(ExportsView{nodes_}.rangeOverride(id), &value);
        overrides_.insert_or_assign(id, std::move(value));
    }
    if (!applying_) ++revision_;
}

Value Serializer::saved(ExportId id) const {
    if (const auto* link = ExportsView{nodes_}.link(id)) return Value{"&" + link->name};
    Value value = copy(nodes_.exports.value(id));
    if (isLink(value)) return Value{"\\" + value.get<std::string>()}; // a literal `&`, not a link
    return value;
}

ParamResult Serializer::write(ExportId id, const Value& value) {
    const ExportsView exports{nodes_};
    const auto* settings = asObject(value);
    if (!settings || !settings->contains("range")) return exports.set(nodes_.exports.resolve(id), value);
    const auto current = nodes_.exports.value(id);
    if (!rangeSettings(value, current)) return exports.set(nodes_.exports.resolve(id), value);
    try {
        const auto& bounds = settings->at("range");
        if (!bounds.is<Array>() || settings->size() != (settings->contains("value") ? 2u : 1u))
            return reject(ParamError::Type, "expected a range array and an optional value");
        std::optional<Value> next;
        if (settings->contains("value")) next = parameter(settings->at("value"), current, "value");
        const auto& endpoints = bounds.require<Array>();
        if (endpoints.empty()) return exports.resetRange(id, next);
        if (endpoints.size() != 2) return reject(ParamError::Range, "range requires two endpoints");
        return exports.setRange(
            id, {parameter(endpoints[0], current, "range minimum"), parameter(endpoints[1], current, "range maximum")},
            next);
    } catch (const Error& error) { return reject(ParamError::Type, error.what()); }
}

Serializer::Baseline Serializer::captureBaseline(ExportId id) const {
    const ExportsView exports{nodes_};
    const auto rules = exports.rules(id);
    auto value = saved(id);
    if (!rules.min || !rules.max) return {std::move(value), {}};
    const auto range = exports.rangeOverride(id);
    return {rangeSettings(range, &value), range.value_or(ParamRange{Value{*rules.min}, Value{*rules.max}})};
}

void Serializer::built() {
    if (!loaded_ || applying_) return;
    const auto* root = nodes_.registry.get(root_);
    if (!root || root->state != NodeState::Active || nodes_.registry.generation(root_) != generation_) return;
    auto suppress = nodes_.mutations.suppress();
    const auto since = seen_;
    added_ = false;
    try {
        std::erase_if(choices_, [this](const auto& entry) { return !nodes_.exports.get(entry.first); });
        for (const auto id : nodes_.registry.children(root_)) {
            const auto& node = nodes_.registry.require(id);
            if (node.state == NodeState::Active && packageRoot(node.bp) &&
                nodes_.registry.generation(id) > since.generation)
                startupBranches_.insert_or_assign(id, nodes_.registry.generation(id));
        }
        bindNewFileVariants(since);
        retryWaiting();
        apply(project_, since);
        remember(since.exports);
        apply(user_, since);
        applyInitialFiles();
    } catch (const std::exception& error) { warn(std::format("configuration of new nodes: {}", error.what())); }
    seen_ = {nodes_.registry.lastGeneration(), nodes_.exports.size()};
}

void Serializer::apply(const Layer& layer, Since since, bool deferFiles) {
    if (layer.tree.empty()) return;
    struct Restore {
        bool& project;
        bool& applying;
        bool& deferFiles;
        bool previousProject;
        bool previousDeferFiles;
        ~Restore() {
            project = previousProject;
            applying = false;
            deferFiles = previousDeferFiles;
        }
    } restore{applyingProject_, applying_, deferFiles_, applyingProject_, deferFiles_};
    applyingProject_ = layer.project;
    applying_ = true;
    deferFiles_ = deferFiles;
    std::unordered_map<ExportId, Waiting> links;
    visit(root_, layer.tree, {}, {layer, since, links});
    for (const auto& [id, pending] : links) retry(pending);
}

std::vector<Variants::Root> Serializer::roots() const {
    std::vector<Variants::Root> roots;
    std::error_code error;
    std::vector<std::filesystem::path> packages;
    if (std::filesystem::is_directory(packagesDirectory_, error))
        for (const auto& entry : std::filesystem::directory_iterator(packagesDirectory_, error))
            if (std::filesystem::is_directory(entry.path() / "config", error))
                packages.push_back(entry.path() / "config");
    std::ranges::sort(packages);
    for (auto& folder : packages) roots.push_back({std::move(folder), true});
    roots.push_back({projectDirectory_, false});
    roots.push_back({userConfigDirectory_, false});
    return roots;
}

void Serializer::loadProject() {
    // Absolute: a variant saved later lands in the same folders whatever the current folder is then.
    for (auto* folder : {&packagesDirectory_, &projectDirectory_, &userConfigDirectory_})
        *folder = std::filesystem::absolute(*folder);
    std::vector<std::string> warnings;
    indexVariants(warnings);
    variants_.compose(io_, project_.tree, project_.origins, warnings);
    for (auto& warning : warnings) warn(std::move(warning));
}

void Serializer::indexVariants(std::vector<std::string>& warnings) {
    const auto branch = [this](std::string_view key) {
        return type(key) != InvalidBlueprintId || named(root_, key) != InvalidNodeId;
    };
    const auto files = fileSections();
    variants_.index(roots(), io_, branch, files, warnings);
    for (const auto& [folder, file] : files) {
        if (file.extensions.empty()) continue;
        std::string address;
        for (const auto& key : file.keys) address = join(address, key);
        if (auto* section = variants_.find(address); section && section->resource)
            choice(nodes_.registry.require(file.receiver).parent, address, file.receiver);
    }
}

Variants::FileSections Serializer::fileSections() {
    Variants::FileSections sections;
    const auto type = nodes_.blueprints.find<FileVariants>();
    if (type == InvalidBlueprintId) return sections;
    for (const auto id : nodes_.query.collect(root_, type)) {
        const auto* receiver = static_cast<const FileVariants*>(nodes_.query.resolve(id, type));
        const auto owner = nodes_.registry.require(id).parent;
        if (!receiver || owner == InvalidNodeId || receiver->name.empty() || receiver->extensions.empty()) continue;
        std::vector<std::string> keys{receiver->name};
        for (auto node = owner; node != root_; node = nodes_.registry.require(node).parent) {
            auto [type, name] = key(node);
            if (!name.empty()) keys.push_back(std::move(name));
            if (!type.empty()) keys.push_back(std::move(type));
        }
        std::ranges::reverse(keys);
        std::string address;
        for (const auto& key : keys) address = join(address, key);
        const auto folder = Variants::folder(address);
        const auto [section, added] =
            sections.try_emplace(folder, Variants::FileSection{std::move(keys), receiver->extensions, id});
        if (!added) {
            warn(std::format("file variants of '{}': more than one receiver for '{}'", address, folder));
            section->second.extensions.clear();
        }
    }
    return sections;
}

void Serializer::choice(NodeId owner, const std::string& path, NodeId receiver) {
    // Named after the section: `[Theme]` — `theme`, `[ClassicMD]` — `classicmd`, `[Theme.palette]` — `palette`.
    const auto& keys = variants_.find(path)->keys;
    std::string name = keys.back();
    if (receiver == InvalidNodeId)
        std::ranges::transform(name, name.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    // A child's section is chosen on its parent, next to the other choices there, as a slot is.
    const auto parent = nodes_.registry.require(owner).parent;
    const auto holder = receiver == InvalidNodeId && keys.size() > 1 && parent != InvalidNodeId ? parent : owner;
    const Choice binding{path, owner, nodes_.registry.generation(owner), receiver,
                         receiver == InvalidNodeId ? 0 : nodes_.registry.generation(receiver)};
    if (const auto existing = nodes_.exports.find(holder, name); existing != InvalidExportId) {
        const auto registered = choices_.find(existing);
        if (registered != choices_.end() && registered->second.path == path)
            registered->second = binding;
        else if (warned_.insert("choice of " + path).second)
            warn(std::format("'{}' has variants, but its node has a param '{}' of its own: no choice", path, name));
        return;
    }
    const auto id = nodes_.exports.accessor<std::string>(
        holder, name,
        [this, path] {
            const auto* section = variants_.find(path);
            return section ? section->chosen : std::string{};
        },
        [this, holder, name, path](const std::string& value) {
            const auto registered = choices_.find(nodes_.exports.find(holder, name));
            if (registered != choices_.end() && registered->second.receiver != InvalidNodeId)
                return chooseFile(registered->second, value);
            return choose(path, value);
        },
        [this, path] { return variants_.options(path); });
    choices_.emplace(id, binding);
}

ParamResult Serializer::choose(const std::string& path, const std::string& name) {
    auto* section = variants_.find(path);
    if (!section || section->resource) return reject(ParamError::Invalid, "the section is gone");
    const auto next = std::ranges::find(section->sources, name, &Variants::Source::name);
    if (next == section->sources.end())
        return reject(ParamError::Choice, std::format("no variant '{}'", name), 0, 0, variants_.options(path));
    if (section->chosen == name) return {};
    const auto previous = *std::ranges::find(section->sources, section->chosen, &Variants::Source::name);
    std::vector<std::string> kept;
    auto values = variants_.change(io_, *section, previous, *next, kept);
    if (!values) return reject(ParamError::Invalid, std::format("cannot read '{}' in {}", path, next->shown));

    section->chosen = name;
    std::vector<std::string> warnings;
    Layer selected{{}, {}, true};
    variants_.compose(io_, selected.tree, selected.origins, warnings);
    section->chosen = previous.name;
    std::unordered_set<std::string> tables;
    collectTables(selected.tree, {}, tables);
    if (!tables.contains(path))
        return reject(ParamError::Invalid, std::format("cannot read '{}' in {}", path, next->shown));

    std::erase_if(projectInstances_, [&](const auto& entry) {
        const auto& [id, instance] = entry;
        return !nodes_.registry.get(id) || nodes_.registry.generation(id) != instance.generation;
    });
    std::vector<NodeId> removed;
    for (const auto& [id, instance] : projectInstances_) {
        if (!atOrBelow(instance.path, path)) continue;
        const auto state = nodes_.registry.require(id).state;
        if (tables.contains(instance.path)) {
            if (state == NodeState::Retiring)
                return reject(ParamError::Invalid, std::format("'{}' is still retiring; try again", instance.path));
        } else if (state == NodeState::Active) {
            removed.push_back(id);
        }
    }
    auto suppress = nodes_.mutations.suppress();
    section->chosen = name;
    project_ = std::move(selected);
    for (const auto id : removed) {
        const auto* node = nodes_.registry.get(id);
        if (!node || node->state != NodeState::Active) continue;
        const auto removedPath = projectInstances_.at(id).path;
        std::erase_if(kept,
                      [&](const auto& key) { return atOrBelow(key, removedPath) || atOrBelow(removedPath, key); });
        try {
            nodes_.ops.retireBranch(id);
        } catch (const std::exception& error) {
            warnings.push_back(std::format("retiring '{}': {}", removedPath, error.what()));
        }
    }
    for (auto& warning : warnings) warn(std::move(warning));
    // The variant as the project layer, the user's values of the section over it.
    const auto nest = [&](Object inner) {
        for (auto key = section->keys.rbegin(); key != section->keys.rend(); ++key)
            inner = Object{{*key, Value{std::make_shared<Object>(std::move(inner))}}};
        return inner;
    };
    restoreProjectRanges(sectionNodes(path));
    applyVariant(nest(std::move(*values)), tables, kept);
    for (const auto& key : kept)
        warn(std::format("'{}' of the variant '{}' has no default: it keeps its value", key, previous.name));
    // What the configuration gives the section now; the user's values below its nodes again, over the variant.
    const auto owners = sectionNodes(path);
    remember(0, &owners);
    ++baselines_;
    std::vector<std::pair<ExportId, Value>> mine;
    for (const auto& [id, value] : overrides_)
        if (!choices_.contains(id) && below(id, owners)) mine.emplace_back(id, value);
    const bool wasApplying = std::exchange(applying_, true);
    for (const auto& [id, value] : mine) (void)write(id, value);
    applying_ = wasApplying;
    return {};
}

FileVariants* Serializer::fileReceiver(const Choice& choice) const {
    const auto* entry = nodes_.registry.get(choice.receiver);
    if (!entry || entry->state != NodeState::Active ||
        nodes_.registry.generation(choice.receiver) != choice.receiverGeneration)
        return nullptr;
    return static_cast<FileVariants*>(nodes_.query.resolve(choice.receiver, nodes_.blueprints.find<FileVariants>()));
}

ParamResult Serializer::chooseFile(const Choice& choice, const std::string& name, bool reload) {
    auto* section = variants_.find(choice.path);
    auto* receiver = fileReceiver(choice);
    if (!section || !section->resource || !receiver)
        return reject(ParamError::Invalid, "file variant receiver has expired");
    const auto source = std::ranges::find(section->sources, name, &Variants::Source::name);
    if (source == section->sources.end())
        return reject(ParamError::Choice, std::format("no variant '{}'", name), 0, 0, variants_.options(choice.path));
    if (!deferFiles_ && (reload || receiver->selected() != source->file)) {
        std::optional<Lattice::Mutations::SuppressScope> suppress;
        if (!reload) suppress.emplace(nodes_.mutations.suppress());
        if (auto result = receiver->select(source->file); !result) return result;
    }
    section->chosen = source->name;
    return {};
}

void Serializer::applyInitialFiles() {
    for (const auto& [id, choice] : choices_) {
        if (choice.receiver == InvalidNodeId) continue;
        const auto* receiver = fileReceiver(choice);
        const auto* section = variants_.find(choice.path);
        if (!receiver || !section || !receiver->selected().empty()) continue;
        if (auto result = chooseFile(choice, section->chosen); !result)
            warn(std::format("'{}' variant '{}' not applied: {}", choice.path, section->chosen,
                             result.rejection().message));
    }
}

void Serializer::bindNewFileVariants(Since since) {
    const auto files = fileSections();
    bool needsReindex = false;
    for (const auto& [folder, file] : files) {
        if (file.extensions.empty()) continue;
        if (nodes_.registry.generation(file.receiver) <= since.generation) continue;
        std::string address;
        for (const auto& key : file.keys) address = join(address, key);
        if (auto* section = variants_.find(address); section && section->resource)
            choice(nodes_.registry.require(file.receiver).parent, address, file.receiver);
        else
            needsReindex = true;
    }
    if (needsReindex) {
        std::vector<std::string> warnings;
        indexVariants(warnings);
        for (auto& warning : warnings) warn(std::move(warning));
    }
}

void Serializer::restoreProjectRanges(const std::unordered_set<NodeId>& owners) {
    struct Restore {
        bool& project;
        bool previous;
        ~Restore() { project = previous; }
    } restore{applyingProject_, std::exchange(applyingProject_, true)};
    std::vector<std::pair<ExportId, Value>> configured;
    for (const auto& [id, value] : overrides_) {
        if (!nodes_.exports.rules(id).min || !recordedRange(value) || !below(id, owners)) continue;
        if (const auto base = baseline_.find(id); base != baseline_.end())
            configured.emplace_back(id, base->second.setting);
    }
    for (const auto& [id, value] : configured)
        if (nodes_.exports.get(id))
            if (const auto result = write(id, value); !result)
                warn(std::format("range of parameter #{} not restored: {}", id, result.rejection().message));
}

void Serializer::applyVariant(const Object& tree, const std::unordered_set<std::string>& projectTables,
                              std::vector<std::string>& kept) {
    struct Restore {
        bool& project;
        bool& applying;
        bool wasProject, wasApplying;
        ~Restore() {
            project = wasProject;
            applying = wasApplying;
        }
    } restore{applyingProject_, applying_, applyingProject_, applying_};
    applyingProject_ = true;
    applying_ = true;
    std::unordered_map<ExportId, Waiting> links;
    visit(root_, tree, {}, {project_, {}, links, &projectTables, &kept});
    for (const auto& [id, pending] : links) retry(pending);
}

bool Serializer::declared(NodeId owner) const {
    const auto found = declarations_.find(owner);
    return found != declarations_.end() && found->second == nodes_.registry.generation(owner);
}

std::string Serializer::typeName(BlueprintId type) const {
    const auto& blueprint = nodes_.blueprints.require(type);
    const auto shortName = blueprint.shortName();
    return this->type(shortName) == type ? shortName : blueprint.name;
}

std::pair<std::string, std::string> Serializer::key(NodeId owner) const {
    const auto& node = nodes_.registry.require(owner);
    // A child built from an implementation is written by it: that is what builds it again.
    const auto source = node.kind == NodeKind::Object && node.choice != InvalidBlueprintId ? node.choice : node.bp;
    const auto* blueprint = nodes_.blueprints.get(source);
    const std::string label = blueprint ? typeName(source) : "";
    // A composition boundary carries its type so a missing branch can be rebuilt.
    if (blueprint && blueprint->meta.compose) return {label, node.name};
    // Built from the catalog at runtime: under the name that finds its implementation again.
    if (node.kind == NodeKind::Object && node.choice != InvalidBlueprintId) {
        const auto api = typeName(node.bp);
        return {buildable(node.bp, api) == node.choice ? api : label, node.name};
    }
    if (!node.name.empty() && nodes_.exports.find(node.parent, node.name) == InvalidExportId) {
        size_t matches = 0;
        for (auto id : nodes_.registry.children(node.parent))
            if (nodes_.registry.require(id).name == node.name) ++matches;
        if (matches == 1 && type(node.name) == InvalidBlueprintId) return {"", node.name};
    }
    return {label, node.name};
}

Object Serializer::layer(NodeId owner) {
    if (nodes_.registry.require(owner).state != NodeState::Active) return {};
    Object result;
    std::unordered_map<std::string, std::vector<std::string>> childNames;
    for (const auto& [id, value] : overrides_) {
        const auto* entry = nodes_.exports.get(id);
        if (entry && entry->owner == owner) result.emplace(entry->name, copy(value));
    }
    for (auto id : nodes_.registry.children(owner)) {
        const auto& node = nodes_.registry.require(id);
        if (node.state != NodeState::Active) continue;
        auto config = layer(id);
        // A table the user layer filled is written as it was given: `data = "file.tsv"`.
        const auto written = tables_.find(id);
        const bool filled = written != tables_.end() && written->second.first == nodes_.registry.generation(id);
        if (config.empty() && !declared(id) && !filled) continue;
        Value entry = filled && config.empty() ? copy(written->second.second) : Value{std::move(config)};
        // A slot under its choice: `slot.Implementation.param`, or the params alone when the
        // choice was not made explicitly.
        if (node.kind == NodeKind::Slot) {
            if (const auto choice = nodes_.exports.find(owner, node.name); choice != InvalidExportId) {
                const auto found = result.find(node.name);
                if (found != result.end() && found->second.is<std::string>()) {
                    const auto implementation = found->second.require<std::string>();
                    found->second = Object{{implementation, std::move(entry)}};
                } else if (found == result.end())
                    result.emplace(node.name, std::move(entry));
                else
                    throw Error("Slot '{}' collides with its choice", node.name);
                continue;
            }
        }
        const auto [type, name] = key(id);
        if (type.empty() || name.empty()) {
            const auto& key = type.empty() ? name : type;
            if (!result.emplace(key, std::move(entry)).second)
                throw Error("Configuration key '{}' collides with another child or parameter", key);
            continue;
        }
        auto [group, created] = result.try_emplace(type, Object{});
        if (!asObject(group->second)) throw Error("Configuration key '{}' collides with a parameter", type);
        if (!std::get<ObjectPtr>(group->second)->emplace(name, std::move(entry)).second)
            throw Error("Configuration key '{}.{}' is not unique", type, name);
        childNames[type].push_back(name);
    }
    for (const auto& [type, names] : childNames) {
        if (names.size() < 2) continue;
        auto& value = result.at(type);
        const auto& children = value.require<Object>();
        if (!std::ranges::all_of(children, [](const auto& child) { return asObject(child.second); })) continue;
        Array ordered;
        ordered.reserve(names.size());
        for (const auto& name : names) ordered.emplace_back(Object{{name, children.at(name)}});
        value = std::move(ordered);
    }
    return result;
}

void Serializer::remember(ExportId since, const std::unordered_set<NodeId>* owners) {
    for (ExportId id = since; id < nodes_.exports.size(); ++id) {
        const auto* entry = nodes_.exports.get(id);
        if (!entry || entry->owner == InvalidNodeId || entry->kind != ExportKind::Param) continue;
        if (!below(id, owners ? *owners : std::unordered_set<NodeId>{root_})) continue;
        try {
            baseline_.insert_or_assign(id, captureBaseline(id));
        } catch (const std::exception&) {} // unreadable: no way back to it
    }
}

std::unordered_set<NodeId> Serializer::sectionNodes(const std::string& path) const {
    std::unordered_set<NodeId> owners;
    for (const auto& [id, chosen] : choices_)
        if (const auto* entry = nodes_.exports.get(id);
            chosen.path == path && entry && entry->owner != InvalidNodeId && nodes_.registry.get(chosen.node) &&
            nodes_.registry.require(chosen.node).state == NodeState::Active &&
            nodes_.registry.generation(chosen.node) == chosen.generation)
            owners.insert(chosen.node);
    return owners;
}

bool Serializer::below(ExportId id, const std::unordered_set<NodeId>& owners) const {
    const auto* entry = nodes_.exports.get(id);
    if (!entry) return false;
    for (auto owner = entry->owner; owner != InvalidNodeId; owner = nodes_.registry.require(owner).parent)
        if (owners.contains(owner)) return true;
    return false;
}

Object Serializer::overrides() const {
    Object params, ranges;
    std::vector<ExportId> modified;
    for (const auto& [id, value] : overrides_) {
        const auto base = baseline_.find(id);
        const auto* entry = nodes_.exports.get(id);
        if (base == baseline_.end() || !entry || entry->owner == InvalidNodeId) continue;
        // The configuration's own value written again is no change of the user's.
        const bool numericRange = nodes_.exports.rules(id).min.has_value();
        const auto* baselineRange = numericRange ? recordedRange(base->second.setting) : nullptr;
        const auto& baselineValue = baselineRange ? baselineRange->at("value") : base->second.setting;
        const auto* range = numericRange ? recordedRange(value) : nullptr;
        const auto* userValue = range ? (range->contains("value") ? &range->at("value") : nullptr) : &value;
        const auto baselineBounds = baselineRange ? baselineRange->at("range") : Value{Array{}};
        const bool valueChanged = userValue && userValue->toString() != baselineValue.toString();
        const bool rangeChanged = range && range->at("range").toString() != baselineBounds.toString();
        if (valueChanged) params.emplace(std::to_string(id), copy(baselineValue));
        if (rangeChanged) ranges.emplace(std::to_string(id), copy(baselineBounds));
        if (valueChanged || rangeChanged) modified.push_back(id);
    }

    std::unordered_map<NodeId, int64_t> counts;
    const auto addAncestors = [&](NodeId start, int64_t delta) {
        for (auto owner = start; owner != InvalidNodeId; owner = nodes_.registry.require(owner).parent)
            counts[owner] += delta;
    };
    for (const auto id : modified)
        if (!choices_.contains(id)) addAncestors(nodes_.exports.get(id)->owner, 1);

    Object sections;
    std::unordered_map<NodeId, std::vector<Object>> nodeTargets;
    for (const auto& [choice, section] : choices_) {
        if (section.receiver != InvalidNodeId) {
            const auto* receiver = fileReceiver(section);
            const auto* selected = variants_.find(section.path);
            if (!receiver || !receiver->editable() || !selected) continue;
            const auto id = std::to_string(choice);
            params.erase(id);
            const auto count = receiver->changes();
            if (count > 0) {
                params.emplace(id, selected->chosen);
                sections.emplace(std::to_string(section.node), Object{{"path", section.path}, {"count", count}});
                addAncestors(section.node, count);
            }
            const std::string ext =
                std::ranges::contains(receiver->extensions, ".toml") ? ".toml" : receiver->extensions.front();
            Array exts;
            for (const auto& item : receiver->extensions) exts.emplace_back(item);
            const auto defaultPath =
                (std::filesystem::path("user/config") / Variants::folder(section.path) / ("custom" + ext))
                    .generic_string();
            nodeTargets[section.node].push_back(Object{{"section", section.path},
                                                       {"name", receiver->name},
                                                       {"resource", true},
                                                       {"count", count},
                                                       {"defaultPath", defaultPath},
                                                       {"extensions", std::move(exts)}});
            continue;
        }
        const auto* entry = nodes_.exports.get(choice);
        const auto* selected = variants_.find(section.path);
        if (!entry || entry->owner == InvalidNodeId || !nodes_.registry.get(section.node) || !selected) continue;
        const std::unordered_set<NodeId> node{section.node};
        int64_t count = 0;
        for (const auto param : modified)
            if (!choices_.contains(param) && below(param, node)) ++count;
        if (count) sections.emplace(std::to_string(section.node), Object{{"path", section.path}, {"count", count}});
        const auto defaultPath =
            (std::filesystem::path("user/config") / Variants::folder(section.path) / "custom.toml").generic_string();
        nodeTargets[section.node].push_back(Object{{"section", section.path},
                                                   {"name", selected->keys.back()},
                                                   {"resource", false},
                                                   {"count", count},
                                                   {"defaultPath", defaultPath},
                                                   {"extensions", Array{".toml", ".yaml", ".json"}}});
    }

    Object modifiedCounts;
    for (const auto& [nodeId, count] : counts)
        if (count > 0) modifiedCounts.emplace(std::to_string(nodeId), count);
    Object targets;
    for (auto& [nodeId, list] : nodeTargets) {
        std::ranges::sort(list, {}, [](const Object& item) { return item.at("name").get<std::string>(); });
        Array entries;
        entries.reserve(list.size());
        for (auto& item : list) entries.emplace_back(std::move(item));
        targets.emplace(std::to_string(nodeId), std::move(entries));
    }
    return Object{{"params", std::move(params)},
                  {"ranges", std::move(ranges)},
                  {"sections", std::move(sections)},
                  {"modified", std::move(modifiedCounts)},
                  {"targets", std::move(targets)}};
}

void Serializer::revert(int64_t id) {
    checkRoot();
    auto group = nodes_.mutations.group("revert", "param");
    const auto param = ExportId(id);
    if (const auto found = choices_.find(param); found != choices_.end()) {
        const auto* receiver = fileReceiver(found->second);
        if (receiver && receiver->editable()) {
            const auto* section = variants_.find(found->second.path);
            if (!section) throw Error("'{}' has no selected file", found->second.path);
            if (const auto result = chooseFile(found->second, section->chosen, true); !result)
                throw Error("'{}' could not be reloaded: {}", found->second.path, result.rejection().message);
            ++baselines_;
            return;
        }
    }
    const auto base = baseline_.find(param);
    const auto user = overrides_.find(param);
    if (base == baseline_.end() || user == overrides_.end()) return;
    const bool numericRange = nodes_.exports.rules(param).min.has_value();
    const auto* range = numericRange ? recordedRange(user->second) : nullptr;
    if (range && !range->contains("value")) return;
    const auto* baselineRange = numericRange ? recordedRange(base->second.setting) : nullptr;
    const Value configured = copy(baselineRange ? baselineRange->at("value") : base->second.setting);
    std::optional<Value> remaining;
    if (range) remaining = Object{{"range", copy(range->at("range"))}};
    const auto name = nodes_.exports.get(param)->name;
    if (const auto result = writeConfigured(param, configured); !result)
        throw Error("'{}' does not take its configured value: {}", name, result.rejection().message);
    if (const auto* entry = nodes_.exports.get(param); !entry || entry->owner == InvalidNodeId) return;
    if (remaining) {
        overrides_.insert_or_assign(param, std::move(*remaining));
        ++revision_;
    } else {
        nodes_.exports.reset(param);
    }
}

void Serializer::revertRange(int64_t id) {
    checkRoot();
    auto group = nodes_.mutations.group("revertRange", "param");
    const auto param = ExportId(id);
    const auto base = baseline_.find(param);
    const auto user = overrides_.find(param);
    if (base == baseline_.end() || user == overrides_.end() || !nodes_.exports.rules(param).min) return;
    const auto* range = recordedRange(user->second);
    if (!range) return;
    const auto* baselineRange = recordedRange(base->second.setting);
    if (!baselineRange || !base->second.bounds) return;
    const auto name = nodes_.exports.get(param)->name;
    const auto bounds = *base->second.bounds;
    const Value defaultValue = copy(baselineRange->at("value"));
    Object configured{{"range", copy(baselineRange->at("range"))}};
    std::optional<Value> remaining;
    if (range->contains("value")) remaining = copy(range->at("value"));

    auto result = writeConfigured(param, Value{configured});
    if (!result && result.rejection().code == ParamError::Range && !ExportsView{nodes_}.link(param)) {
        const auto current = nodes_.exports.value(param);
        if (const auto boundary = rangeBoundary(current, bounds, defaultValue)) {
            configured.emplace("value", *boundary);
            result = writeConfigured(param, Value{configured});
        }
    }
    if (!result) throw Error("'{}' does not take its configured range: {}", name, result.rejection().message);
    if (const auto* entry = nodes_.exports.get(param); !entry || entry->owner == InvalidNodeId) return;
    if (configured.contains("value")) remaining = saved(param);
    if (remaining)
        overrides_.insert_or_assign(param, std::move(*remaining));
    else
        overrides_.erase(param);
    ++revision_;
}

ParamResult Serializer::writeConfigured(ExportId id, const Value& value) {
    struct Restore {
        bool& project;
        bool previous;
        ~Restore() { project = previous; }
    } restore{applyingProject_, std::exchange(applyingProject_, true)};
    return write(id, value);
}

Document Serializer::captureResource(const std::string& path, bool requireToml) const {
    const auto binding = std::ranges::find_if(choices_, [&](const auto& entry) { return entry.second.path == path; });
    const auto* receiver = binding == choices_.end() ? nullptr : fileReceiver(binding->second);
    if (!receiver || !receiver->editable() || (requireToml && !std::ranges::contains(receiver->extensions, ".toml")))
        throw Error("'{}' cannot capture file variants", path);
    return receiver->capture();
}

void Serializer::reindexVariants() {
    std::map<std::string, std::string> kept;
    for (const auto& [where, known] : variants_.sections()) kept.emplace(where, known.chosen);
    std::vector<std::string> warnings;
    indexVariants(warnings);
    for (const auto& [where, choice] : kept)
        if (auto* known = variants_.find(where); known && std::ranges::contains(variants_.options(where), choice))
            known->chosen = choice;
    for (auto& warning : warnings) warn(std::move(warning));
}

void Serializer::applySavedVariant(const std::string& path, const std::string& name, bool resource,
                                   const std::vector<ExportId>& mine) {
    // Choose it as the user would: the choice is the user's, the values are the variant's now.
    for (const auto& [choice, chosenPath] : choices_)
        if (chosenPath.path == path) {
            const auto* section = variants_.find(path);
            const auto alreadyChosen = section && section->chosen == name;
            if (alreadyChosen && !resource) break;
            const auto result = alreadyChosen ? chooseFile(chosenPath, name, true) : write(choice, Value{name});
            if (!result) throw Error("'{}' not chosen: {}", name, result.rejection().message);
            break;
        }
    for (const auto id : mine) {
        if (overrides_.erase(id)) ++revision_;
        if (nodes_.exports.get(id)) baseline_.insert_or_assign(id, captureBaseline(id));
    }
    ++baselines_;
}

void Serializer::saveVariant(std::string path, std::string name) {
    checkRoot();
    auto* section = variants_.find(path);
    if (!section) throw Error("'{}' is no section with variants", path);
    if (name.empty() ||
        !std::ranges::all_of(name, [](unsigned char c) { return std::isalnum(c) || c == '-' || c == '_'; }))
        throw Error("'{}' is no name for a variant: letters, digits, '-' and '_'", name);
    const auto file = userConfigDirectory_ / Variants::folder(path) / (name + ".toml");
    if (const auto same = std::ranges::find(section->sources, name, &Variants::Source::name);
        same != section->sources.end() && same->file != file)
        throw Error("'{}' is a variant of {} already", name, same->shown);

    // Self-contained: every value of the section as it is now, the user's ones included — the file needs no default
    // under it and can be given to someone else.
    std::vector<ExportId> mine;
    Document document;
    const auto resource = section->resource;
    if (resource) {
        document = captureResource(path, true);
    } else {
        const auto owners = sectionNodes(path);
        if (owners.empty()) throw Error("'{}' has no node to save", path);
        for (const auto& [id, value] : overrides_)
            if (!choices_.contains(id) && below(id, owners)) mine.push_back(id);
        Object tree;
        for (const auto owner : owners)
            for (auto& [key, value] : snapshot(owner)) tree.insert_or_assign(key, std::move(value));
        for (auto key = section->keys.rbegin(); key != section->keys.rend(); ++key)
            tree = Object{{*key, Value{std::make_shared<Object>(std::move(tree))}}};
        document = Document{std::move(tree)};
    }
    std::filesystem::create_directories(file.parent_path());
    io_.write(file, document);

    reindexVariants();
    applySavedVariant(path, name, resource, mine);
}

std::vector<std::string> Serializer::nodeKeys(NodeId target) const {
    std::vector<std::string> keys;
    for (auto node = target; node != InvalidNodeId && node != root_; node = nodes_.registry.require(node).parent) {
        const auto& entry = nodes_.registry.require(node);
        if (entry.kind == NodeKind::Slot) {
            if (entry.choice != InvalidBlueprintId) keys.push_back(typeName(entry.choice));
            if (!entry.name.empty()) keys.push_back(entry.name);
            continue;
        }
        auto [type, name] = key(node);
        if (!name.empty()) keys.push_back(std::move(name));
        if (!type.empty()) keys.push_back(std::move(type));
    }
    std::ranges::reverse(keys);
    return keys;
}

void Serializer::saveConfig(int64_t nodeId, std::string path, std::optional<std::string> section) {
    checkRoot();
    if (path.empty()) throw Error("Save path cannot be empty");
    const auto output = std::filesystem::absolute(std::filesystem::path(path)).lexically_normal();
    const auto target = NodeId(nodeId);
    const auto* entry = nodes_.registry.get(target);
    if (!entry || entry->state != NodeState::Active) throw Error("Node #{} is not active", nodeId);

    const auto userRoot = std::filesystem::absolute(userConfigDirectory_).lexically_normal();
    const auto writeOutput = [&](const Document& document) {
        if (!output.parent_path().empty()) std::filesystem::create_directories(output.parent_path());
        io_.write(output, document);
    };

    const auto* known = section ? variants_.find(*section) : nullptr;
    if (section && !known) throw Error("'{}' is no section with variants", *section);
    if (known && known->resource) {
        writeOutput(captureResource(*section, false));
        if (!isWithin(output, userRoot)) return;
        reindexVariants();
        if (const auto* updated = variants_.find(*section)) {
            const auto found = std::ranges::find_if(
                updated->sources, [&](const Variants::Source& src) { return src.file.lexically_normal() == output; });
            if (found != updated->sources.end()) applySavedVariant(*section, found->name, true, {});
        }
        return;
    }

    if (target == root_) {
        Object tree = snapshot(root_, true);
        writeOutput(Document{Object{{"Lattice", Value{std::make_shared<Object>(std::move(tree))}}}});
        return;
    }

    const auto keys = known ? known->keys : nodeKeys(target);
    if (keys.empty()) throw Error("Node #{} has no configuration path", nodeId);
    const auto owners = known ? sectionNodes(*section) : std::unordered_set<NodeId>{target};
    const auto& trackedOwners = owners.empty() ? std::unordered_set<NodeId>{target} : owners;
    std::vector<ExportId> mine;
    for (const auto& [id, value] : overrides_)
        if (!choices_.contains(id) && below(id, trackedOwners)) mine.push_back(id);

    Object tree;
    if (known) {
        for (const auto owner : trackedOwners)
            for (auto& [k, val] : snapshot(owner, false)) tree.insert_or_assign(k, std::move(val));
    } else {
        tree = snapshot(target, true);
    }
    for (auto key = keys.rbegin(); key != keys.rend(); ++key)
        tree = Object{{*key, Value{std::make_shared<Object>(std::move(tree))}}};
    writeOutput(Document{std::move(tree)});

    if (!isWithin(output, userRoot)) return;
    reindexVariants();
    std::string dottedPath;
    if (section)
        dottedPath = *section;
    else
        for (const auto& k : keys) dottedPath = join(dottedPath, k);
    if (const auto* updated = variants_.find(dottedPath)) {
        const auto found = std::ranges::find_if(
            updated->sources, [&](const Variants::Source& src) { return src.file.lexically_normal() == output; });
        if (found != updated->sources.end()) {
            if (variants_.options(dottedPath).size() > 1) choice(target, dottedPath);
            applySavedVariant(dottedPath, found->name, false, mine);
        }
    }
}

Object Serializer::snapshot(NodeId owner, bool includeResourceChoices) const {
    Object result;
    for (const auto id : nodes_.exports.owned(owner)) {
        const auto* entry = nodes_.exports.get(id);
        if (!entry || entry->kind != ExportKind::Param) continue;
        const auto choiceEntry = choices_.find(id);
        if (choiceEntry != choices_.end()) {
            if (!includeResourceChoices || choiceEntry->second.receiver == InvalidNodeId) continue;
        } else if (entry->accessor && nodes_.exports.rules(id).choices.empty()) {
            continue;
        }
        try {
            result.insert_or_assign(entry->name, captureBaseline(id).setting);
        } catch (const std::exception&) {} // unreadable: not saved
    }
    const auto fvType = nodes_.blueprints.find<FileVariants>();
    for (const auto child : nodes_.registry.children(owner)) {
        const auto& node = nodes_.registry.require(child);
        if (node.state != NodeState::Active) continue;
        if (fvType != InvalidBlueprintId && isType(child, fvType)) continue;
        auto inner = snapshot(child, includeResourceChoices);
        const auto written = tables_.find(child);
        const bool filled = written != tables_.end() && written->second.first == nodes_.registry.generation(child);
        const auto instance = projectInstances_.find(child);
        const bool isProjectInstance = instance != projectInstances_.end() && !node.name.empty() &&
                                       instance->second.generation == nodes_.registry.generation(child);
        if (inner.empty() && !isProjectInstance && !declared(child) && !filled) continue;
        Value entry = filled && inner.empty() ? copy(written->second.second) : Value{std::move(inner)};
        if (node.kind == NodeKind::Slot) {
            if (nodes_.exports.find(owner, node.name) != InvalidExportId) {
                const auto found = result.find(node.name);
                if (found != result.end() && found->second.is<std::string>()) {
                    const auto implementation = found->second.require<std::string>();
                    found->second = Object{{implementation, std::move(entry)}};
                } else if (found == result.end()) {
                    result.emplace(node.name, std::move(entry));
                }
                continue;
            }
        }
        if (isProjectInstance) {
            auto [group, created] = result.try_emplace(instance->second.type, Object{});
            if (asObject(group->second))
                std::get<ObjectPtr>(group->second)->insert_or_assign(node.name, std::move(entry));
            continue;
        }
        const auto [type, name] = key(child);
        if (type.empty() && name.empty()) continue;
        if (type.empty() || name.empty()) {
            const auto& k = type.empty() ? name : type;
            result.try_emplace(k, std::move(entry));
            continue;
        }
        auto [group, created] = result.try_emplace(type, Object{});
        if (asObject(group->second)) std::get<ObjectPtr>(group->second)->try_emplace(name, std::move(entry));
    }
    return result;
}

void Serializer::warn(std::string text) {
    // Configuration applies again to every new node: a skipped key is reported once.
    if (!warned_.insert(text).second) return;
    Logger::warning("Serializer", "{}", text);
    warnings_.push_back(std::move(text));
}

void Serializer::checkRoot() const {
    const auto* node = nodes_.registry.get(root_);
    if (!node || node->state != NodeState::Active || nodes_.registry.generation(root_) != generation_)
        throw Error("Configuration root has expired or is retiring");
}

void Serializer::load(std::optional<std::string> path) {
    checkRoot();
    auto suppress = nodes_.mutations.suppress();
    warnings_.clear();
    warned_.clear();
    waiting_.clear();
    added_ = false;
    if (!loaded_) {
        startupBranches_.clear();
        for (const auto id : nodes_.registry.children(root_)) {
            const auto& node = nodes_.registry.require(id);
            if (node.state == NodeState::Active && packageRoot(node.bp))
                startupBranches_.emplace(id, nodes_.registry.generation(id));
        }
    }
    if (!path && !loaded_) {
        loadProject();
        loaded_ = true;
        // Resolve the user's saved selection before handing any default file to its loader.
        apply(project_, {}, true);
        remember(0);
    }
    loaded_ = true;
    const std::filesystem::path input =
        path ? std::filesystem::path(*path) : (document_ ? path_ : std::filesystem::path("user/runtime.yaml"));
    // A first launch has no saved user layer yet. Explicitly requested or
    // previously selected missing files still report normal IO errors.
    if (!path && !document_ && !std::filesystem::exists(input)) {
        applyInitialFiles();
        path_ = input;
        document_.emplace();
        seen_ = {nodes_.registry.lastGeneration(), nodes_.exports.size()};
        return;
    }
    Document document;
    try {
        document = io_.read(input);
        auto* section = document.get("Lattice");
        if (!section) throw Error("'{}' has no [Lattice] section", input.string());
        if (!asObject(*section)) throw Error("'Lattice' must be a table");
        user_ = {copy(*section).get<Object>(), {}, false};
    } catch (...) {
        applyInitialFiles();
        throw;
    }
    inactivePackages_.clear();
    for (const auto& [where, line] : document.locations)
        if (where.starts_with("Lattice.")) user_.origins.emplace(where.substr(8), input.string() + ":" + line);
    apply(user_, {});
    applyInitialFiles();
    seen_ = {nodes_.registry.lastGeneration(), nodes_.exports.size()};
    path_ = input;
    document.root().erase("Lattice"); // Retain only unrelated sections; the layer owns explicit values.
    document_ = std::move(document);
}

std::string Serializer::status() const {
    checkRoot();
    if (!document_) return "Configuration has not been loaded";
    return std::format("Config: {} ({} overrides)", path_.string(), overrides_.size());
}

void Serializer::save(std::optional<std::string> path) {
    checkRoot();
    const std::filesystem::path output =
        path ? std::filesystem::path(*path) : (document_ ? path_ : std::filesystem::path("user/runtime.yaml"));
    auto value = document_ ? copy(Value{document_->root()}) : Value{Object{}};
    Document document{value.get<Object>()};
    auto settings = layer(root_);
    for (const auto& [name, inactive] : inactivePackages_) {
        const auto [entry, inserted] = settings.try_emplace(name, copy(inactive));
        if (!inserted && asObject(entry->second))
            for (const auto& [key, value] : inactive.require<Object>())
                std::get<ObjectPtr>(entry->second)->try_emplace(key, copy(value));
    }
    document.root().insert_or_assign("Lattice", std::move(settings));
    if (!output.parent_path().empty()) std::filesystem::create_directories(output.parent_path());
    io_.write(output, document);
    path_ = output;
    document.root().erase("Lattice"); // Retain only unrelated sections; the layer owns explicit values.
    document_ = std::move(document);
}

// Resolution

NodeId Serializer::named(NodeId parent, std::string_view name) const {
    NodeId found = InvalidNodeId;
    for (auto id : nodes_.registry.children(parent)) {
        if (nodes_.registry.require(id).name != name) continue;
        if (found != InvalidNodeId) throw Error("Two children are named '{}'", name);
        found = id;
    }
    return found;
}

BlueprintId Serializer::type(std::string_view name) const {
    // Profiles written by the first version of ParamSettings used the Editors package id.
    if (name == "Editors" && nodes_.blueprints.find("ParamSettings") != InvalidBlueprintId) name = "ParamSettings";
    if (name == "Editors::Editor" && nodes_.blueprints.find("ParamSettings::Editor") != InvalidBlueprintId)
        name = "ParamSettings::Editor";
    const auto exact = nodes_.blueprints.find(name);
    return exact != InvalidBlueprintId ? exact : nodes_.blueprints.resolve(name);
}

bool Serializer::isType(NodeId node, BlueprintId type) const {
    const auto& entry = nodes_.registry.require(node);
    // By the node or by its object: a child built from an implementation is the type it built.
    return entry.bp == type || nodes_.blueprints.isA(entry.bp, type) || entry.choice == type ||
           (entry.object.bp != InvalidBlueprintId &&
            (entry.object.bp == type || nodes_.blueprints.isA(entry.object.bp, type)));
}

BlueprintId Serializer::buildable(BlueprintId type, std::string_view key) const {
    const auto composes = [&](BlueprintId id) {
        const auto* blueprint = nodes_.blueprints.get(id);
        return blueprint && (blueprint->meta.compose || blueprint->meta.composeSlot);
    };
    if (composes(type)) return type;
    BlueprintId found = InvalidBlueprintId;
    for (BlueprintId id = 0; id < nodes_.blueprints.size(); ++id) {
        const auto* blueprint = nodes_.blueprints.get(id);
        if (!blueprint || !blueprint->meta.composeSlot || (blueprint->name != key && blueprint->shortName() != key))
            continue;
        if (found != InvalidBlueprintId) return InvalidBlueprintId;
        found = id;
    }
    return found;
}

bool Serializer::branchOfPackage(BlueprintId id) const {
    const auto* blueprint = nodes_.blueprints.get(id);
    return blueprint && blueprint->meta.compose && !blueprint->meta.composeSlot;
}

bool Serializer::packageRoot(BlueprintId id) const {
    const auto* blueprint = nodes_.blueprints.get(id);
    return blueprint && std::ranges::any_of(packageCatalogs(), [&](const auto& package) {
               return package.packageId == blueprint->name && std::ranges::contains(package.provided, id);
           });
}

bool Serializer::startupBranch(NodeId id) const {
    const auto found = startupBranches_.find(id);
    return found != startupBranches_.end() && found->second == nodes_.registry.generation(id);
}

bool Serializer::member(const std::vector<NodeId>& instances, std::string_view key) const {
    const auto keyType = type(key);
    for (auto instance : instances) {
        if (nodes_.exports.find(instance, key) != InvalidExportId || named(instance, key) != InvalidNodeId) return true;
        if (keyType != InvalidBlueprintId)
            for (auto child : nodes_.registry.children(instance))
                if (isType(child, keyType)) return true;
        // A catalog type names children to build, even before the first of them exists.
        if (keyType != InvalidBlueprintId && buildable(keyType, key) != InvalidBlueprintId) return true;
    }
    return false;
}

Table* Serializer::table(NodeId node) const {
    const auto api = nodes_.blueprints.find<Table>();
    return api == InvalidBlueprintId ? nullptr : static_cast<Table*>(nodes_.factory.resolve(node, api));
}

bool Serializer::value(NodeId node, const Value& supplied, const std::string& keys, const Scope& scope) {
    auto* target = table(node);
    if (!target) return false;
    // Rows in place are a table none of whose keys is a param or a child of the node.
    if (const auto* data = asObject(supplied))
        for (const auto& [key, item] : *data)
            if (member({node}, key)) return false;
    if (!fresh(node, scope)) return true;
    std::vector<Value> sources;
    if (supplied.is<Array>())
        for (const auto& item : supplied.require<Array>()) sources.push_back(item);
    else
        sources.push_back(supplied);
    for (const auto& source : sources) {
        Value data = source;
        try {
            if (source.is<std::string>()) {
                auto document = io_.read(source.get<std::string>());
                // A file of one section (a TSV gives `[Section]`) holds the data in it.
                const auto& root = document.root();
                data = root.size() == 1 && asObject(root.begin()->second) ? copy(root.begin()->second)
                                                                          : Value{copy(Value{root})};
            }
            fill(*target, data);
        } catch (const std::exception& error) {
            warn(std::format("'{}' not loaded{}: {}", keys, where(scope, keys), error.what()));
        }
    }
    // The user layer keeps what was written — the path, not the rows read from it.
    if (!scope.layer.project)
        tables_.insert_or_assign(node, std::pair{nodes_.registry.generation(node), copy(supplied)});
    return true;
}

bool Serializer::fresh(NodeId node, const Scope& scope) const {
    return nodes_.registry.generation(node) > scope.since.generation;
}

std::string Serializer::where(const Scope& scope, const std::string& keys) const {
    const auto found = scope.layer.origins.find(keys);
    return found == scope.layer.origins.end() ? std::string{} : " (" + found->second + ")";
}

// Application

void Serializer::visit(NodeId owner, const Object& config, const std::string& keys, const Scope& scope) {
    if (const auto* section = keys.empty() ? nullptr : variants_.find(keys);
        section && !section->resource && section->sources.size() > 1)
        choice(owner, keys);
    std::vector<std::string> others;
    std::vector<std::string> late;
    std::vector<std::pair<std::string, ExportId>> choices;
    // Exported names first: an Object-valued parameter is still one parameter. A choice
    // (a slot, a Context role) waits for the children: what it names may be one of them.
    // A choice with no candidates yet looks like a plain param; refused as "not a
    // candidate", it waits too.
    for (const auto& [name, value] : config) {
        if (const auto id = nodes_.exports.find(owner, name); id != InvalidExportId) {
            // Restore the project section before applying user values to its children.
            const auto choice = choices_.find(id);
            if (!scope.layer.project && !asObject(value) && choice != choices_.end() &&
                choice->second.receiver == InvalidNodeId) {
                param(owner, id, name, value, keys, scope);
            } else if (nodes_.exports.rules(id).choices.empty()) {
                deferChoice_ = true;
                choiceDeferred_ = false;
                param(owner, id, name, value, keys, scope);
                deferChoice_ = false;
                if (choiceDeferred_) choices.emplace_back(name, id);
            } else
                choices.emplace_back(name, id);
        } else
            others.push_back(name);
    }
    std::ranges::sort(others);
    for (const auto& name : others) {
        const auto path = join(keys, name);
        const auto& item = config.at(name);
        const auto* branch = asObject(item);
        if (const auto child = named(owner, name); child != InvalidNodeId) {
            if (owner == root_ && packageRoot(nodes_.registry.require(child).bp) && !startupBranch(child)) {
                if (!scope.layer.project && scope.since.generation == 0 && branch)
                    inactivePackages_.insert_or_assign(name, copy(item));
                continue;
            }
            if (nodes_.registry.require(child).state == NodeState::Active && value(child, item, path, scope)) continue;
            if (!branch) {
                warn(std::format("'{}' is a branch, not a value{}: skipped", path, where(scope, path)));
                continue;
            }
            if (nodes_.registry.require(child).state != NodeState::Active) continue;
            visit(child, *branch, path, scope);
            continue;
        }
        const auto childType = type(name);
        if (childType != InvalidBlueprintId && !branch) {
            bool taken = false;
            for (auto id : nodes_.registry.children(owner))
                if (nodes_.registry.require(id).state == NodeState::Active && isType(id, childType))
                    taken = value(id, item, path, scope) || taken;
            if (taken) continue;
            if (!scope.layer.project && item.is<Array>() && buildable(childType, name) != InvalidBlueprintId) {
                Object children;
                std::vector<std::string> order;
                for (const auto& declared : item.require<Array>()) {
                    const auto* entry = asObject(declared);
                    if (!entry || entry->size() != 1) break;
                    const auto& [key, fields] = *entry->begin();
                    if (key.empty() || !asObject(fields) || !children.emplace(key, fields).second) break;
                    order.push_back(key);
                }
                if (!order.empty() && order.size() == item.require<Array>().size()) {
                    instances(owner, childType, name, children, path, scope, order);
                    continue;
                }
            }
        }
        if (childType == InvalidBlueprintId || !branch) {
            late.push_back(name);
            continue;
        }
        instances(owner, childType, name, *branch, path, scope);
    }
    // A choice among children (cameras of a scene) appears with its second candidate, built just above.
    for (const auto& name : late)
        if (const auto id = nodes_.exports.find(owner, name); id != InvalidExportId)
            choices.emplace_back(name, id);
        else
            warn(std::format("'{}' names no parameter, branch or type{}: skipped", join(keys, name),
                             where(scope, join(keys, name))));
    for (const auto& [name, id] : choices) param(owner, id, name, config.at(name), keys, scope);
}

void Serializer::param(NodeId owner, ExportId id, const std::string& name, const Value& supplied,
                       const std::string& keys, const Scope& scope) {
    const auto path = join(keys, name);
    if (nodes_.exports.get(id)->kind != ExportKind::Param) {
        warn(std::format("'{}' is an action, not a parameter{}: skipped", path, where(scope, path)));
        return;
    }
    const auto* branch = asObject(supplied);
    if (branch && branch->contains("range") && nodes_.exports.rules(id).min) {
        if (id >= scope.since.exports) assign(id, supplied, path, scope);
        return;
    }
    // The choice of a child's variants takes a name; a table under its key is the child's, whatever its keys are (a
    // color `light` is no variant `light`).
    if (branch && choices_.contains(id)) {
        if (const auto child = named(owner, name);
            child != InvalidNodeId && nodes_.registry.require(child).state == NodeState::Active)
            visit(child, *branch, path, scope);
        return;
    }
    const auto choices = branch ? nodes_.exports.rules(id).choices : std::vector<Value>{};
    if (!branch || choices.empty()) {
        if (id >= scope.since.exports) assign(id, supplied, path, scope);
        return;
    }
    // A slot: `slot.Implementation.param` chooses and configures; other keys configure
    // whatever implementation is on the slot.
    std::string chosen;
    Object common;
    const auto isChoice = [&](const std::string& key) {
        return std::ranges::any_of(
            choices, [&](const Value& choice) { return choice.is<std::string>() && choice.get<std::string>() == key; });
    };
    for (const auto& [key, item] : *branch) {
        if (isChoice(key)) {
            if (!chosen.empty()) {
                warn(std::format("'{}' chooses both {} and {}{}: {} is kept", path, chosen, key, where(scope, path),
                                 chosen));
                continue;
            }
            chosen = key;
        } else
            common.emplace(key, item);
    }
    if (!chosen.empty() && id >= scope.since.exports) assign(id, Value{chosen}, path, scope);
    const auto slot = named(owner, name);
    if (slot == InvalidNodeId || nodes_.registry.require(slot).state != NodeState::Active) return;
    if (!common.empty()) visit(slot, common, path, scope);
    // The chosen implementation is built at the next maintain; its params apply then.
    if (!chosen.empty() && nodes_.exports.value(id).get<std::string>() == chosen)
        if (const auto* own = asObject(branch->at(chosen))) visit(slot, *own, join(path, chosen), scope);
}

void Serializer::assign(ExportId id, const Value& value, const std::string& path, const Scope& scope) {
    // A value that does not fit is skipped: the param keeps its value, the launch goes on.
    Value converted;
    try {
        const auto current = nodes_.exports.value(id);
        converted = rangeSettings(value, current) ? value : parameter(value, current, path);
    } catch (const Error& error) {
        warn(std::format("{}{}; not applied", error.what(), where(scope, path)));
        return;
    }
    const auto result = write(id, converted);
    if (result) {
        scope.links.erase(id);
        // Setting an Object replaces the whole value, including omitted keys inside it.
        if (scope.keptVariantKeys && converted.is<Object>())
            std::erase_if(*scope.keptVariantKeys, [&](const auto& key) { return key != path && atOrBelow(key, path); });
        return;
    }
    // The link's target can be declared after this instance in the same layer.
    if (result.rejection().code == ParamError::Link) {
        scope.links.insert_or_assign(id, Waiting{id, std::move(converted), path, where(scope, path)});
        return;
    }
    if (result.rejection().code == ParamError::Choice && deferChoice_) {
        choiceDeferred_ = true;
        return;
    }
    if (result.rejection().code == ParamError::Choice && added_) {
        waiting_.push_back({id, std::move(converted), path, where(scope, path)});
        return;
    }
    warn(std::format("'{}' not applied{}: {}", path, where(scope, path), result.rejection().message));
}

void Serializer::retry(const Waiting& waiting) {
    if (!nodes_.exports.get(waiting.id)) return;
    if (const auto result = write(waiting.id, waiting.value); !result)
        warn(std::format("'{}' not applied{}: {}", waiting.path, waiting.where, result.rejection().message));
}

void Serializer::retryWaiting() {
    for (const auto& waiting : std::exchange(waiting_, {})) retry(waiting);
}

NodeId Serializer::addInstance(NodeId owner, BlueprintId type, std::string_view name, bool project) {
    const auto since = nodes_.exports.size();
    const auto instance = nodes_.builder.add(owner, type, name);
    added_ = true;
    // During application the build observer is suspended. Capture defaults before the user layer writes them.
    if (!project) remember(since);
    return instance;
}

void Serializer::instances(NodeId owner, BlueprintId type, std::string_view key, const Object& config,
                           const std::string& keys, const Scope& scope, std::span<const std::string> order) {
    const bool startupPackage = owner == root_ && packageRoot(type);
    const bool retainInactive = !scope.layer.project && scope.since.generation == 0;
    std::vector<NodeId> all;
    for (auto id : nodes_.registry.children(owner))
        if (nodes_.registry.require(id).state == NodeState::Active && isType(id, type) &&
            (!startupPackage || startupBranch(id)))
            all.push_back(id);
    if (startupPackage && all.empty()) {
        if (retainInactive) inactivePackages_.insert_or_assign(std::string(key), copy(Value{config}));
        return;
    }
    // The user layer restores a missing unnamed branch: `Type` with its values and no instance.
    const auto build = buildable(type, key);
    const auto unnamed = [&]() -> bool {
        if (scope.layer.project || build == InvalidBlueprintId || !fresh(owner, scope)) return false;
        try {
            const auto instance = addInstance(owner, build, "", false);
            declarations_.insert_or_assign(instance, nodes_.registry.generation(instance));
        } catch (const std::exception& error) {
            warn(std::format("'{}' was not built{}: {}", keys, where(scope, keys), error.what()));
            return false;
        }
        instances(owner, type, key, config, keys, scope);
        return true;
    };
    // A named instance table takes precedence over an equally named child of an instance.
    // Other keys can configure a member common to the instances.
    Object common;
    std::vector<std::string> names(order.begin(), order.end());
    if (order.empty()) {
        for (const auto& [key, value] : config) {
            const auto existing = [&](NodeId id) { return nodes_.registry.require(id).name == key; };
            if (asObject(value) && (std::ranges::any_of(all, existing) || !member(all, key)))
                names.push_back(key);
            else
                common.emplace(key, value);
        }
        std::ranges::sort(names);
    }
    // A branch of a package comes from [Startup]: with none started, the project layer has nothing to configure and
    // builds nothing, not even one to try whether a key names an instance.
    if (all.empty() && scope.layer.project && branchOfPackage(build)) {
        if (!names.empty())
            warn(std::format("'{}' is a key of every {} and no instance exists to take it{}: skipped",
                             join(keys, names.front()), key, where(scope, join(keys, names.front()))));
        return;
    }
    if (all.empty() && names.empty() && !common.empty() && unnamed()) return;
    for (auto instance : all)
        if (!common.empty() && !value(instance, Value{config}, keys, scope)) visit(instance, common, keys, scope);
    std::vector<NodeId> created;
    for (const auto& name : names) {
        const auto path = join(keys, name);
        const auto& value = config.at(name);
        // With no instance to tell a common key from a name at first, the first one built
        // decides for the rest: a key it has is common to all.
        if (order.empty() && all.empty() && !created.empty() && member(created, name)) {
            common.emplace(name, value);
            for (auto instance : created) visit(instance, Object{{name, value}}, keys, scope);
            continue;
        }
        NodeId instance = InvalidNodeId;
        for (auto id : all)
            if (nodes_.registry.require(id).name == name) instance = id;
        if (instance == InvalidNodeId) {
            if (startupPackage) {
                if (retainInactive) {
                    auto& held = inactivePackages_.try_emplace(std::string(key), Object{}).first->second;
                    std::get<ObjectPtr>(held)->insert_or_assign(name, copy(value));
                }
                continue;
            }
            // Only where the parent is new (or at load): a removed instance stays removed.
            if (!fresh(owner, scope)) continue;
            if (scope.projectTables && !scope.projectTables->contains(path)) continue;
            if (build == InvalidBlueprintId) {
                warn(std::format("'{}': '{}' cannot be built from configuration{}", path, key, where(scope, path)));
                continue;
            }
            try {
                instance = addInstance(owner, build, name, scope.layer.project);
            } catch (const std::exception& error) {
                warn(std::format("'{}' was not built{}: {}", path, where(scope, path), error.what()));
                continue;
            }
            // The first instance built may show that its own name was a common key.
            if (order.empty() && all.empty() && created.empty() && member({instance}, name)) {
                nodes_.ops.destroyBranch(instance);
                if (unnamed()) return;
                warn(std::format("'{}' is a key of every {} and no instance exists to take it{}: skipped", path, key,
                                 where(scope, path)));
                return;
            }
            created.push_back(instance);
            const auto generation = nodes_.registry.generation(instance);
            if (scope.layer.project)
                projectInstances_.insert_or_assign(instance, ProjectInstance{generation, path, std::string(key)});
            else
                declarations_.insert_or_assign(instance, generation);
            if (!common.empty()) visit(instance, common, keys, scope);
        }
        if (const auto* own = asObject(value)) visit(instance, *own, path, scope);
    }
    if (!order.empty() && !scope.since.generation && !all.empty()) {
        auto before = InvalidNodeId;
        for (const auto& name : order | std::views::reverse) {
            const auto matches = [&](NodeId id) { return nodes_.registry.require(id).name == name; };
            const auto existing = std::ranges::find_if(all, matches);
            const auto added = std::ranges::find_if(created, matches);
            const auto id = existing != all.end() ? *existing : added != created.end() ? *added : InvalidNodeId;
            if (id == InvalidNodeId) continue;
            if (before != InvalidNodeId) nodes_.builder.move(id, owner, before);
            before = id;
        }
    }
}
}
