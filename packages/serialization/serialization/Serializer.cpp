#include "Serializer.hpp"
#include <Lattice/kernel/NodeViews.hpp>
#include <Lattice/kernel/PackageManager.hpp>
#include <Lattice/kernel/Requirements.hpp>
#include <lattice-messages/Messages.hpp>
#include <data/Color.hpp>
#include <lattice-tools/FileSet.hpp>
#include <lattice-tools/FileVariants.hpp>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <ranges>
#include <utility>

namespace Serialization {
using namespace Lattice;
namespace {
using Error = Exception<Serializer>;

template<class... Ts>
struct Overloaded : Ts... {
    using Ts::operator()...;
};

struct ScopedFlag {
    bool& target;
    bool previous;
    ScopedFlag(bool& flag, bool next) noexcept : target(flag), previous(std::exchange(flag, next)) {}
    ~ScopedFlag() { target = previous; }
};

bool isAlive(const NodeSystem& nodes, NodeId id, uint64_t generation) {
    const auto* node = nodes.registry.get(id);
    return node && node->state == NodeState::Active && nodes.registry.generation(id) == generation;
}

Object nestKeys(const std::vector<std::string>& keys, Object inner) {
    for (auto key = keys.rbegin(); key != keys.rend(); ++key)
        inner = Object{{*key, Value{std::make_shared<Object>(std::move(inner))}}};
    return inner;
}

Value cloneValue(const Value& value, bool rejectNull = false);

Object cloneObject(const Object& src, bool rejectNull = false) {
    Object result;
    result.reserve(src.size());
    for (const auto& [name, item] : src) result.emplace(name, cloneValue(item, rejectNull));
    return result;
}

// Value's containers are shared. Copy recursively so a failed save does not mutate
// either the retained document or a parameter's nested values.
Value cloneValue(const Value& value, bool rejectNull) {
    return std::visit(Overloaded{
                          [rejectNull](const ObjectPtr& ptr) -> Value {
                              if (!ptr) {
                                  if (rejectNull) throw Error("Configuration cannot contain null objects");
                                  return Value{};
                              }
                              return cloneObject(*ptr, rejectNull);
                          },
                          [rejectNull](const ArrayPtr& ptr) -> Value {
                              if (!ptr) {
                                  if (rejectNull) throw Error("Configuration cannot contain null arrays");
                                  return Value{};
                              }
                              Array result;
                              result.reserve(ptr->size());
                              for (const auto& item : *ptr) result.push_back(cloneValue(item, rejectNull));
                              return result;
                          },
                          [rejectNull](const StringPtr& ptr) -> Value {
                              if (!ptr) {
                                  if (rejectNull) throw Error("Configuration cannot contain null strings");
                                  return Value{};
                              }
                              return Value{*ptr};
                          },
                          [](const auto& scalar) -> Value { return Value{scalar}; },
                      },
                      static_cast<const Value::variant&>(value));
}

Value copy(const Value& value) { return cloneValue(value, true); }

const Object* asObject(const Value& value) {
    return value.is<Object>() && std::get<ObjectPtr>(value) ? std::get<ObjectPtr>(value).get() : nullptr;
}

bool isNullValue(const Value& value) { return value.is<std::string>() && !std::get<StringPtr>(value); }

bool valuesEqual(const Value& a, const Value& b) {
    if (a.index() != b.index()) return false;
    return std::visit(Overloaded{
                          [&](const StringPtr& lhs) {
                              const auto& rhs = std::get<StringPtr>(static_cast<const Value::variant&>(b));
                              return (!lhs || !rhs) ? lhs == rhs : *lhs == *rhs;
                          },
                          [&](const ArrayPtr& lhs) {
                              const auto& rhs = std::get<ArrayPtr>(static_cast<const Value::variant&>(b));
                              return (!lhs || !rhs) ? lhs == rhs : std::ranges::equal(*lhs, *rhs, valuesEqual);
                          },
                          [&](const ObjectPtr& lhs) {
                              const auto& rhs = std::get<ObjectPtr>(static_cast<const Value::variant&>(b));
                              if (!lhs || !rhs) return lhs == rhs;
                              if (lhs->size() != rhs->size()) return false;
                              return std::ranges::all_of(*lhs, [&](const auto& kv) {
                                  const auto it = rhs->find(kv.first);
                                  return it != rhs->end() && valuesEqual(kv.second, it->second);
                              });
                          },
                          [&](const auto& lhs) {
                              using T = std::decay_t<decltype(lhs)>;
                              return lhs == std::get<T>(static_cast<const Value::variant&>(b));
                          },
                      },
                      static_cast<const Value::variant&>(a));
}

bool isIndexKey(std::string_view key) {
    if (key.size() < 2 || key.front() != '#') return false;
    for (size_t i = 1; i < key.size(); ++i)
        if (!std::isdigit(static_cast<unsigned char>(key[i]))) return false;
    return true;
}

bool isInlineTable(const Object& object) {
    return object.size() == 2 && object.contains("columns") && object.contains("rows") &&
           object.at("columns").is<Array>() && object.at("rows").is<Array>();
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

std::vector<std::string> collectExplicitNames(const Value& section) {
    std::vector<std::string> names;
    if (const auto* obj = asObject(section)) {
        for (const auto& [name, entry] : *obj)
            if (!name.empty() && asObject(entry)) names.push_back(name);
    } else if (section.is<Array>()) {
        for (const auto& item : section.require<Array>()) {
            const auto* entry = asObject(item);
            if (!entry || entry->size() != 1) continue;
            const auto& [name, fields] = *entry->begin();
            if (!name.empty() && asObject(fields)) names.push_back(name);
        }
    }
    std::ranges::sort(names);
    names.erase(std::ranges::unique(names).begin(), names.end());
    return names;
}

bool dependsOnExplicit(const PackageManager& packages, const PackageCandidate& cand,
                       std::unordered_set<std::string>& visiting) {
    if (!cand.manifest.autoStart && cand.manifest.hasComposition) return true;
    if (!visiting.insert(cand.manifest.id).second) return false;
    const bool result = std::ranges::any_of(cand.manifest.dependencies, [&](const auto& dep) {
        const auto* depCand = packages.findCandidate(dep.id);
        return depCand && dependsOnExplicit(packages, *depCand, visiting);
    });
    visiting.erase(cand.manifest.id);
    return result;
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
    if (isLink(supplied) || supplied.index() == current.index()) return copy(supplied);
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

const Object* recordedRange(const Value& value) {
    const auto* settings = asObject(value);
    return settings && settings->contains("range") ? settings : nullptr;
}

const Object* rangeSettings(const Value& value, const Value& current) {
    if (!current.is<double>() && !current.is<int64_t>()) return nullptr;
    return recordedRange(value);
}

Value rangeSettings(const std::optional<ParamRange>& bounds, const Value* value) {
    Object result{{"range", bounds ? Array{(*bounds)[0], (*bounds)[1]} : Array{}}};
    if (value) result.emplace("value", copy(*value));
    return result;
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
    // The rows by key, once per load: then each row of the data is found at once. Keys compare as text of their
    // values (Table::cell), so the data names a row the way the table shows it.
    const auto key = targets.front();
    std::unordered_map<std::string, size_t> rows;
    for (size_t row = 0; row < table.rows(); ++row) rows.emplace(table.cell(key, row).toString(), row);
    size_t line = 0;
    for (const auto& item : object->at("rows").require<Array>()) {
        ++line;
        if (!item.is<Array>() || item.require<Array>().size() != targets.size())
            throw Error("row {} must have {} values", line, targets.size());
        const auto& values = item.require<Array>();
        try {
            auto [found, added] = rows.try_emplace(values.front().toString(), table.rows());
            if (added) {
                table.addRows(1);
                try {
                    table.set(key, found->second, values.front());
                } catch (...) {
                    table.resize(found->second);
                    rows.erase(found);
                    throw;
                }
            }
            for (size_t index = 1; index < values.size(); ++index)
                table.set(targets[index], found->second, values[index]);
        } catch (const std::exception& error) { throw Error("row {}: {}", line, error.what()); }
    }
}

void fillViaActions(NodeSystem& nodes, NodeId node, ExportId rowsAction, ExportId addRowAction, ExportId setAction,
                    const std::vector<std::string>& colNames, const Value& data) {
    const auto* object = asObject(data);
    if (!object || !object->contains("columns") || !object->contains("rows") || !object->at("columns").is<Array>() ||
        !object->at("rows").is<Array>())
        throw Error("rows need 'columns' and 'rows' arrays");
    std::vector<size_t> targets;
    std::vector<std::string> resolvedNames;
    for (const auto& name : object->at("columns").require<Array>()) {
        if (!name.is<std::string>()) throw Error("column names must be strings");
        const auto& wanted = name.get<std::string>();
        size_t found = colNames.size();
        for (size_t index = 0; index < colNames.size(); ++index)
            if (sameName(colNames[index], wanted)) found = index;
        if (found == colNames.size()) throw Error("the table has no column '{}'", wanted);
        targets.push_back(found);
        resolvedNames.push_back(colNames[found]);
    }
    if (targets.empty()) return;

    const size_t keyCol = targets.front();
    std::unordered_map<std::string, int64_t> rows;
    {
        const auto resolvedRows = nodes.exports.resolve(rowsAction);
        int64_t first = 0;
        constexpr int64_t Chunk = 1024;
        while (true) {
            ActionContext ctx{node};
            const std::vector<Value> args{Value{first}, Value{Chunk}};
            resolvedRows.invoke(resolvedRows.object, ctx, args);
            const Object* obj = nullptr;
            for (const auto& item : ctx.output())
                if (const auto* value = std::get_if<Value>(&item))
                    if ((obj = asObject(*value))) break;
            if (!obj || !obj->contains("rows") || !obj->at("rows").is<Array>()) break;
            const auto total = size_t(std::max<int64_t>(0, obj->at("total").get<int64_t>()));
            const auto& chunk = obj->at("rows").require<Array>();
            if (chunk.empty()) break;
            for (size_t i = 0; i < chunk.size(); ++i) {
                if (!chunk[i].is<Array>()) continue;
                const auto& cells = chunk[i].require<Array>();
                if (keyCol < cells.size() && !isNullValue(cells[keyCol]))
                    rows.emplace(cells[keyCol].toString(), first + int64_t(i));
            }
            first += int64_t(chunk.size());
            if (size_t(first) >= total) break;
        }
    }

    const auto resolvedAdd = nodes.exports.resolve(addRowAction);
    const auto resolvedSet = nodes.exports.resolve(setAction);
    size_t line = 0;
    for (const auto& item : object->at("rows").require<Array>()) {
        ++line;
        if (!item.is<Array>() || item.require<Array>().size() != targets.size())
            throw Error("row {} must have {} values", line, targets.size());
        const auto& values = item.require<Array>();
        try {
            const std::string keyText = values.front().toString();
            int64_t rowIndex = -1;
            if (const auto found = rows.find(keyText); found != rows.end()) {
                rowIndex = found->second;
            } else {
                ActionContext addCtx{node};
                resolvedAdd.invoke(resolvedAdd.object, addCtx, {});
                for (const auto& out : addCtx.output())
                    if (const auto* val = std::get_if<Value>(&out); val && val->is<int64_t>())
                        rowIndex = val->get<int64_t>();
                if (rowIndex < 0) throw Error("addRow did not return a row index");
                ActionContext setKeyCtx{node};
                const std::vector<Value> keyArgs{Value{rowIndex}, Value{resolvedNames[0]}, cloneValue(values.front())};
                resolvedSet.invoke(resolvedSet.object, setKeyCtx, keyArgs);
                rows.emplace(keyText, rowIndex);
            }
            for (size_t index = 1; index < values.size(); ++index) {
                ActionContext setCtx{node};
                const std::vector<Value> setArgs{Value{rowIndex}, Value{resolvedNames[index]},
                                                 cloneValue(values[index])};
                resolvedSet.invoke(resolvedSet.object, setCtx, setArgs);
            }
        } catch (const std::exception& error) { throw Error("row {}: {}", line, error.what()); }
    }
}

}

Serializer::Serializer(NodeSystem& nodes, NodeId root, DocumentIO& io, std::filesystem::path project)
    : nodes_(nodes), root_(root), generation_(nodes.registry.generation(root)), io_(io),
      projectDirectory_(std::move(project)),
      observer_(nodes.exports.observeParameters([this](ExportId id, ParamChange change) { changed(id, change); })),
      mutationObserver_(nodes.mutations.observe([this](const MutationEvent& event) { onMutation(event); })),
      builds_(nodes.ops.observeBuilds([this] { built(); })) {
    project_.project = true;
}

Serializer::~Serializer() {
    nodes_.ops.unobserveBuilds(builds_);
    nodes_.mutations.unobserve(mutationObserver_);
    nodes_.exports.unobserveParameters(observer_);
}

void Serializer::changed(ExportId id, ParamChange change) {
    // A value that came by a link is the link's: the layer keeps `&name`.
    // Lock state and ephemeral startup overrides are not user edits.
    if (change == ParamChange::Follow || change == ParamChange::Lock || change == ParamChange::Override) return;
    if (change == ParamChange::Reset || change == ParamChange::Remove) {
        if (overrides_.erase(id)) ++revision_;
        if (change == ParamChange::Remove) baseline_.erase(id);
        return;
    }
    // A value of the project layer is not the user's: it is not saved.
    if (applyingProject_ || !isAlive(nodes_, root_, generation_)) return;
    const auto* entry = nodes_.exports.get(id);
    if (!entry || entry->owner == InvalidNodeId) return;
    // An accessor projects other state. Choices are writeable selections that the profile must remember.
    if (entry->accessor && nodes_.exports.rules(id).choices.empty() && !entry->awaiting && !choices_.contains(id))
        return;
    if (!nodes_.ops.isUnder(entry->owner, root_)) return;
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
    if (!applying_ && change == ParamChange::Set) {
        if (const auto found = choices_.find(id); found != choices_.end() && found->second.receiver != InvalidNodeId) {
            if (clearTableOverridesUnder(found->second.node)) ++baselines_;
        }
    }
    if (!applying_ && (change == ParamChange::Set || change == ParamChange::Follow) &&
        entry->owner == named(root_, "Packages") && entry->name != "paths" && saved(id).is<bool>() &&
        saved(id).require<bool>())
        buildPackageBranches(entry->name);
}

ExportId Serializer::ownedAction(NodeId node, std::string_view name) const {
    for (const auto id : nodes_.exports.owned(node)) {
        const auto* entry = nodes_.exports.get(id);
        if (entry && entry->kind == ExportKind::Action && entry->name == name) return id;
    }
    return InvalidExportId;
}

std::vector<std::string> Serializer::tableColumnNames(NodeId node) const {
    std::vector<std::string> names;
    if (const auto action = ownedAction(node, "columns"); action != InvalidExportId) {
        ActionContext ctx{node};
        const auto resolved = nodes_.exports.resolve(action);
        resolved.invoke(resolved.object, ctx, {});
        for (const auto& item : ctx.output()) {
            if (const auto* value = std::get_if<Value>(&item); value && value->is<Array>()) {
                for (const auto& col : value->require<Array>())
                    if (const auto* obj = asObject(col); obj && obj->contains("name"))
                        names.push_back(obj->at("name").get<std::string>());
                return names;
            }
        }
    }
    if (const auto* target = table(node)) {
        names.reserve(target->columns());
        for (size_t i = 0; i < target->columns(); ++i) names.emplace_back(target->column(i).name());
    }
    return names;
}

std::optional<Value> Serializer::tableReadCell(NodeId node, int64_t row, size_t colIndex) const {
    if (row < 0) return std::nullopt;
    if (const auto action = ownedAction(node, "rows"); action != InvalidExportId) {
        ActionContext ctx{node};
        const std::vector<Value> args{Value{row}, Value{int64_t{1}}};
        const auto resolved = nodes_.exports.resolve(action);
        resolved.invoke(resolved.object, ctx, args);
        for (const auto& item : ctx.output()) {
            const auto* value = std::get_if<Value>(&item);
            const auto* obj = value ? asObject(*value) : nullptr;
            if (!obj || !obj->contains("rows") || !obj->at("rows").is<Array>()) continue;
            const auto& rows = obj->at("rows").require<Array>();
            if (rows.empty() || !rows.front().is<Array>()) return std::nullopt;
            const auto& cells = rows.front().require<Array>();
            if (colIndex >= cells.size() || isNullValue(cells[colIndex])) return std::nullopt;
            return cloneValue(cells[colIndex]);
        }
        return std::nullopt;
    }
    if (const auto* target = table(node)) {
        if (size_t(row) >= target->rows() || colIndex >= target->columns()) return std::nullopt;
        const auto col = target->column(colIndex);
        if (!col.type().read || !col.hostAccessible()) return std::nullopt;
        Value v = target->cell(colIndex, size_t(row));
        return isNullValue(v) ? std::nullopt : std::optional<Value>(cloneValue(v));
    }
    return std::nullopt;
}

std::optional<std::vector<std::string>> Serializer::tableRowKeys(NodeId node) const {
    if (const auto action = ownedAction(node, "rows"); action != InvalidExportId) {
        std::vector<std::string> keys;
        const auto resolved = nodes_.exports.resolve(action);
        int64_t first = 0;
        constexpr int64_t Chunk = 1024;
        while (true) {
            ActionContext ctx{node};
            const std::vector<Value> args{Value{first}, Value{Chunk}};
            resolved.invoke(resolved.object, ctx, args);
            const Object* obj = nullptr;
            for (const auto& item : ctx.output())
                if (const auto* value = std::get_if<Value>(&item))
                    if ((obj = asObject(*value))) break;
            if (!obj || !obj->contains("rows") || !obj->at("rows").is<Array>()) break;
            const auto total = size_t(std::max<int64_t>(0, obj->at("total").get<int64_t>()));
            if (keys.empty() && total > 0) keys.reserve(total);
            const auto& rows = obj->at("rows").require<Array>();
            if (rows.empty()) break;
            for (const auto& item : rows) {
                if (!item.is<Array>() || item.require<Array>().empty()) {
                    keys.emplace_back();
                    continue;
                }
                const auto& cell = item.require<Array>().front();
                keys.push_back(isNullValue(cell) ? std::string{} : cell.toString());
            }
            first += int64_t(rows.size());
            if (keys.size() >= total) break;
        }
        return keys;
    }
    if (const auto* target = table(node)) {
        std::vector<std::string> keys;
        if (target->columns() == 0) return keys;
        const auto col = target->column(0);
        const bool readable = col.type().read && col.hostAccessible();
        keys.reserve(target->rows());
        for (size_t row = 0; row < target->rows(); ++row) {
            if (!readable) {
                keys.emplace_back();
                continue;
            }
            const auto cell = target->cell(0, row);
            keys.push_back(isNullValue(cell) ? std::string{} : cell.toString());
        }
        return keys;
    }
    return std::nullopt;
}

void Serializer::tableSetCell(NodeId node, int64_t row, const std::string& column, const Value& value) {
    if (const auto action = ownedAction(node, "set"); action != InvalidExportId) {
        ActionContext ctx{node};
        const std::vector<Value> args{Value{row}, Value{column}, cloneValue(value)};
        const auto resolved = nodes_.exports.resolve(action);
        resolved.invoke(resolved.object, ctx, args);
        return;
    }
    auto* target = table(node);
    if (!target) throw Error("Node #{} is not a table", node);
    const auto colIndex = target->findColumn(column);
    if (!colIndex) throw Error("Column '{}' not found", column);
    if (row < 0 || size_t(row) >= target->rows()) throw Error("Row {} is out of range", row);
    target->set(*colIndex, size_t(row), value);
}

void Serializer::onMutation(const MutationEvent& event) {
    const auto* cell = std::get_if<TableCellMutation>(&event);
    if (!cell || applyingProject_ || !isAlive(nodes_, root_, generation_) ||
        !isAlive(nodes_, cell->node, cell->generation))
        return;
    if (!nodes_.ops.isUnder(cell->node, root_)) return;
    if (!table(cell->node)) return;
    if (isNullValue(cell->before) || isNullValue(cell->after)) return;

    auto& entry = tableOverrides_[cell->node];
    if (entry.generation != cell->generation) {
        entry.generation = cell->generation;
        entry.rows.clear();
        entry.unapplied.clear();
        entry.deferredPatch.reset();
    }
    auto rowIt = entry.rows.find(cell->row);
    if (rowIt == entry.rows.end()) {
        if (valuesEqual(cell->before, cell->after)) {
            if (entry.empty()) tableOverrides_.erase(cell->node);
            return;
        }
        RowOverride rowOverride;
        const auto cols = tableColumnNames(cell->node);
        if (!cols.empty() && cell->column == cols.front()) {
            rowOverride.configuredKey = cell->before.toString();
            rowOverride.hasKey = true;
        } else if (!cols.empty()) {
            if (const auto keyVal = tableReadCell(cell->node, cell->row, 0)) {
                rowOverride.configuredKey = keyVal->toString();
                rowOverride.hasKey = true;
            }
        }
        rowOverride.cells.emplace(cell->column, CellOverride{cloneValue(cell->before), cloneValue(cell->after)});
        entry.rows.emplace(cell->row, std::move(rowOverride));
    } else {
        auto& cells = rowIt->second.cells;
        if (const auto cellIt = cells.find(cell->column); cellIt != cells.end()) {
            if (valuesEqual(cellIt->second.baseline, cell->after)) {
                cells.erase(cellIt);
                if (cells.empty()) entry.rows.erase(rowIt);
                if (entry.empty()) tableOverrides_.erase(cell->node);
            } else {
                cellIt->second.current = cloneValue(cell->after);
            }
        } else {
            if (valuesEqual(cell->before, cell->after)) return;
            cells.emplace(cell->column, CellOverride{cloneValue(cell->before), cloneValue(cell->after)});
        }
    }
    if (!applying_) ++revision_;
}

bool isSingleKeyObjectArray(const Value& value) {
    if (!value.is<Array>()) return false;
    const auto& arr = value.require<Array>();
    return !arr.empty() && std::ranges::all_of(arr, [](const Value& item) {
        const auto* obj = asObject(item);
        return obj && obj->size() == 1 && !obj->begin()->first.empty();
    });
}

/// `&name` or `["&name", arg1, ...]`: an alias spec to another export.
bool parseAliasSpec(const Value& value, std::string& target, std::vector<Value>& boundArgs) {
    boundArgs.clear();
    if (isLink(value)) {
        target = value.require<std::string>().substr(1);
        return true;
    }
    if (value.is<Array>()) {
        const auto& arr = value.require<Array>();
        if (!arr.empty() && isLink(arr[0])) {
            target = arr[0].require<std::string>().substr(1);
            for (size_t i = 1; i < arr.size(); ++i) boundArgs.push_back(copy(arr[i]));
            return true;
        }
    }
    return false;
}

Value Serializer::saved(ExportId id) const {
    if (const auto* link = ExportsView{nodes_}.link(id)) {
        if (!link->boundArgs.empty()) {
            Array arr;
            arr.emplace_back("&" + link->name);
            for (const auto& arg : link->boundArgs) arr.push_back(copy(arg));
            return Value{std::move(arr)};
        }
        return Value{"&" + link->name};
    }
    Value value = copy(nodes_.exports.value(id));
    if (isLink(value)) return Value{"\\" + value.get<std::string>()}; // a literal `&`, not a link
    return value;
}

ParamResult Serializer::write(ExportId id, const Value& value) {
    const ExportsView exports{nodes_};
    if (exports.isAlias(id)) {
        std::string target;
        std::vector<Value> boundArgs;
        if (parseAliasSpec(value, target, boundArgs)) {
            const auto* entry = nodes_.exports.get(id);
            auto result = exports.addAlias(entry->owner, entry->name, target, boundArgs);
            if (result && !applyingProject_) {
                overrides_.insert_or_assign(id, saved(id));
                if (!applying_) ++revision_;
            }
            return result;
        }
    }
    const auto* settings = recordedRange(value);
    if (!settings) return exports.set(nodes_.exports.resolve(id), value);
    const auto current = nodes_.exports.value(id);
    if (!current.is<double>() && !current.is<int64_t>()) return exports.set(nodes_.exports.resolve(id), value);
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
    if (!loaded_ || applying_ || !isAlive(nodes_, root_, generation_)) return;
    auto suppress = nodes_.mutations.suppress();
    const auto since = seen_;
    added_ = false;
    try {
        std::erase_if(choices_, [this](const auto& entry) { return !nodes_.exports.get(entry.first); });
        for (const auto id : nodes_.registry.children(root_)) {
            const auto& node = nodes_.registry.require(id);
            if (node.state == NodeState::Active && packageRoot(node.bp) &&
                nodes_.registry.generation(id) > since.generation) {
                startupBranches_.insert_or_assign(id, nodes_.registry.generation(id));
                if (!node.name.empty() && explicitPackage(node.bp))
                    declarations_.insert_or_assign(id, nodes_.registry.generation(id));
            }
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
    ScopedFlag guardProject{applyingProject_, layer.project};
    ScopedFlag guardApplying{applying_, true};
    struct DeferFilesScope {
        const Serializer& self;
        bool active;
        DeferFilesScope(const Serializer& s, bool on) : self(s), active(on) {
            if (!active) return;
            for (const auto& [_, ch] : self.choices_)
                if (auto* fv = self.fileReceiver(ch)) fv->setDeferred(true);
        }
        ~DeferFilesScope() {
            if (!active) return;
            for (const auto& [_, ch] : self.choices_)
                if (auto* fv = self.fileReceiver(ch)) fv->setDeferred(false);
        }
    } deferScope{*this, deferFiles};
    std::unordered_map<ExportId, Waiting> links;
    visit(root_, layer.tree, {}, {layer, since, links});
    for (const auto& [id, pending] : links) retry(pending);
}

std::vector<Variants::Root> Serializer::roots() const {
    std::vector<Variants::Root> roots;
    std::error_code error;
    std::vector<std::filesystem::path> packages;
    if (nodes_.packages != nullptr) {
        for (const auto& [id, candidate] : nodes_.packages->candidates()) {
            if (candidate.status != LoadStatus::Loaded || candidate.path.empty()) continue;
            const auto cfg = std::filesystem::absolute(candidate.path) / "config";
            if (std::filesystem::is_directory(cfg, error)) packages.push_back(cfg);
        }
    } else if (std::filesystem::is_directory(packagesDirectory_, error)) {
        for (const auto& entry : std::filesystem::directory_iterator(packagesDirectory_, error))
            if (std::filesystem::is_directory(entry.path() / "config", error))
                packages.push_back(entry.path() / "config");
    }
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
        if (named(root_, key) != InvalidNodeId) return true;
        try {
            return type(key) != InvalidBlueprintId;
        } catch (const Exception<Blueprints>&) { return false; }
    };
    const auto files = fileSections();
    variants_.index(roots(), io_, branch, files, warnings);
    bindFileReceivers(files);
}

Variants::FileSections Serializer::fileSections() {
    Variants::FileSections sections;
    const auto collectType = [&](BlueprintId type, bool multi) {
        if (type == InvalidBlueprintId) return;
        for (const auto id : nodes_.query.collect(root_, type)) {
            const auto& node = nodes_.registry.require(id);
            if (node.state != NodeState::Active || node.name.empty()) continue;
            std::vector<std::string> extensions;
            if (multi) {
                const auto* fs = static_cast<const FileSet*>(nodes_.query.resolve(id, type));
                if (!fs || fs->extensions.empty() || !fs->autoIndex) continue;
                extensions = fs->extensions;
            } else {
                const auto* fv = static_cast<const FileVariants*>(nodes_.query.resolve(id, type));
                if (!fv || fv->extensions.empty()) continue;
                extensions = fv->extensions;
            }
            if (node.parent == InvalidNodeId) continue;
            auto keys = nodeKeys(node.parent);
            keys.push_back(node.name);
            std::string address;
            for (const auto& k : keys) address = join(address, k);
            const auto folder = Variants::folder(address);
            const auto [section, added] =
                sections.try_emplace(folder, Variants::FileSection{std::move(keys), std::move(extensions), id, multi});
            if (!added) {
                warn(std::format("file variants of '{}': more than one receiver for '{}'", address, folder));
                section->second.extensions.clear();
            }
        }
    };
    collectType(nodes_.blueprints.find<FileVariants>(), false);
    collectType(nodes_.blueprints.find<FileSet>(), true);
    return sections;
}

void Serializer::bindFileReceivers(const Variants::FileSections& files) {
    for (const auto& [folder, file] : files) {
        if (file.extensions.empty() || !nodes_.registry.get(file.receiver)) continue;
        std::string address;
        for (const auto& k : file.keys) address = join(address, k);
        std::map<std::string, std::filesystem::path> sources;
        const auto* res = variants_.findResource(address);
        if (res) {
            for (const auto& src : res->sources) sources.emplace(src.name, src.file);
        }
        if (file.multi) {
            if (auto* fs =
                    static_cast<FileSet*>(nodes_.query.resolve(file.receiver, nodes_.blueprints.find<FileSet>())))
                fs->setSources(std::move(sources));
            continue;
        }
        auto* fv =
            static_cast<FileVariants*>(nodes_.query.resolve(file.receiver, nodes_.blueprints.find<FileVariants>()));
        if (!fv) continue;
        fv->setSources(std::move(sources));
        if (fv->chosen().empty() && res && !res->sources.empty())
            fv->setDefault(!res->packageDefault.empty() ? res->packageDefault : res->sources.front().name);
        const auto exportId = nodes_.exports.find(file.receiver, "selected");
        if (exportId != InvalidExportId) {
            const auto parent = nodes_.registry.require(file.receiver).parent;
            choices_.insert_or_assign(exportId, Choice{address, parent,
                                                       parent == InvalidNodeId ? 0 : nodes_.registry.generation(parent),
                                                       file.receiver, nodes_.registry.generation(file.receiver)});
        }
    }
}

void Serializer::choice(NodeId owner, const std::string& path) {
    // Named after the section: `[Theme]` — `theme`, `[ClassicMD]` — `classicmd`, `[Theme.palette]` — `palette`.
    const auto* section = variants_.find(path);
    if (!section) return;
    const auto& keys = section->keys;
    std::string name = keys.back();
    std::ranges::transform(name, name.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    // A child's section is chosen on its parent, next to the other choices there, as a slot is.
    const auto parent = nodes_.registry.require(owner).parent;
    const auto holder = keys.size() > 1 && parent != InvalidNodeId ? parent : owner;
    const Choice binding{path, owner, nodes_.registry.generation(owner), InvalidNodeId, 0};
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
            const auto* current = variants_.find(path);
            return current ? current->chosen : std::string{};
        },
        [this, path](const std::string& value) { return choose(path, value); },
        [this, path] { return variants_.options(path); });
    choices_.emplace(id, binding);
}

ParamResult Serializer::choose(const std::string& path, const std::string& name) {
    auto* section = variants_.find(path);
    if (!section) return reject(ParamError::Invalid, "the section is gone");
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
    restoreProjectRanges(sectionNodes(path));
    applyVariant(nestKeys(section->keys, std::move(*values)), tables, kept);
    for (const auto& key : kept)
        warn(std::format("'{}' of the variant '{}' has no default: it keeps its value", key, previous.name));
    // What the configuration gives the section now; the user's values below its nodes again, over the variant.
    const auto owners = sectionNodes(path);
    remember(0, &owners);
    ++baselines_;
    std::vector<std::pair<ExportId, Value>> mine;
    for (const auto& [id, value] : overrides_)
        if (!choices_.contains(id) && below(id, owners)) mine.emplace_back(id, value);
    ScopedFlag guardApplying{applying_, true};
    for (const auto& [id, value] : mine) (void)write(id, value);
    for (const auto& [nodeId, entry] : tableOverrides_) {
        if (!isAlive(nodes_, nodeId, entry.generation)) continue;
        bool underOwners = false;
        for (const auto owner : owners)
            if (nodes_.ops.isUnder(nodeId, owner)) underOwners = true;
        if (!underOwners) continue;
        for (const auto& [rowIdx, rowEntry] : entry.rows)
            for (const auto& [col, cell] : rowEntry.cells) {
                try {
                    tableSetCell(nodeId, rowIdx, col, cell.current);
                } catch (const std::exception&) {}
            }
    }
    return {};
}

FileVariants* Serializer::fileReceiver(const Choice& choice) const {
    if (!isAlive(nodes_, choice.receiver, choice.receiverGeneration)) return nullptr;
    return static_cast<FileVariants*>(nodes_.query.resolve(choice.receiver, nodes_.blueprints.find<FileVariants>()));
}

void Serializer::applyInitialFiles() {
    for (const auto& [id, choice] : choices_) {
        if (choice.receiver == InvalidNodeId) continue;
        auto* receiver = fileReceiver(choice);
        if (!receiver || !receiver->selected().empty() || receiver->chosen().empty()) continue;
        ScopedFlag guardProject{applyingProject_, true};
        auto suppress = nodes_.mutations.suppress();
        if (auto result = receiver->choose(receiver->chosen(), true); !result)
            warn(std::format("'{}' variant '{}' not applied: {}", choice.path, receiver->chosen(),
                             result.rejection().message));
        else
            applyDeferredTablePatches(choice.node);
    }
    applyDeferredTablePatches();
}

void Serializer::bindNewFileVariants(Since since) {
    const auto files = fileSections();
    bool needsReindex = false;
    Variants::FileSections ready;
    for (const auto& [folder, file] : files) {
        if (file.extensions.empty()) continue;
        if (nodes_.registry.generation(file.receiver) <= since.generation) continue;
        std::string address;
        for (const auto& k : file.keys) address = join(address, k);
        if (variants_.findResource(address))
            ready.emplace(folder, file);
        else
            needsReindex = true;
    }
    if (needsReindex) {
        std::vector<std::string> warnings;
        indexVariants(warnings);
        for (auto& warning : warnings) warn(std::move(warning));
    } else if (!ready.empty()) {
        bindFileReceivers(ready);
    }
}

void Serializer::restoreProjectRanges(const std::unordered_set<NodeId>& owners) {
    ScopedFlag guardProject{applyingProject_, true};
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
    ScopedFlag guardProject{applyingProject_, true};
    ScopedFlag guardApplying{applying_, true};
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
    try {
        if (this->type(shortName) == type) return shortName;
    } catch (const Exception<Blueprints>&) {} // An ambiguous short name needs its namespace in the saved document.
    return blueprint.name;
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
        if (matches == 1) {
            bool typeConflict = false;
            try {
                if (const auto t = type(node.name); t != InvalidBlueprintId) {
                    const auto* bp = nodes_.blueprints.get(t);
                    typeConflict = bp && !bp->meta.composeSlot;
                }
            } catch (const Exception<Blueprints>&) {}
            if (!typeConflict) return {"", node.name};
        }
    }
    return {label, node.name};
}

Object Serializer::tableLayer(NodeId id) const {
    const auto found = tableOverrides_.find(id);
    if (found == tableOverrides_.end()) return {};
    const auto& entry = found->second;
    if (entry.generation != nodes_.registry.generation(id)) return {};
    Object result = entry.unapplied.empty() ? Object{} : cloneObject(entry.unapplied);
    if (entry.deferredPatch) {
        for (const auto& [k, v] : *entry.deferredPatch) result.insert_or_assign(k, cloneValue(v));
    }
    if (entry.rows.empty()) return result;

    std::unordered_map<std::string, size_t> keyCounts;
    if (const auto rowKeys = tableRowKeys(id)) {
        for (size_t idx = 0; idx < rowKeys->size(); ++idx) {
            const auto rowIt = entry.rows.find(int64_t(idx));
            const std::string& key =
                (rowIt != entry.rows.end() && rowIt->second.hasKey) ? rowIt->second.configuredKey : (*rowKeys)[idx];
            if (!key.empty()) ++keyCounts[key];
        }
    }
    for (const auto& [rowIdx, rowEntry] : entry.rows) {
        if (rowEntry.cells.empty()) continue;
        const bool useKey = rowEntry.hasKey && !rowEntry.configuredKey.empty() && !isIndexKey(rowEntry.configuredKey) &&
                            keyCounts[rowEntry.configuredKey] == 1 && !member({id}, rowEntry.configuredKey);
        const std::string rowKey = useKey ? rowEntry.configuredKey : ("#" + std::to_string(rowIdx));
        auto [it, inserted] = result.try_emplace(rowKey, Object{});
        if (asObject(it->second)) {
            auto& target = *std::get<ObjectPtr>(it->second);
            for (const auto& [col, cell] : rowEntry.cells) target.insert_or_assign(col, cloneValue(cell.current));
        } else {
            Object cells;
            for (const auto& [col, cell] : rowEntry.cells) cells.emplace(col, cloneValue(cell.current));
            it->second = std::move(cells);
        }
    }
    return result;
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
        auto tablePatch = tableLayer(id);
        // A table the user layer filled is written as it was given: `data = "file.tsv"`.
        const auto written = tables_.find(id);
        const bool filled = written != tables_.end() && written->second.first == nodes_.registry.generation(id);
        if (config.empty() && !declared(id) && !filled && tablePatch.empty()) continue;
        Value entry = [&]() -> Value {
            if (filled && config.empty() && tablePatch.empty()) return copy(written->second.second);
            for (auto& [k, v] : tablePatch)
                if (!config.emplace(k, std::move(v)).second)
                    throw Error("Table row key '{}' collides with a child or parameter", k);
            if (nodes_.exports.allowsAliases(id) && config.size() >= 2 && tablePatch.empty() && !filled) {
                Array orderedAliases;
                for (const auto eid : nodes_.exports.owned(id)) {
                    if (!nodes_.exports.isAlias(eid)) continue;
                    const auto ov = overrides_.find(eid);
                    const auto* e = nodes_.exports.get(eid);
                    if (ov != overrides_.end() && e) orderedAliases.emplace_back(Object{{e->name, copy(ov->second)}});
                }
                if (orderedAliases.size() == config.size()) return Value{std::move(orderedAliases)};
            }
            return Value{std::move(config)};
        }();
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
        if (!std::ranges::all_of(children, [](const std::pair<const std::string, Value>& child) {
                return asObject(child.second) || child.second.is<Array>();
            }))
            continue;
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
        if (!(owners ? below(id, *owners) : nodes_.ops.isUnder(entry->owner, root_))) continue;
        try {
            baseline_.insert_or_assign(id, captureBaseline(id));
        } catch (const std::exception&) {} // unreadable: no way back to it
    }
}

std::unordered_set<NodeId> Serializer::sectionNodes(const std::string& path) const {
    std::unordered_set<NodeId> owners;
    for (const auto& [id, chosen] : choices_)
        if (const auto* entry = nodes_.exports.get(id); chosen.path == path && entry && entry->owner != InvalidNodeId &&
                                                        isAlive(nodes_, chosen.node, chosen.generation))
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

    Object tables;
    std::unordered_map<NodeId, int64_t> tableRowCounts;
    for (const auto& [nodeId, entry] : tableOverrides_) {
        if (!isAlive(nodes_, nodeId, entry.generation)) continue;
        Object rows;
        int64_t rowCount = 0;
        for (const auto& [rowIdx, rowEntry] : entry.rows) {
            if (rowEntry.cells.empty()) continue;
            Object cells;
            for (const auto& [col, cell] : rowEntry.cells) cells.emplace(col, cloneValue(cell.baseline));
            rows.emplace(std::to_string(rowIdx), std::move(cells));
            ++rowCount;
        }
        if (rows.empty()) continue;
        tables.emplace(std::to_string(nodeId), std::move(rows));
        addAncestors(nodeId, rowCount);
        for (auto owner = nodeId; owner != InvalidNodeId; owner = nodes_.registry.require(owner).parent)
            tableRowCounts[owner] += rowCount;
    }

    Object sections;
    std::unordered_map<NodeId, std::vector<Object>> nodeTargets;
    for (const auto& [choice, section] : choices_) {
        if (section.receiver != InvalidNodeId) {
            const auto* receiver = fileReceiver(section);
            if (!receiver || !receiver->editable()) continue;
            const auto id = std::to_string(choice);
            params.erase(id);
            const auto count = receiver->changes();
            if (count > 0) {
                params.emplace(id, receiver->chosen());
                sections.emplace(std::to_string(section.node), Object{{"path", section.path}, {"count", count}});
                sections.emplace(std::to_string(section.receiver), Object{{"path", section.path}, {"count", count}});
                counts[section.receiver] += count;
                const auto extra = std::max<int64_t>(0, count - tableRowCounts[section.node]);
                if (extra > 0) addAncestors(section.node, extra);
            }
            const std::string ext =
                std::ranges::contains(receiver->extensions, ".toml") ? ".toml" : receiver->extensions.front();
            Array exts;
            for (const auto& item : receiver->extensions) exts.emplace_back(item);
            const auto defaultPath =
                (std::filesystem::path("user/config") / Variants::folder(section.path) / ("custom" + ext))
                    .generic_string();
            const auto name = nodes_.registry.require(section.receiver).name;
            auto targetObj = Object{{"section", section.path},    {"name", name},
                                    {"resource", true},           {"count", count},
                                    {"defaultPath", defaultPath}, {"extensions", std::move(exts)}};
            nodeTargets[section.node].push_back(cloneObject(targetObj));
            nodeTargets[section.receiver].push_back(std::move(targetObj));
            continue;
        }
        const auto* entry = nodes_.exports.get(choice);
        const auto* selected = variants_.find(section.path);
        if (!entry || entry->owner == InvalidNodeId || !nodes_.registry.get(section.node) || !selected) continue;
        int64_t count = 0;
        for (const auto param : modified) {
            if (choices_.contains(param)) continue;
            if (const auto* pe = nodes_.exports.get(param); pe && nodes_.ops.isUnder(pe->owner, section.node)) ++count;
        }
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
    std::vector<ExportId> choiceExportIds;
    choiceExportIds.reserve(choices_.size());
    for (const auto& [choice, _] : choices_) {
        if (const auto* entry = nodes_.exports.get(choice); entry && entry->owner != InvalidNodeId)
            choiceExportIds.push_back(choice);
    }
    std::ranges::sort(choiceExportIds);
    Array choiceIds;
    choiceIds.reserve(choiceExportIds.size());
    for (const auto id : choiceExportIds) choiceIds.emplace_back(int64_t(id));

    return Object{{"params", std::move(params)},           {"ranges", std::move(ranges)},
                  {"tables", std::move(tables)},           {"sections", std::move(sections)},
                  {"modified", std::move(modifiedCounts)}, {"targets", std::move(targets)},
                  {"choices", std::move(choiceIds)}};
}

void Serializer::revert(int64_t id) {
    checkRoot();
    auto group = nodes_.mutations.group("revert", "param");
    const auto param = ExportId(id);
    if (const auto found = choices_.find(param); found != choices_.end() && found->second.receiver != InvalidNodeId) {
        if (auto* receiver = fileReceiver(found->second); receiver && receiver->editable()) {
            if (receiver->chosen().empty()) throw Error("'{}' has no selected file", found->second.path);
            auto suppress = nodes_.mutations.suppress();
            if (const auto result = receiver->choose(receiver->chosen(), true); !result)
                throw Error("'{}' could not be reloaded: {}", found->second.path, result.rejection().message);
            if (clearTableOverridesUnder(found->second.node)) ++revision_;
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

void Serializer::revertRow(int64_t nodeId, int64_t row) {
    checkRoot();
    const auto target = NodeId(nodeId);
    const auto* node = nodes_.registry.get(target);
    if (!node || node->state != NodeState::Active) throw Error("Node #{} is not active", nodeId);
    const auto tableIt = tableOverrides_.find(target);
    if (tableIt == tableOverrides_.end() || tableIt->second.generation != nodes_.registry.generation(target)) return;
    const auto rowIt = tableIt->second.rows.find(row);
    if (rowIt == tableIt->second.rows.end() || rowIt->second.cells.empty()) return;

    const auto cols = tableColumnNames(target);
    const std::string keyCol = cols.empty() ? std::string{} : cols.front();
    std::vector<std::pair<std::string, Value>> restores;
    restores.reserve(rowIt->second.cells.size());
    for (const auto& [col, cell] : rowIt->second.cells)
        if (!keyCol.empty() && col == keyCol) restores.emplace_back(col, cloneValue(cell.baseline));
    for (const auto& [col, cell] : rowIt->second.cells)
        if (keyCol.empty() || col != keyCol) restores.emplace_back(col, cloneValue(cell.baseline));

    const bool hasSetAction = ownedAction(target, "set") != InvalidExportId;
    auto group = nodes_.mutations.group("revertRow", "table");
    for (const auto& [col, val] : restores) tableSetCell(target, row, col, val);
    if (!hasSetAction) {
        if (const auto afterIt = tableOverrides_.find(target); afterIt != tableOverrides_.end()) {
            afterIt->second.rows.erase(row);
            if (afterIt->second.empty()) tableOverrides_.erase(afterIt);
            ++revision_;
        }
    }
}

ParamResult Serializer::writeConfigured(ExportId id, const Value& value) {
    ScopedFlag guardProject{applyingProject_, true};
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
    const auto previousExports = nodes_.exports.size();
    std::vector<std::string> warnings;
    indexVariants(warnings);
    for (const auto& [where, choice] : kept)
        if (auto* known = variants_.find(where); known && std::ranges::contains(variants_.options(where), choice))
            known->chosen = choice;
    if (nodes_.exports.size() > previousExports) remember(previousExports);
    for (auto& warning : warnings) warn(std::move(warning));
}

void Serializer::applySavedVariant(const std::string& path, const std::string& name, bool resource,
                                   const std::vector<ExportId>& mine) {
    // Choose it as the user would: the choice is the user's, the values are the variant's now.
    for (const auto& [choice, chosenPath] : choices_)
        if (chosenPath.path == path) {
            if (resource) {
                auto* fv = fileReceiver(chosenPath);
                if (!fv) break;
                if (fv->chosen() == name) {
                    auto suppress = nodes_.mutations.suppress();
                    const auto result = fv->choose(name, true);
                    if (!result) throw Error("'{}' not chosen: {}", name, result.rejection().message);
                    clearTableOverridesUnder(chosenPath.node);
                } else {
                    const auto result = write(choice, Value{name});
                    if (!result) throw Error("'{}' not chosen: {}", name, result.rejection().message);
                }
            } else {
                const auto* section = variants_.find(path);
                if (section && section->chosen == name) break;
                const auto result = write(choice, Value{name});
                if (!result) throw Error("'{}' not chosen: {}", name, result.rejection().message);
            }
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
    auto* resourceSection = variants_.findResource(path);
    if (!section && (!resourceSection || resourceSection->multi)) throw Error("'{}' is no section with variants", path);
    if (name.empty() ||
        !std::ranges::all_of(name, [](unsigned char c) { return std::isalnum(c) || c == '-' || c == '_'; }))
        throw Error("'{}' is no name for a variant: letters, digits, '-' and '_'", name);
    const auto file = userConfigDirectory_ / Variants::folder(path) / (name + ".toml");
    const auto& sources = resourceSection ? resourceSection->sources : section->sources;
    if (const auto same = std::ranges::find(sources, name, &Variants::Source::name);
        same != sources.end() && same->file != file)
        throw Error("'{}' is a variant of {} already", name, same->shown);

    // Self-contained: every value of the section as it is now, the user's ones included — the file needs no default
    // under it and can be given to someone else.
    std::vector<ExportId> mine;
    Document document;
    const auto resource = resourceSection != nullptr;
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
        document = Document{nestKeys(section->keys, std::move(tree))};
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
    const auto* knownResource = section ? variants_.findResource(*section) : nullptr;
    if (section && !known && (!knownResource || knownResource->multi))
        throw Error("'{}' is no section with variants", *section);
    if (knownResource) {
        writeOutput(captureResource(*section, false));
        if (!isWithin(output, userRoot)) return;
        reindexVariants();
        if (const auto* updated = variants_.findResource(*section)) {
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
    writeOutput(Document{nestKeys(keys, std::move(tree))});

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
            bool clearedTables = false;
            for (const auto owner : trackedOwners) clearedTables = clearTableOverridesUnder(owner) || clearedTables;
            if (clearedTables) ++revision_;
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
    for (const auto child : nodes_.registry.children(owner)) {
        const auto& node = nodes_.registry.require(child);
        if (node.state != NodeState::Active) continue;
        auto inner = snapshot(child, includeResourceChoices);
        auto tablePatch = tableLayer(child);
        const auto written = tables_.find(child);
        const bool filled = written != tables_.end() && written->second.first == nodes_.registry.generation(child);
        const auto instance = projectInstances_.find(child);
        const bool isProjectInstance = instance != projectInstances_.end() && !node.name.empty() &&
                                       instance->second.generation == nodes_.registry.generation(child);
        if (inner.empty() && !isProjectInstance && !declared(child) && !filled && tablePatch.empty()) continue;
        Value entry = [&]() -> Value {
            if (filled && inner.empty() && tablePatch.empty()) return copy(written->second.second);
            for (auto& [k, v] : tablePatch) inner.insert_or_assign(k, std::move(v));
            return Value{std::move(inner)};
        }();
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
    Lattice::Message::warning("Serializer", "{}", text);
    warnings_.push_back(std::move(text));
}

void Serializer::checkRoot() const {
    if (!isAlive(nodes_, root_, generation_)) throw Error("Configuration root has expired or is retiring");
}

std::filesystem::path Serializer::resolveProfilePath(const std::optional<std::string>& profile) {
    if (!profile || profile->empty()) return std::filesystem::path("user/runtime.yaml");
    const std::filesystem::path path(*profile);
    if (profile->find('/') == std::string::npos && profile->find('\\') == std::string::npos && path.extension().empty())
        return std::filesystem::path("user") / (*profile + ".yaml");
    return path;
}

void Serializer::buildPackageBranches(std::string_view onlyPackage) {
    if (onlyPackage.empty()) return;
    const auto* cand = nodes_.packages ? nodes_.packages->findCandidate(onlyPackage) : nullptr;
    const BlueprintId bp = (cand && cand->compositionBlueprint != InvalidBlueprintId)
                               ? cand->compositionBlueprint
                               : nodes_.blueprints.resolve(onlyPackage);
    if (bp == InvalidBlueprintId) return;
    const bool autoStart = cand ? cand->manifest.autoStart : true;
    const std::string bpName = nodes_.blueprints.require(bp).name;

    const Since since{nodes_.registry.lastGeneration(), nodes_.exports.size()};
    std::vector<NodeId> addedNodes;
    {
        ScopedFlag guardApplying{applying_, true};
        if (autoStart) {
            if (!hasActiveRoot(bp, "")) addedNodes.push_back(nodes_.builder.add(root_, bp, ""));
        } else {
            for (const auto& name : projectExplicitNames(onlyPackage))
                if (!hasActiveRoot(bp, name)) addedNodes.push_back(nodes_.builder.add(root_, bp, name));
            const auto checkUserNames = [&](const std::string& key) {
                if (key.empty()) return;
                const auto it = inactivePackages_.find(key);
                if (it == inactivePackages_.end()) return;
                for (const auto& name : collectExplicitNames(it->second)) {
                    if (hasActiveRoot(bp, name)) continue;
                    const NodeId id = nodes_.builder.add(root_, bp, name);
                    declarations_.insert_or_assign(id, nodes_.registry.generation(id));
                    addedNodes.push_back(id);
                }
            };
            checkUserNames(std::string(onlyPackage));
            if (bpName != onlyPackage) checkUserNames(bpName);
        }
    }
    if (addedNodes.empty()) return;

    for (const NodeId id : addedNodes) {
        const auto& node = nodes_.registry.require(id);
        if (node.state == NodeState::Active && packageRoot(node.bp))
            startupBranches_.emplace(id, nodes_.registry.generation(id));
    }
    bindNewFileVariants(since);

    Layer projectSlice, userSlice;
    projectSlice.project = true;
    const auto collectConfig = [&](const std::string& key) {
        if (key.empty()) return;
        if (const auto it = project_.tree.find(key); it != project_.tree.end() && !projectSlice.tree.contains(key)) {
            projectSlice.tree.emplace(key, copy(it->second));
            const std::string prefix = key + ".";
            for (const auto& [ok, ov] : project_.origins)
                if (ok == key || ok.starts_with(prefix)) projectSlice.origins.emplace(ok, ov);
        }
        if (const auto it = inactivePackages_.find(key); it != inactivePackages_.end()) {
            userSlice.tree.try_emplace(key, copy(it->second));
            inactivePackages_.erase(it);
        }
    };
    collectConfig(std::string(onlyPackage));
    if (bpName != onlyPackage) collectConfig(bpName);
    if (!projectSlice.tree.empty()) apply(projectSlice, {}, true);
    remember(since.exports);
    if (!userSlice.tree.empty()) apply(userSlice, {}, true);
    seen_ = {nodes_.registry.lastGeneration(), nodes_.exports.size()};
    for (const NodeId branchId : addedNodes) {
        for (const NodeId svcNode : nodes_.ops.services(branchId)) {
            auto* service = nodes_.ops.service(svcNode);
            if (service && !service->running() && service->launch() == ServiceLaunch::Worker) service->start();
        }
    }
}

void Serializer::applyUserLayer(const std::filesystem::path& input, bool allowMissing) {
    if (allowMissing && !std::filesystem::exists(input)) {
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

void Serializer::boot(std::optional<std::string> profile) {
    checkRoot();
    auto suppress = nodes_.mutations.suppress();
    warnings_.clear();
    warned_.clear();
    waiting_.clear();
    added_ = false;

    const std::filesystem::path profilePath = resolveProfilePath(profile);
    std::unordered_map<std::string, bool> packageOverrides;

    const auto readPackageOverrides = [&](const Object& tree) {
        if (const auto pkgIt = tree.find("Packages"); pkgIt != tree.end()) {
            if (const auto* pkgObj = asObject(pkgIt->second)) {
                for (const auto& [pkgId, val] : *pkgObj)
                    if (val.is<bool>()) packageOverrides[pkgId] = val.require<bool>();
            }
        } else if (const auto fsIt = tree.find("FileSet"); fsIt != tree.end()) {
            if (const auto* fsObj = asObject(fsIt->second))
                if (const auto nestedIt = fsObj->find("Packages"); nestedIt != fsObj->end())
                    if (const auto* pkgObj = asObject(nestedIt->second))
                        for (const auto& [pkgId, val] : *pkgObj)
                            if (val.is<bool>()) packageOverrides[pkgId] = val.require<bool>();
        }
    };

    const auto startupFile = projectDirectory_ / "Startup.toml";
    if (std::filesystem::is_regular_file(startupFile)) {
        const auto doc = io_.read(startupFile);
        readPackageOverrides(doc.root());
    }
    const auto projectPackageOverrides = packageOverrides;
    std::optional<Document> profileDoc;
    const Object* profileLattice = nullptr;
    if (std::filesystem::is_regular_file(profilePath)) {
        profileDoc = io_.read(profilePath);
        if (const auto* section = profileDoc->get("Lattice")) {
            profileLattice = asObject(*section);
            if (!profileLattice) throw Error("'Lattice' must be a table in '{}'", profilePath.string());
            readPackageOverrides(*profileLattice);
        }
    }

    if (nodes_.packages != nullptr) {
        for (const auto& [pkgId, enabled] : packageOverrides) {
            if (nodes_.packages->findCandidate(pkgId))
                nodes_.packages->configureCandidate(pkgId, enabled);
            else
                warn(std::format("Unknown package '{}' in startup configuration", pkgId));
        }
        nodes_.packages->checkCandidates();
        nodes_.packages->loadCandidates();
        nodes_.ops.maintain();

        // Phase 1: auto-start packages that do not depend on explicit packages before indexing project variants,
        // so Theme/Wgui/CLI/Actions register their FileVariants/FileSet receivers first.
        auto batch = nodes_.builder.begin();
        bool anyAdded = false;
        for (const PackageCandidate* cand : nodes_.packages->queue()) {
            if (!cand || cand->status != LoadStatus::Loaded || !cand->manifest.hasComposition ||
                cand->compositionBlueprint == InvalidBlueprintId || !cand->manifest.autoStart)
                continue;
            std::unordered_set<std::string> visiting;
            if (dependsOnExplicit(*nodes_.packages, *cand, visiting)) continue;
            if (!hasActiveRoot(cand->compositionBlueprint, "")) {
                batch.add(root_, cand->compositionBlueprint, "");
                anyAdded = true;
            }
        }
        if (anyAdded) batch.commit();
    }

    // Phase 2: index and compose project variants across all loaded packages + Phase 1 receivers.
    loadProject();
    // Package enablement from Startup.toml + profile was already applied before building startup
    // branches; re-applying project's Packages section here would unload profile-enabled packages
    // and destroy their startup branches.
    project_.tree.erase("Packages");

    // Phase 3: build explicit package instances (and any autoStart packages depending on them) in load order.
    if (nodes_.packages != nullptr) {
        for (const PackageCandidate* cand : nodes_.packages->queue()) {
            if (!cand || cand->status != LoadStatus::Loaded || !cand->manifest.hasComposition ||
                cand->compositionBlueprint == InvalidBlueprintId)
                continue;
            const BlueprintId bp = cand->compositionBlueprint;
            if (cand->manifest.autoStart) {
                if (!hasActiveRoot(bp, "")) nodes_.builder.add(root_, bp, "");
                continue;
            }
            for (const auto& name : projectExplicitNames(cand->manifest.id))
                if (!hasActiveRoot(bp, name)) nodes_.builder.add(root_, bp, name);
            if (profileLattice) {
                if (const auto it = profileLattice->find(cand->manifest.id); it != profileLattice->end()) {
                    for (const auto& name : collectExplicitNames(it->second)) {
                        if (hasActiveRoot(bp, name)) continue;
                        const NodeId id = nodes_.builder.add(root_, bp, name);
                        declarations_.insert_or_assign(id, nodes_.registry.generation(id));
                    }
                }
            }
        }
    }

    startupBranches_.clear();
    for (const auto id : nodes_.registry.children(root_)) {
        const auto& node = nodes_.registry.require(id);
        if (node.state == NodeState::Active && packageRoot(node.bp))
            startupBranches_.emplace(id, nodes_.registry.generation(id));
    }

    loaded_ = true;
    apply(project_, {}, true);
    remember(0);
    if (!packageOverrides.empty()) {
        const NodeId packagesNode = named(root_, "Packages");
        if (packagesNode != InvalidNodeId) {
            for (const auto& [pkgId, _] : packageOverrides) {
                if (const ExportId enabledId = nodes_.exports.find(packagesNode, pkgId); enabledId != InvalidExportId) {
                    const auto projIt = projectPackageOverrides.find(pkgId);
                    const bool projectDefault = projIt != projectPackageOverrides.end() ? projIt->second : false;
                    baseline_.insert_or_assign(enabledId, Baseline{Value{projectDefault}, {}});
                }
            }
        }
    }
    applyUserLayer(profilePath, true);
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
    applyUserLayer(input, !path && !document_);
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

bool Serializer::explicitPackage(BlueprintId id) const {
    if (!nodes_.packages || id == InvalidBlueprintId) return false;
    for (const auto& [_, cand] : nodes_.packages->candidates())
        if (cand.compositionBlueprint == id && !cand.manifest.autoStart) return true;
    return false;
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

bool Serializer::hasActiveRoot(BlueprintId bp, std::string_view name) const {
    for (const auto child : nodes_.registry.children(root_)) {
        const auto& node = nodes_.registry.require(child);
        if (node.state != NodeState::Retiring && node.bp == bp && node.name == name) return true;
    }
    return false;
}

std::vector<std::string> Serializer::projectExplicitNames(std::string_view pkgId) const {
    std::vector<std::string> names;
    for (const auto& [_, section] : variants_.sections()) {
        if (section.keys.size() < 2 || section.keys[0] != pkgId) continue;
        names.push_back(section.keys[1]);
    }
    std::ranges::sort(names);
    names.erase(std::ranges::unique(names).begin(), names.end());
    return names;
}

bool Serializer::member(const std::vector<NodeId>& instances, std::string_view key) const {
    for (auto instance : instances)
        if (nodes_.exports.find(instance, key) != InvalidExportId || named(instance, key) != InvalidNodeId) return true;
    BlueprintId keyType = InvalidBlueprintId;
    try {
        keyType = type(key);
    } catch (const Exception<Blueprints>&) { return false; }
    if (keyType == InvalidBlueprintId) return false;
    for (auto instance : instances) {
        for (auto child : nodes_.registry.children(instance))
            if (isType(child, keyType)) return true;
        // A catalog type names children to build, even before the first of them exists.
        if (buildable(keyType, key) != InvalidBlueprintId) return true;
    }
    return false;
}

Table* Serializer::table(NodeId node) const {
    const auto api = nodes_.blueprints.find<Table>();
    return api == InvalidBlueprintId ? nullptr : static_cast<Table*>(nodes_.factory.resolve(node, api));
}

bool Serializer::hasPendingFileVariant(NodeId node) const {
    for (const auto& [id, ch] : choices_) {
        if (ch.receiver == InvalidNodeId) continue;
        const auto* recv = fileReceiver(ch);
        if (recv && recv->selected().empty() && nodes_.ops.isUnder(node, ch.node)) return true;
    }
    return false;
}

bool Serializer::clearTableOverridesUnder(NodeId owner) {
    bool cleared = false;
    for (auto it = tableOverrides_.begin(); it != tableOverrides_.end();) {
        if (nodes_.registry.get(it->first) && nodes_.ops.isUnder(it->first, owner)) {
            it = tableOverrides_.erase(it);
            cleared = true;
        } else {
            ++it;
        }
    }
    return cleared;
}

void Serializer::applyDeferredTablePatches(NodeId under) {
    std::vector<NodeId> ready;
    for (const auto& [nodeId, entry] : tableOverrides_) {
        if (!entry.deferredPatch || !isAlive(nodes_, nodeId, entry.generation)) continue;
        if (under != InvalidNodeId && !nodes_.ops.isUnder(nodeId, under)) continue;
        ready.push_back(nodeId);
    }
    for (const auto nodeId : ready) {
        auto it = tableOverrides_.find(nodeId);
        if (it == tableOverrides_.end() || !it->second.deferredPatch) continue;
        auto patch = std::move(*it->second.deferredPatch);
        it->second.deferredPatch.reset();
        auto keys = std::move(it->second.deferredKeys);
        auto loc = std::move(it->second.deferredWhere);
        applyTablePatch(nodeId, patch, keys, loc, false);
        if (auto after = tableOverrides_.find(nodeId); after != tableOverrides_.end() && after->second.empty())
            tableOverrides_.erase(after);
    }
}

void Serializer::applyTablePatch(NodeId node, const Object& patch, const std::string& keys, const std::string& loc,
                                 bool project) {
    const auto colNames = tableColumnNames(node);
    const auto rowKeysOpt = tableRowKeys(node);
    const std::string keyCol = colNames.empty() ? std::string{} : colNames.front();
    const size_t total = rowKeysOpt ? rowKeysOpt->size() : 0;

    std::unordered_map<std::string, std::vector<size_t>> byKey;
    if (rowKeysOpt) {
        for (size_t i = 0; i < rowKeysOpt->size(); ++i)
            if (!(*rowKeysOpt)[i].empty()) byKey[(*rowKeysOpt)[i]].push_back(i);
    }

    auto& entry = tableOverrides_[node];
    entry.generation = nodes_.registry.generation(node);
    auto preserve = [&](const std::string& rowKey, const std::string& colName, const Value& val) {
        if (project) return;
        auto [it, inserted] = entry.unapplied.try_emplace(rowKey, Object{});
        if (asObject(it->second)) std::get<ObjectPtr>(it->second)->insert_or_assign(colName, cloneValue(val));
    };
    auto preserveRow = [&](const std::string& rowKey, const Object& rowObj) {
        for (const auto& [col, val] : rowObj) preserve(rowKey, col, val);
    };

    std::vector<std::string> sortedRowKeys;
    sortedRowKeys.reserve(patch.size());
    for (const auto& [rowKey, _] : patch) sortedRowKeys.push_back(rowKey);
    std::ranges::sort(sortedRowKeys);

    for (const auto& rowKey : sortedRowKeys) {
        const auto* rowObj = asObject(patch.at(rowKey));
        if (!rowObj) {
            warn(std::format("'{}' is not a table row object{}", join(keys, rowKey), loc));
            continue;
        }
        std::optional<size_t> rowIdx;
        if (const auto found = byKey.find(rowKey); found != byKey.end()) {
            if (found->second.size() > 1) {
                std::string indices;
                for (size_t i = 0; i < found->second.size(); ++i) {
                    if (i) indices += ", ";
                    indices += "#" + std::to_string(found->second[i]);
                }
                warn(std::format("'{}' matches multiple rows ({}){}: skipped", join(keys, rowKey), indices, loc));
                preserveRow(rowKey, *rowObj);
                continue;
            }
            rowIdx = found->second.front();
        } else if (isIndexKey(rowKey)) {
            size_t parsed = 0;
            try {
                parsed = std::stoull(rowKey.substr(1));
            } catch (...) { parsed = total; }
            if (parsed < total) rowIdx = parsed;
        }

        if (!rowIdx) {
            warn(std::format("'{}' matches no row in table{}", join(keys, rowKey), loc));
            preserveRow(rowKey, *rowObj);
            continue;
        }

        const std::string prePatchKey =
            (rowKeysOpt && *rowIdx < rowKeysOpt->size()) ? (*rowKeysOpt)[*rowIdx] : std::string{};
        std::vector<std::pair<std::string, size_t>> orderedCols;
        orderedCols.reserve(rowObj->size());
        std::optional<std::pair<std::string, size_t>> keyColEdit;
        for (const auto& [colName, val] : *rowObj) {
            size_t foundCol = colNames.size();
            for (size_t i = 0; i < colNames.size(); ++i) {
                if (colNames[i] == colName || sameName(colNames[i], colName)) {
                    foundCol = i;
                    break;
                }
            }
            if (foundCol == colNames.size()) {
                warn(std::format("'{}' has no column '{}'{}", keys, colName, loc));
                preserve(rowKey, colName, val);
                continue;
            }
            if (!keyCol.empty() && foundCol == 0)
                keyColEdit = {colName, foundCol};
            else
                orderedCols.emplace_back(colName, foundCol);
        }
        std::ranges::sort(orderedCols, [](const auto& a, const auto& b) { return a.first < b.first; });
        if (keyColEdit) orderedCols.push_back(std::move(*keyColEdit));

        for (const auto& [colName, colIdx] : orderedCols) {
            const auto& val = rowObj->at(colName);
            const auto baseline = tableReadCell(node, int64_t(*rowIdx), colIdx);
            try {
                tableSetCell(node, int64_t(*rowIdx), colNames[colIdx], val);
            } catch (const std::exception& error) {
                warn(std::format("'{}' row '{}' column '{}' not applied{}: {}", keys, rowKey, colName, loc,
                                 error.what()));
                preserve(rowKey, colName, val);
                continue;
            }
            const auto after = tableReadCell(node, int64_t(*rowIdx), colIdx);
            if (!project && baseline && after && !valuesEqual(*baseline, *after)) {
                auto& rowOverride = entry.rows[int64_t(*rowIdx)];
                if (!rowOverride.hasKey && !colNames.empty()) {
                    rowOverride.configuredKey = prePatchKey;
                    rowOverride.hasKey = true;
                }
                rowOverride.cells.insert_or_assign(colNames[colIdx],
                                                   CellOverride{cloneValue(*baseline), cloneValue(*after)});
            }
        }
    }
    if (entry.empty()) tableOverrides_.erase(node);
}

bool Serializer::value(NodeId node, const Value& supplied, const std::string& keys, const Scope& scope) {
    auto* target = table(node);
    if (!target) return false;
    if (const auto* data = asObject(supplied)) {
        if (!isInlineTable(*data) && !data->empty()) {
            const auto rowKeys = tableRowKeys(node);
            for (const auto& [key, item] : *data) {
                if (member({node}, key)) {
                    if (asObject(item) && rowKeys && std::ranges::contains(*rowKeys, key)) {
                        warn(std::format("'{}' is ambiguous{}: matches both member '{}' and table row '{}'",
                                         join(keys, key), where(scope, join(keys, key)), key, key));
                    }
                    return false;
                }
            }
            if (std::ranges::all_of(*data, [](const auto& kv) { return asObject(kv.second) != nullptr; })) {
                if (!fresh(node, scope)) return true;
                if (!scope.layer.project && hasPendingFileVariant(node)) {
                    auto& entry = tableOverrides_[node];
                    entry.generation = nodes_.registry.generation(node);
                    entry.deferredPatch = cloneObject(*data);
                    entry.deferredKeys = keys;
                    entry.deferredWhere = where(scope, keys);
                    return true;
                }
                applyTablePatch(node, *data, keys, where(scope, keys), scope.layer.project);
                return true;
            }
            return false;
        }
        for (const auto& [key, item] : *data)
            if (member({node}, key)) return false;
    }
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
            const auto rowsAction = ownedAction(node, "rows");
            const auto addRowAction = ownedAction(node, "addRow");
            const auto setAction = ownedAction(node, "set");
            if (rowsAction != InvalidExportId && addRowAction != InvalidExportId && setAction != InvalidExportId)
                fillViaActions(nodes_, node, rowsAction, addRowAction, setAction, tableColumnNames(node), data);
            else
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

void Serializer::applyAliasEntry(NodeId owner, const std::string& name, const Value& spec, const std::string& path,
                                 const Scope& scope) {
    if (const auto id = nodes_.exports.find(owner, name); id != InvalidExportId) {
        param(owner, id, name, spec, path.size() > name.size() ? path.substr(0, path.size() - name.size() - 1) : "",
              scope);
        return;
    }
    std::string target;
    std::vector<Value> boundArgs;
    if (parseAliasSpec(spec, target, boundArgs)) {
        const auto result = ExportsView{nodes_}.addAlias(owner, name, target, boundArgs);
        if (result) {
            if (!scope.layer.project)
                if (const auto id = nodes_.exports.find(owner, name); id != InvalidExportId)
                    overrides_.insert_or_assign(id, saved(id));
        } else if (result.rejection().code == ParamError::Link) {
            if (const auto id = nodes_.exports.find(owner, name); id != InvalidExportId)
                scope.links.insert_or_assign(id, Waiting{id, copy(spec), path, where(scope, path)});
        } else {
            warn(std::format("'{}' not applied{}: {}", path, where(scope, path), result.rejection().message));
        }
        return;
    }
    warn(std::format("'{}' names no parameter, branch or type{}: skipped", path, where(scope, path)));
}

void Serializer::applyAliases(NodeId owner, const Array& entries, const std::string& keys, const Scope& scope) {
    for (const auto& item : entries) {
        const auto* entry = asObject(item);
        if (!entry || entry->size() != 1) {
            warn(std::format("'{}' expected single-key alias entry{}: skipped", keys, where(scope, keys)));
            continue;
        }
        const auto& [name, spec] = *entry->begin();
        std::string target;
        std::vector<Value> boundArgs;
        if (parseAliasSpec(spec, target, boundArgs)) {
            applyAliasEntry(owner, name, spec, join(keys, name), scope);
        } else {
            visit(owner, *entry, keys, scope);
        }
    }
}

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
            // Restore the project section before applying user values to its children.
            const auto choice = choices_.find(id);
            if (!scope.layer.project && !asObject(value) && choice != choices_.end()) {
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
                if (nodes_.registry.require(child).state == NodeState::Active && item.is<Array>() &&
                    nodes_.exports.allowsAliases(child)) {
                    applyAliases(child, item.require<Array>(), path, scope);
                    continue;
                }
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
            if (item.is<Array>() && buildable(childType, name) != InvalidBlueprintId) {
                Object children;
                std::vector<std::string> order;
                for (const auto& declared : item.require<Array>()) {
                    const auto* entry = asObject(declared);
                    if (!entry || entry->size() != 1) break;
                    const auto& [key, fields] = *entry->begin();
                    if (key.empty() || (!asObject(fields) && !fields.is<Array>()) ||
                        !children.emplace(key, fields).second)
                        break;
                    order.push_back(key);
                }
                if (!order.empty() && order.size() == item.require<Array>().size()) {
                    instances(owner, childType, name, children, path, scope, order);
                    continue;
                }
            }
        }
        if (childType == InvalidBlueprintId || !branch) {
            if (owner == root_ && branch &&
                (nodes_.packages && nodes_.packages->findCandidate(name) &&
                 nodes_.packages->findCandidate(name)->status != LoadStatus::Loaded)) {
                if (!scope.layer.project && scope.since.generation == 0)
                    inactivePackages_.insert_or_assign(name, copy(item));
                continue;
            }
            late.push_back(name);
            continue;
        }
        instances(owner, childType, name, *branch, path, scope);
    }
    // A choice among children (cameras of a scene) appears with its second candidate, built just above.
    for (const auto& name : late) {
        if (const auto id = nodes_.exports.find(owner, name); id != InvalidExportId) {
            choices.emplace_back(name, id);
            continue;
        }
        const auto path = join(keys, name);
        if (nodes_.exports.allowsAliases(owner)) {
            std::string target;
            std::vector<Value> boundArgs;
            if (parseAliasSpec(config.at(name), target, boundArgs)) {
                applyAliasEntry(owner, name, config.at(name), path, scope);
                continue;
            }
        }
        warn(std::format("'{}' names no parameter, branch or type{}: skipped", path, where(scope, path)));
    }
    for (const auto& [name, id] : choices) param(owner, id, name, config.at(name), keys, scope);
}

void Serializer::param(NodeId owner, ExportId id, const std::string& name, const Value& supplied,
                       const std::string& keys, const Scope& scope) {
    const auto path = join(keys, name);
    if (nodes_.exports.isAlias(id)) {
        if (id >= scope.since.exports) {
            const auto result = write(id, supplied);
            if (!result && result.rejection().code == ParamError::Link)
                scope.links.insert_or_assign(id, Waiting{id, copy(supplied), path, where(scope, path)});
            else if (!result)
                warn(std::format("'{}' not applied{}: {}", path, where(scope, path), result.rejection().message));
        }
        return;
    }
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
    const bool startupPackage = owner == root_ && packageRoot(type) && !explicitPackage(type);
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
        const bool allTables =
            !all.empty() && std::ranges::all_of(all, [&](NodeId id) { return table(id) != nullptr; });
        for (const auto& [key, value] : config) {
            const auto existing = [&](NodeId id) { return nodes_.registry.require(id).name == key; };
            if ((asObject(value) || (!allTables && isSingleKeyObjectArray(value))) &&
                (std::ranges::any_of(all, existing) || !member(all, key)))
                names.push_back(key);
            else
                common.emplace(key, value);
        }
        std::ranges::sort(names);
    }
    // A branch of a package starts automatically or from explicit root sections: the project layer configures every
    // instance and builds none, not even one to try whether a key names an instance.
    if (all.empty() && scope.layer.project && branchOfPackage(build)) {
        if (!names.empty() && !explicitPackage(build))
            warn(std::format("'{}' is a key of every {} and no instance exists to take it{}: skipped",
                             join(keys, names.front()), key, where(scope, join(keys, names.front()))));
        return;
    }
    if (!all.empty() && order.empty() && std::ranges::all_of(all, [&](NodeId id) { return table(id) != nullptr; }) &&
        std::ranges::none_of(config,
                             [&](const auto& kv) {
                                 return std::ranges::any_of(
                                            all,
                                            [&](NodeId id) { return nodes_.registry.require(id).name == kv.first; }) ||
                                        member(all, kv.first);
                             }) &&
        (isInlineTable(config) ||
         std::ranges::all_of(config, [](const auto& kv) { return asObject(kv.second) != nullptr; }))) {
        for (auto instance : all) value(instance, Value{config}, keys, scope);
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
        if (const auto* own = asObject(value)) {
            if (!this->value(instance, value, path, scope)) visit(instance, *own, path, scope);
        } else if (value.is<Array>() && nodes_.exports.allowsAliases(instance)) {
            applyAliases(instance, value.require<Array>(), path, scope);
        }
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
