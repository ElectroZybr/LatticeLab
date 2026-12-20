#include "Inspector.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <glm/glm.hpp>
#include <type_traits>
#include <variant>

namespace Wgui {
namespace {
using Lattice::Array;
using Lattice::Object;
using Lattice::Value;

constexpr std::array StateNames = {"ready", "connecting", "stalled", "lost", "failed", "left", "offline"};
constexpr std::array ErrorCodes = {"Type", "Range", "Choice", "Length", "Invalid", "Link"};

bool isNull(const Value& value) { return value.is<std::string>() && !std::get<Lattice::StringPtr>(value); }

template<int N>
std::optional<Value> coerceVector(const Value& input) {
    if (input.is<glm::vec<N, float>>()) return input;
    if (!input.is<Array>()) return std::nullopt;
    const auto& ptr = std::get<Lattice::ArrayPtr>(input);
    if (!ptr || ptr->size() != N) return std::nullopt;
    glm::vec<N, float> vector{};
    for (int i = 0; i < N; ++i) {
        const auto& element = (*ptr)[i];
        if (element.is<double>())
            vector[i] = static_cast<float>(element.get<double>());
        else if (element.is<int64_t>())
            vector[i] = static_cast<float>(element.get<int64_t>());
        else
            return std::nullopt;
    }
    return Value(vector);
}

Failure failure(std::string_view code, std::string message) { return Failure(std::string(code), std::move(message)); }

Value rulesToValue(const Lattice::ParamRules& rules) {
    Object result;
    if (rules.min) result.emplace("min", Value{*rules.min});
    if (rules.max) result.emplace("max", Value{*rules.max});
    if (rules.maxLength) result.emplace("maxLength", Value{static_cast<int64_t>(*rules.maxLength)});
    if (rules.locked) result.emplace("locked", Value{true});
    if (!rules.choices.empty()) {
        Array choices;
        choices.reserve(rules.choices.size());
        for (const auto& choice : rules.choices) choices.push_back(choice);
        result.emplace("choices", Value{std::move(choices)});
    }
    return Value{std::move(result)};
}

Lattice::ParamResult setRange(const Lattice::ExportsView& exports, Lattice::ExportId id, const Value& shape,
                              const Object& settings) {
    const auto rangeIt = settings.find("range");
    if (rangeIt == settings.end() || !rangeIt->second.is<Array>() || !std::get<Lattice::ArrayPtr>(rangeIt->second) ||
        settings.size() != (settings.contains("value") ? 2u : 1u))
        return Lattice::reject(Lattice::ParamError::Type, "expected a range array and an optional value");
    const auto& range = *std::get<Lattice::ArrayPtr>(rangeIt->second);
    std::optional<Value> next;
    if (const auto valueIt = settings.find("value"); valueIt != settings.end()) {
        const auto& value = valueIt->second;
        if (value.is<std::string>()) {
            const auto& ptr = std::get<Lattice::StringPtr>(value);
            if (ptr && ptr->starts_with('&')) next = value;
        }
        if (!next) next = coerceValue(value, shape);
        if (!next) return Lattice::reject(Lattice::ParamError::Type, "value must have the parameter's type");
    }
    if (range.empty()) return exports.resetRange(id, next);
    if (range.size() != 2) return Lattice::reject(Lattice::ParamError::Range, "range requires two endpoints");
    auto min = coerceValue(range[0], shape), max = coerceValue(range[1], shape);
    if (!min || !max)
        return Lattice::reject(Lattice::ParamError::Type, "range endpoints must have the parameter's type");
    return exports.setRange(id, {std::move(*min), std::move(*max)}, next);
}

void accept(const Lattice::ParamResult& result) {
    if (result) return;
    const auto& rejection = result.rejection();
    throw Failure(std::string(ErrorCodes[static_cast<size_t>(rejection.code)]), rejection.message, rejection.begin,
                  rejection.end, rejection.expected);
}
} // namespace

std::optional<Value> coerceValue(const Value& input, const Value& shape) {
    return std::visit(
        [&input](const auto& item) -> std::optional<Value> {
            using T = std::decay_t<decltype(item)>;
            if constexpr (std::is_same_v<T, Lattice::StringPtr>) {
                // An empty string pointer takes any value: an action argument of type Value, a cell without a form.
                if (!item) return isNull(input) ? std::nullopt : std::optional<Value>(input);
                return (input.is<std::string>() && !isNull(input)) ? std::optional<Value>(input) : std::nullopt;
            } else if constexpr (std::is_same_v<T, int64_t>)
                return input.is<int64_t>() ? std::optional<Value>(input) : std::nullopt;
            else if constexpr (std::is_same_v<T, double>) {
                if (input.is<double>()) return input;
                if (input.is<int64_t>()) return Value(static_cast<double>(input.get<int64_t>()));
                return std::nullopt;
            } else if constexpr (std::is_same_v<T, bool>)
                return input.is<bool>() ? std::optional<Value>(input) : std::nullopt;
            else if constexpr (std::is_same_v<T, glm::vec2>)
                return coerceVector<2>(input);
            else if constexpr (std::is_same_v<T, glm::vec3>)
                return coerceVector<3>(input);
            else if constexpr (std::is_same_v<T, glm::vec4>)
                return coerceVector<4>(input);
            else if constexpr (std::is_same_v<T, Lattice::ArrayPtr>)
                return (input.is<Array>() && std::get<Lattice::ArrayPtr>(input)) ? std::optional<Value>(input)
                                                                                 : std::nullopt;
            else
                return (input.is<Object>() && std::get<Lattice::ObjectPtr>(input)) ? std::optional<Value>(input)
                                                                                   : std::nullopt;
        },
        static_cast<const Value::variant&>(shape));
}

std::string_view typeName(const Value& value) {
    static constexpr std::string_view names[] = {"string", "int",  "float", "bool",  "vec2",
                                                 "vec3",   "vec4", "array", "object"};
    return names[value.index()];
}

Inspector::Inspector(Lattice::ExportsView exports, Lattice::TreeView tree, Lattice::StatusView statuses,
                     Lattice::NodeId root)
    : exports_(exports), tree_(tree), statuses_(statuses), root_(tree.root(root)) {}

Value Inspector::tree() const {
    Array nodes;
    for (const auto& entry : tree_.subtree(root_)) {
        const auto info = tree_.info(entry.id);
        Object node{{"id", Value{static_cast<int64_t>(info.id)}},
                    {"parent", Value{static_cast<int64_t>(info.parent)}},
                    {"depth", Value{static_cast<int64_t>(entry.depth)}},
                    {"name", Value{info.name}},
                    {"type", Value{std::string(info.type)}},
                    {"implementation", Value{std::string(info.implementation)}},
                    {"retiring", Value{info.state == Lattice::NodeState::Retiring}}};
        if (const auto status = statuses_.status(entry.id)) {
            node.emplace("status",
                         Value{Object{{"state", Value{std::string(StateNames[static_cast<size_t>(status->state)])}},
                                      {"detail", Value{status->detail}}}});
        }
        nodes.push_back(Value{std::move(node)});
    }
    return Value{std::move(nodes)};
}

Value Inspector::pending() const {
    Array choices;
    for (const auto& choice : exports_.pending()) {
        Array options;
        options.reserve(choice.options.size());
        for (const auto& option : choice.options) options.push_back(Value{option});
        choices.push_back(Value{Object{{"branch", Value{static_cast<int64_t>(choice.branch)}},
                                       {"param", Value{static_cast<int64_t>(choice.param)}},
                                       {"name", Value{choice.name}},
                                       {"options", Value{std::move(options)}}}});
    }
    return Value{std::move(choices)};
}

Value Inspector::describe(Lattice::ExportId id) const {
    Object result{{"id", Value{static_cast<int64_t>(id)}}, {"name", Value{std::string(exports_.name(id))}}};
    const auto lnk = link(id);
    if (exports_.kind(id) == Lattice::ExportKind::Param) {
        result.emplace("kind", Value{std::string("param")});
        const auto current = exports_.value(id);
        result.emplace("value", current ? *current : Value{});
        result.emplace("type", current ? Value{std::string(typeName(*current))} : Value{});
        result.emplace("rules", rulesToValue(exports_.rules(id)));
        if (const auto u = describeUnit(exports_.unit(id)); !isNull(u)) result.emplace("unit", u);
        result.emplace("link", lnk ? *lnk : Value{});
        return Value{std::move(result)};
    }
    result.emplace("kind", Value{std::string("action")});
    result.emplace("required", Value{static_cast<int64_t>(exports_.requiredArguments(id))});
    Array arguments;
    const auto types = exports_.argumentTypes(id);
    const auto names = exports_.argumentNames(id);
    for (size_t i = 0; i < types.size(); ++i)
        arguments.push_back(Value{Object{{"name", Value{std::string(i < names.size() ? names[i] : "")}},
                                         {"type", Value{std::string(typeName(types[i]))}}}});
    result.emplace("arguments", Value{std::move(arguments)});
    result.emplace("link", lnk ? *lnk : Value{});
    return Value{std::move(result)};
}

Value Inspector::node(Lattice::NodeId id) const {
    if (!tree_.contains(id)) throw failure("NotFound", std::format("No node #{}", id));
    const auto info = tree_.info(id);
    Array exports;
    Array tables;
    for (const auto exportId : exports_.owned(id)) {
        if (exports_.kind(exportId) == Lattice::ExportKind::Table) {
            if (auto description = describeTable(exportId); !isNull(description))
                tables.push_back(std::move(description));
        } else {
            exports.push_back(describe(exportId));
        }
    }
    Object result{{"id", Value{static_cast<int64_t>(id)}},
                  {"path", Value{tree_.path(id)}},
                  {"name", Value{info.name}},
                  {"type", Value{std::string(info.type)}},
                  {"implementation", Value{std::string(info.implementation)}},
                  {"exports", Value{std::move(exports)}}};
    if (!tables.empty()) result.emplace("tables", Value{std::move(tables)});
    return Value{std::move(result)};
}

Lattice::ExportId Inspector::ownedAction(Lattice::NodeId id, std::string_view name) const {
    for (const auto exportId : exports_.owned(id))
        if (exports_.kind(exportId) == Lattice::ExportKind::Action && exports_.name(exportId) == name) return exportId;
    return Lattice::InvalidExportId;
}

Value Inspector::call(Lattice::ExportId id, std::vector<Value> arguments) const {
    const auto resolved = resolve(id);
    if (!resolved.invoke) throw failure("Type", "Not an action");
    Lattice::ActionContext context;
    resolved.invoke(resolved.object, context, arguments);
    for (const auto& item : context.output())
        if (const auto* value = std::get_if<Value>(&item)) return *value;
    return {};
}

Value Inspector::describeUnit(uint16_t id) const {
    if (id == 0u) return {};
    Lattice::NodeId unitsNode = Lattice::InvalidNodeId;
    for (const auto child : tree_.children(root_)) {
        const auto info = tree_.info(child);
        if (info.state == Lattice::NodeState::Active && (info.type == "Units" || info.name == "Units")) {
            unitsNode = child;
            break;
        }
    }
    if (unitsNode != Lattice::InvalidNodeId) {
        if (const auto action = ownedAction(unitsNode, "describe"); action != Lattice::InvalidExportId) {
            try {
                if (auto u = call(action, {Value{static_cast<int64_t>(id)}}); !isNull(u)) return u;
            } catch (const std::exception&) {}
        }
    }
    const std::string_view sym = exports_.unitSymbol(id);
    if (sym.empty()) return {};
    return Value{Object{{"id", Value{static_cast<int64_t>(id)}},
                        {"symbol", Value{std::string(sym)}},
                        {"name", Value{std::string(sym)}},
                        {"quantity", Value{std::string{}}},
                        {"scale", Value{1.0}},
                        {"offset", Value{0.0}},
                        {"displayBase", Value{std::string(sym)}},
                        {"displayPrefix", Value{std::string{}}},
                        {"units", Value{Array{}}},
                        {"prefixes", Value{Array{}}}}};
}

Value Inspector::describeTable(Lattice::ExportId id) const {
    if (exports_.owner(id) == Lattice::InvalidNodeId || exports_.kind(id) != Lattice::ExportKind::Table) return {};
    try {
        const auto info = exports_.tableColumns(id);
        Array described;
        described.reserve(info.size());
        for (const auto& col : info) {
            Object obj{{"name", Value{col.name}},
                       {"type", Value{col.type}},
                       {"editable", Value{col.editable}},
                       {"readable", Value{col.readable}}};
            if (!col.unit.empty()) obj.emplace("unit", Value{col.unit});
            described.push_back(Value{std::move(obj)});
        }
        const auto* tbl = exports_.table(id);
        return Value{Object{{"id", Value{static_cast<int64_t>(id)}},
                            {"name", Value{std::string(exports_.name(id))}},
                            {"columns", Value{std::move(described)}},
                            {"canAddRow", Value{tbl && tbl->canAddRow()}},
                            {"canRemoveRow", Value{tbl && tbl->canRemoveRow()}}}};
    } catch (const std::exception&) {
        return {}; // a table that cannot describe itself now is omitted
    }
}

Value Inspector::rows(Lattice::ExportId id, int64_t first, int64_t count) const {
    if (exports_.owner(id) == Lattice::InvalidNodeId) throw failure("NotFound", std::format("No export #{}", id));
    if (exports_.kind(id) != Lattice::ExportKind::Table) throw failure("Type", "Not a table");
    const size_t beginRow = static_cast<size_t>(std::max<int64_t>(0, first));
    const auto window = exports_.readTableRows(
        id, Lattice::TableWindow{.firstRow = beginRow, .rowCount = static_cast<size_t>(std::max<int64_t>(0, count))});
    Object result{{"total", Value{static_cast<int64_t>(window.totalRows)}},
                  {"first", Value{static_cast<int64_t>(std::min(beginRow, window.totalRows))}},
                  {"rows", Value{window.rows}}};
    // The type of each column as a param's (`float`, `vec3`, …) from the first row: JSON alone loses int/float.
    Array types;
    if (!window.rows.empty())
        for (const auto& cell : window.rows.front().require<Array>())
            types.push_back(isNull(cell) ? Value{} : Value{std::string(typeName(cell))});
    result["types"] = Value{std::move(types)};
    return Value{std::move(result)};
}

void Inspector::setCell(Lattice::ExportId id, int64_t row, const std::string& column, const Value& value) const {
    if (exports_.owner(id) == Lattice::InvalidNodeId) throw failure("NotFound", std::format("No export #{}", id));
    if (exports_.kind(id) != Lattice::ExportKind::Table) throw failure("Type", "Not an editable table");
    if (row < 0) throw failure("Range", std::format("No row {}", row));
    // The cell's current value gives the form of the new one, as a param's value does.
    const auto cols = exports_.tableColumns(id);
    const auto window =
        exports_.readTableRows(id, Lattice::TableWindow{.firstRow = static_cast<size_t>(row), .rowCount = 1});
    if (window.rows.empty()) throw failure("Range", std::format("No row {}", row));
    const auto& cells = window.rows.front().require<Array>();
    std::optional<Value> converted;
    for (size_t index = 0; index < cols.size() && index < cells.size(); ++index)
        if (cols[index].name == column) converted = coerceValue(value, cells[index]);
    if (!converted) throw failure("Type", std::format("Column '{}' does not take this value", column));
    try {
        exports_.setTableCell(id, static_cast<size_t>(row), column, *converted);
    } catch (const Failure&) { throw; } catch (const std::exception& error) {
        throw failure("Invalid", error.what());
    }
}

std::optional<Value> Inspector::link(Lattice::ExportId id) const {
    const auto* found = exports_.link(id);
    if (!found) return std::nullopt;
    const bool broken = found->target == Lattice::InvalidExportId && found->table == Lattice::InvalidExportId;
    return Value{Object{{"name", Value{found->name}}, {"broken", Value{broken}}}};
}

std::optional<Value> Inspector::value(Lattice::ExportId id) const { return exports_.value(id); }

Lattice::ResolvedExport Inspector::resolve(Lattice::ExportId id) const {
    const auto resolved = exports_.resolveExport(id);
    if (!resolved) throw failure("NotFound", std::format("No export #{}", id));
    return resolved;
}

void Inspector::set(Lattice::ExportId id, const Value& value) const {
    const auto resolved = resolve(id);
    if (!resolved.set) throw failure("Type", "Not a param");
    const auto shape = exports_.value(id);
    if (shape && (shape->is<double>() || shape->is<int64_t>()) && value.is<Object>() &&
        std::get<Lattice::ObjectPtr>(value) && value.require<Object>().contains("range")) {
        accept(setRange(exports_, id, *shape, value.require<Object>()));
        return;
    }
    // `&name` links the param to another export (ExportsView::set): it is not a value of the param's type.
    const bool isLink = value.is<std::string>() && !isNull(value) && value.get<std::string>().starts_with('&');
    const auto converted = isLink ? std::optional{value} : shape ? coerceValue(value, *shape) : std::nullopt;
    if (!converted) throw failure("Type", std::format("Expected {}", shape ? typeName(*shape) : "a value"));
    accept(exports_.set(resolved, *converted));
}

void Inspector::setLocked(Lattice::ExportId id, bool locked) const { accept(exports_.setLocked(id, locked)); }

void Inspector::reset(Lattice::ExportId id) const {
    const auto resolved = resolve(id);
    if (!resolved.set) throw failure("Type", "Not a param");
    exports_.reset(resolved);
}

Value Inspector::invoke(Lattice::ExportId id, const Array& arguments) const {
    const auto resolved = resolve(id);
    if (!resolved.invoke) throw failure("Type", "Not an action");
    if (arguments.size() < resolved.requiredArguments || arguments.size() > resolved.argumentTypes.size())
        throw failure("Type", std::format("Expected {} to {} arguments", resolved.requiredArguments,
                                          resolved.argumentTypes.size()));
    std::vector<Value> values;
    for (size_t i = 0; i < arguments.size(); ++i) {
        auto converted = coerceValue(arguments[i], resolved.argumentTypes[i]);
        if (!converted)
            throw failure("Type", std::format("Argument {}: expected {}", i + 1, typeName(resolved.argumentTypes[i])));
        values.push_back(std::move(*converted));
    }
    Lattice::ActionContext context;
    resolved.invoke(resolved.object, context, values);
    Array output;
    for (const auto& item : context.output()) {
        if (const auto* value = std::get_if<Value>(&item))
            output.push_back(*value);
        else
            output.push_back(Value{Object{{"view", Value{std::string(std::get<Lattice::ActionView>(item).type())}}}});
    }
    return Value{std::move(output)};
}

} // namespace Wgui
