#include "Serializer.hpp"
#include <Lattice/kernel/NodeViews.hpp>
#include <lattice-logger/Logger.hpp>
#include <data/Color.hpp>
#include <algorithm>
#include <cctype>
#include <array>
#include <cmath>
#include <limits>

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
        const auto digit = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        if (!text.starts_with('#') || (text.size() != 7 && text.size() != 9))
            throw Error("'{}' is not a color: expected #RRGGBB or #RRGGBBAA", text);
        for (size_t i = 0; i + 1 < text.size(); i += 2) {
            const int high = digit(text[i + 1]), low = i + 2 < text.size() ? digit(text[i + 2]) : -1;
            if (high < 0 || low < 0) throw Error("'{}' is not a color: expected hex digits", text);
            channels[i / 2] = uint8_t(high * 16 + low);
        }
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
    if (change != ParamChange::Set && change != ParamChange::Link) {
        if (overrides_.erase(id)) ++revision_;
        return;
    }
    // A value of the project layer is not the user's: it is not saved.
    if (applyingProject_) return;
    const auto* root = nodes_.registry.get(root_);
    if (!root || root->state != NodeState::Active || nodes_.registry.generation(root_) != generation_) return;
    const auto* entry = nodes_.exports.get(id);
    if (!entry || entry->owner == InvalidNodeId) return;
    auto owner = entry->owner;
    while (owner != InvalidNodeId && owner != root_) owner = nodes_.registry.require(owner).parent;
    if (owner != root_) return;
    overrides_.insert_or_assign(id, saved(id));
    if (!applying_) ++revision_;
}

Value Serializer::saved(ExportId id) const {
    if (const auto* link = ExportsView{nodes_}.link(id)) return Value{"&" + link->name};
    Value value = copy(nodes_.exports.value(id));
    if (isLink(value)) return Value{"\\" + value.get<std::string>()}; // a literal `&`, not a link
    return value;
}

ParamResult Serializer::write(ExportId id, const Value& value) {
    return ExportsView{nodes_}.set(nodes_.exports.resolve(id), value);
}

void Serializer::built() {
    if (!loaded_ || applying_) return;
    const auto* root = nodes_.registry.get(root_);
    if (!root || root->state != NodeState::Active || nodes_.registry.generation(root_) != generation_) return;
    const auto since = seen_;
    added_ = false;
    try {
        retryWaiting();
        apply(project_, since);
        remember(since.exports);
        apply(user_, since);
    } catch (const std::exception& error) { warn(std::format("configuration of new nodes: {}", error.what())); }
    seen_ = {nodes_.registry.lastGeneration(), nodes_.exports.size()};
}

void Serializer::apply(const Layer& layer, Since since) {
    if (layer.tree.empty()) return;
    struct Restore {
        bool& project;
        bool& applying;
        bool previous;
        ~Restore() {
            project = previous;
            applying = false;
        }
    } restore{applyingProject_, applying_, applyingProject_};
    applyingProject_ = layer.project;
    applying_ = true;
    visit(root_, layer.tree, {}, {layer, since});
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
    const auto branch = [this](std::string_view key) {
        return type(key) != InvalidBlueprintId || named(root_, key) != InvalidNodeId;
    };
    variants_.index(roots(), io_, branch, warnings);
    variants_.compose(io_, project_.tree, project_.origins, warnings);
    for (auto& warning : warnings) warn(std::move(warning));
}

void Serializer::choice(NodeId owner, const std::string& path) {
    // Named after the section: `[Theme]` — `theme`, `[ClassicMD]` — `classicmd`, `[Theme.palette]` — `palette`.
    const auto& keys = variants_.find(path)->keys;
    std::string name = keys.back();
    std::ranges::transform(name, name.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    // A child's section is chosen on its parent, next to the other choices there, as a slot is.
    const auto parent = nodes_.registry.require(owner).parent;
    const auto holder = keys.size() > 1 && parent != InvalidNodeId ? parent : owner;
    if (const auto existing = nodes_.exports.find(holder, name); existing != InvalidExportId) {
        if (!choices_.contains(existing) && warned_.insert("choice of " + path).second)
            warn(std::format("'{}' has variants, but its node has a param '{}' of its own: no choice", path, name));
        return;
    }
    const auto id = nodes_.exports.accessor<std::string>(
        holder, name,
        [this, path] {
            const auto* section = variants_.find(path);
            return section ? section->chosen : std::string{};
        },
        [this, path](const std::string& name) { return choose(path, name); },
        [this, path] { return variants_.options(path); });
    choices_.emplace(id, Choice{path, owner});
}

ParamResult Serializer::choose(const std::string& path, const std::string& name) {
    auto* section = variants_.find(path);
    if (!section) return reject(ParamError::Invalid, "the section is gone");
    const auto next = std::ranges::find(section->sources, name, &Variants::Source::name);
    if (next == section->sources.end())
        return reject(ParamError::Choice, std::format("no variant '{}'", name), 0, 0, variants_.options(path));
    if (section->chosen == name) return {};
    const auto previous = *std::ranges::find(section->sources, section->chosen, &Variants::Source::name);
    section->chosen = name;
    std::vector<std::string> warnings;
    variants_.compose(io_, project_.tree, project_.origins, warnings);
    std::vector<std::string> kept;
    auto values = variants_.change(io_, *section, previous, *next, kept);
    for (const auto& key : kept)
        warnings.push_back(
            std::format("'{}' of the variant '{}' has no default: it keeps its value", key, previous.name));
    for (auto& warning : warnings) warn(std::move(warning));
    // The variant as the project layer, the user's values of the section over it.
    const auto nest = [&](Object inner) {
        for (auto key = section->keys.rbegin(); key != section->keys.rend(); ++key)
            inner = Object{{*key, Value{std::make_shared<Object>(std::move(inner))}}};
        return inner;
    };
    applyTree(nest(std::move(values)), true);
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

void Serializer::applyTree(const Object& tree, bool project) {
    struct Restore {
        bool& project;
        bool& applying;
        bool wasProject, wasApplying;
        ~Restore() {
            project = wasProject;
            applying = wasApplying;
        }
    } restore{applyingProject_, applying_, applyingProject_, applying_};
    applyingProject_ = project;
    applying_ = true;
    visit(root_, tree, {}, {project ? project_ : user_, {}});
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
    }
    return result;
}

void Serializer::remember(ExportId since, const std::unordered_set<NodeId>* owners) {
    for (ExportId id = since; id < nodes_.exports.size(); ++id) {
        const auto* entry = nodes_.exports.get(id);
        if (!entry || entry->owner == InvalidNodeId || entry->kind != ExportKind::Param) continue;
        if (!below(id, owners ? *owners : std::unordered_set<NodeId>{root_})) continue;
        try {
            baseline_.insert_or_assign(id, saved(id));
        } catch (const std::exception&) {} // unreadable: no way back to it
    }
}

std::unordered_set<NodeId> Serializer::sectionNodes(const std::string& path) const {
    std::unordered_set<NodeId> owners;
    for (const auto& [id, chosen] : choices_)
        if (const auto* entry = nodes_.exports.get(id);
            chosen.path == path && entry && entry->owner != InvalidNodeId && nodes_.registry.get(chosen.node))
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
    Object params;
    for (const auto& [id, value] : overrides_) {
        const auto base = baseline_.find(id);
        const auto* entry = nodes_.exports.get(id);
        if (base == baseline_.end() || !entry || entry->owner == InvalidNodeId) continue;
        // The configuration's own value written again is no change of the user's.
        if (value.toString() == base->second.toString()) continue;
        params.emplace(std::to_string(id), copy(base->second));
    }
    Object sections;
    for (const auto& [choice, section] : choices_) {
        const auto* entry = nodes_.exports.get(choice);
        if (!entry || entry->owner == InvalidNodeId || !nodes_.registry.get(section.node)) continue;
        const std::unordered_set<NodeId> node{section.node};
        int64_t count = 0;
        for (const auto& [id, value] : params)
            if (const auto param = ExportId(std::stoul(id)); !choices_.contains(param) && below(param, node)) ++count;
        if (count) sections.emplace(std::to_string(section.node), Object{{"path", section.path}, {"count", count}});
    }
    return Object{{"params", std::move(params)}, {"sections", std::move(sections)}};
}

void Serializer::revert(int64_t id) {
    checkRoot();
    const auto param = ExportId(id);
    const auto base = baseline_.find(param);
    if (!overrides_.contains(param) || base == baseline_.end()) return;
    {
        // The configuration's value: not the user's, the override is dropped below.
        struct Restore {
            bool& project;
            bool previous;
            ~Restore() { project = previous; }
        } restore{applyingProject_, std::exchange(applyingProject_, true)};
        if (const auto result = write(param, base->second); !result)
            throw Error("'{}' does not take its configured value: {}", nodes_.exports.get(param)->name,
                        result.rejection().message);
    }
    nodes_.exports.reset(param);
}

void Serializer::saveVariant(std::string path, std::string name) {
    checkRoot();
    auto* section = variants_.find(path);
    if (!section) throw Error("'{}' is no section with variants", path);
    if (name.empty() ||
        !std::ranges::all_of(name, [](unsigned char c) { return std::isalnum(c) || c == '-' || c == '_'; }))
        throw Error("'{}' is no name for a variant: letters, digits, '-' and '_'", name);
    const auto file = (userConfigDirectory_ / [&] {
        std::string folder = path;
        std::ranges::replace(folder, '.', '/');
        std::ranges::transform(folder, folder.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        return folder;
    }() / (name + ".toml"));
    if (const auto same = std::ranges::find(section->sources, name, &Variants::Source::name);
        same != section->sources.end() && same->file != file)
        throw Error("'{}' is a variant of {} already", name, same->shown);

    // Self-contained: every value of the section as it is now, the user's ones included — the file needs no default
    // under it and can be given to someone else.
    const auto owners = sectionNodes(path);
    if (owners.empty()) throw Error("'{}' has no node to save", path);
    std::vector<ExportId> mine;
    for (const auto& [id, value] : overrides_)
        if (!choices_.contains(id) && below(id, owners)) mine.push_back(id);
    Object values;
    for (const auto owner : owners)
        for (auto& [key, value] : snapshot(owner)) values.insert_or_assign(key, std::move(value));
    Object tree = std::move(values);
    for (auto key = section->keys.rbegin(); key != section->keys.rend(); ++key)
        tree = Object{{*key, Value{std::make_shared<Object>(std::move(tree))}}};
    std::filesystem::create_directories(file.parent_path());
    io_.write(file, Document{std::move(tree)});

    // The new file among the variants, every choice kept.
    std::map<std::string, std::string> kept;
    for (const auto& [where, known] : variants_.sections()) kept.emplace(where, known.chosen);
    std::vector<std::string> warnings;
    const auto branch = [this](std::string_view key) {
        return type(key) != InvalidBlueprintId || named(root_, key) != InvalidNodeId;
    };
    variants_.index(roots(), io_, branch, warnings);
    for (const auto& [where, choice] : kept)
        if (auto* known = variants_.find(where); known && std::ranges::contains(variants_.options(where), choice))
            known->chosen = choice;
    for (auto& warning : warnings) warn(std::move(warning));

    // Choose it as the user would: the choice is the user's, the values are the variant's now.
    for (const auto& [choice, chosenPath] : choices_)
        if (chosenPath.path == path) {
            // Saved again under the chosen name: its values are already applied.
            if (variants_.find(path)->chosen == name) break;
            if (const auto result = write(choice, Value{name}); !result)
                throw Error("'{}' not chosen: {}", name, result.rejection().message);
            break;
        }
    for (const auto id : mine) {
        if (overrides_.erase(id)) ++revision_;
        if (nodes_.exports.get(id)) baseline_.insert_or_assign(id, saved(id));
    }
    ++baselines_;
}

Object Serializer::snapshot(NodeId owner) const {
    Object result;
    for (const auto id : nodes_.exports.owned(owner)) {
        const auto* entry = nodes_.exports.get(id);
        if (!entry || entry->kind != ExportKind::Param || entry->accessor && choices_.contains(id)) continue;
        try {
            result.insert_or_assign(entry->name, saved(id));
        } catch (const std::exception&) {} // unreadable: not saved
    }
    for (const auto child : nodes_.registry.children(owner))
        if (const auto& node = nodes_.registry.require(child); node.state == NodeState::Active && !node.name.empty())
            if (auto inner = snapshot(child); !inner.empty()) result.insert_or_assign(node.name, std::move(inner));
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
    warnings_.clear();
    warned_.clear();
    waiting_.clear();
    added_ = false;
    if (!path && !loaded_) {
        loadProject();
        loaded_ = true;
        apply(project_, {});
        remember(0);
    }
    loaded_ = true;
    const std::filesystem::path input =
        path ? std::filesystem::path(*path) : (document_ ? path_ : std::filesystem::path("user/runtime.yaml"));
    // A first launch has no saved user layer yet. Explicitly requested or
    // previously selected missing files still report normal IO errors.
    if (!path && !document_ && !std::filesystem::exists(input)) {
        path_ = input;
        document_.emplace();
        seen_ = {nodes_.registry.lastGeneration(), nodes_.exports.size()};
        return;
    }
    auto document = io_.read(input);
    auto* section = document.get("Lattice");
    if (!section) throw Error("'{}' has no [Lattice] section", input.string());
    const auto* tree = asObject(*section);
    if (!tree) throw Error("'Lattice' must be a table");
    user_ = {copy(*section).get<Object>(), {}, false};
    for (const auto& [where, line] : document.locations)
        if (where.starts_with("Lattice.")) user_.origins.emplace(where.substr(8), input.string() + ":" + line);
    apply(user_, {});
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
    document.root().insert_or_assign("Lattice", layer(root_));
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
    if (const auto* section = keys.empty() ? nullptr : variants_.find(keys); section && section->sources.size() > 1)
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
            if (nodes_.exports.rules(id).choices.empty()) {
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
        converted = parameter(value, nodes_.exports.value(id), path);
    } catch (const Error& error) {
        warn(std::format("{}{}; not applied", error.what(), where(scope, path)));
        return;
    }
    if (const auto result = write(id, converted); !result) {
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
}

void Serializer::retryWaiting() {
    for (auto& waiting : std::exchange(waiting_, {})) {
        if (!nodes_.exports.get(waiting.id)) continue;
        if (const auto result = write(waiting.id, waiting.value); !result)
            warn(std::format("'{}' not applied{}: {}", waiting.path, waiting.where, result.rejection().message));
    }
}

void Serializer::instances(NodeId owner, BlueprintId type, std::string_view key, const Object& config,
                           const std::string& keys, const Scope& scope) {
    const auto existing = [&] {
        std::vector<NodeId> result;
        for (auto id : nodes_.registry.children(owner))
            if (nodes_.registry.require(id).state == NodeState::Active && isType(id, type)) result.push_back(id);
        return result;
    };
    auto all = existing();
    // The user layer restores a missing unnamed branch: `Type` with its values and no instance.
    const auto build = buildable(type, key);
    const auto unnamed = [&]() -> bool {
        if (scope.layer.project || build == InvalidBlueprintId || !fresh(owner, scope)) return false;
        try {
            const auto instance = nodes_.builder.add(owner, build, "");
            added_ = true;
            declarations_.insert_or_assign(instance, nodes_.registry.generation(instance));
        } catch (const std::exception& error) {
            warn(std::format("'{}' was not built{}: {}", keys, where(scope, keys), error.what()));
            return false;
        }
        instances(owner, type, key, config, keys, scope);
        return true;
    };
    // A key under a type is common to every instance when an instance has it (a param, a
    // child, a type among its children); a table that none has names an instance.
    Object common;
    std::vector<std::string> names;
    for (const auto& [key, value] : config) {
        if (asObject(value) && !member(all, key))
            names.push_back(key);
        else
            common.emplace(key, value);
    }
    std::ranges::sort(names);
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
        if (all.empty() && !created.empty() && member(created, name)) {
            common.emplace(name, value);
            for (auto instance : created) visit(instance, Object{{name, value}}, keys, scope);
            continue;
        }
        NodeId instance = InvalidNodeId;
        for (auto id : all)
            if (nodes_.registry.require(id).name == name) instance = id;
        if (instance == InvalidNodeId) {
            // Only where the parent is new (or at load): a removed instance stays removed.
            if (!fresh(owner, scope)) continue;
            if (build == InvalidBlueprintId) {
                warn(std::format("'{}': '{}' cannot be built from configuration{}", path, key, where(scope, path)));
                continue;
            }
            try {
                instance = nodes_.builder.add(owner, build, name);
                added_ = true;
            } catch (const std::exception& error) {
                warn(std::format("'{}' was not built{}: {}", path, where(scope, path), error.what()));
                continue;
            }
            // The first instance built may show that its own name was a common key.
            if (all.empty() && created.empty() && member({instance}, name)) {
                nodes_.ops.destroyBranch(instance);
                if (unnamed()) return;
                warn(std::format("'{}' is a key of every {} and no instance exists to take it{}: skipped", path, key,
                                 where(scope, path)));
                return;
            }
            created.push_back(instance);
            // A branch the user layer built is part of it: saved even without values.
            if (!scope.layer.project) declarations_.insert_or_assign(instance, nodes_.registry.generation(instance));
            if (!common.empty()) visit(instance, common, keys, scope);
        }
        if (const auto* own = asObject(value)) visit(instance, *own, path, scope);
    }
}
}
