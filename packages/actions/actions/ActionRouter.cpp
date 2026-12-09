#include "ActionRouter.hpp"

#include <algorithm>
#include <format>
#include <utility>

#include <lattice-messages/Messages.hpp>
#include <lattice-tools/Exception.hpp>

namespace {
std::pair<size_t, size_t> trimSpan(std::string_view text, size_t begin, size_t end) {
    while (begin < end && (text[begin] == ' ' || text[begin] == '\t')) ++begin;
    while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t')) --end;
    return {begin, end};
}

void requireOk(const Lattice::ParamResult& result) {
    if (!result) throw Lattice::Exception<ActionRouter>("{}", result.rejection().message);
}
}

std::string_view ActionRouter::modeName(ActionMode mode) noexcept {
    switch (mode) {
    case ActionMode::OnPress: return "press";
    case ActionMode::OnHold: return "hold";
    case ActionMode::OnRelease: return "release";
    }
    return "press";
}

std::optional<ActionMode> ActionRouter::parseMode(std::string_view name) noexcept {
    if (name == "press") return ActionMode::OnPress;
    if (name == "hold") return ActionMode::OnHold;
    if (name == "release") return ActionMode::OnRelease;
    return std::nullopt;
}

std::string_view ActionRouter::targetName(Target target) noexcept {
    switch (target) {
    case Target::Action: return "action";
    case Target::Toggle: return "toggle";
    case Target::Add: return "add";
    case Target::Axis: return "axis";
    case Target::Axis2: return "axis2";
    }
    return "action";
}

std::optional<Target> ActionRouter::parseTarget(std::string_view name) noexcept {
    if (name == "action") return Target::Action;
    if (name == "toggle") return Target::Toggle;
    if (name == "add") return Target::Add;
    if (name == "axis") return Target::Axis;
    if (name == "axis2") return Target::Axis2;
    return std::nullopt;
}

ActionRouter::ActionRouter(ExportsView exports, Lattice::NodeId context, std::vector<InputAPI*> inputs)
    : exports(exports), context_(context), target_(context) {
    for (auto* input : inputs)
        if (input) registerInput(*input);
}

InputKind ActionRouter::inputKindFor(Target target) noexcept {
    if (target == Target::Axis) return InputKind::Axis;
    if (target == Target::Axis2) return InputKind::Axis2;
    return InputKind::Button;
}

void ActionRouter::setFlag(BindEntry& entry, BindingFlags flag, bool value) {
    if (value)
        entry.flags |= flag;
    else
        entry.flags &= ~flag;
}

void ActionRouter::registerInput(InputAPI& input) {
    if (std::ranges::find(inputs_, &input) != inputs_.end()) return;
    inputs_.push_back(&input);
    input.registerTriggers(triggers_);
}

void ActionRouter::unregisterInput(InputAPI& input) { std::erase(inputs_, &input); }

Lattice::ParamResult ActionRouter::parseSingleChain(std::string_view expression, size_t offset, InputKind kind,
                                                    TriggerChain& out) {
    out = {};
    size_t begin = 0;

    while (begin <= expression.size()) {
        const size_t sep = expression.find('+', begin);
        const size_t rawEnd = sep == std::string_view::npos ? expression.size() : sep;
        const auto [tokBegin, tokEnd] = trimSpan(expression, begin, rawEnd);
        if (tokBegin == tokEnd)
            return Lattice::reject(Lattice::ParamError::Invalid, "empty trigger token", offset + tokBegin,
                                   offset + tokEnd);

        const auto token = expression.substr(tokBegin, tokEnd - tokBegin);
        const bool isAxisSource = kind != InputKind::Button && out.source == InvalidTriggerId;
        const InputKind tokenKind = isAxisSource ? kind : InputKind::Button;
        TriggerId id = triggers_.find(token);
        if (!TriggerRegistry::valid(id)) id = triggers_.create({.name = std::string(token), .kind = tokenKind});

        if (isAxisSource)
            out.source = id;
        else
            out.triggers.push_back(id);

        if (sep == std::string_view::npos) break;
        begin = sep + 1;
    }

    std::sort(out.triggers.begin(), out.triggers.end());
    out.triggers.erase(std::unique(out.triggers.begin(), out.triggers.end()), out.triggers.end());
    return {};
}

std::optional<ActionRouter::TriggerChain> ActionRouter::parseTriggerChain(std::string_view expression, InputKind kind) {
    const auto [begin, end] = trimSpan(expression, 0, expression.size());
    if (begin == end) return std::nullopt;
    TriggerChain chain;
    if (!parseSingleChain(expression.substr(begin, end - begin), begin, kind, chain)) {
        Lattice::Message::warning("ActionRouter", "invalid trigger chain '{}'", expression);
        return std::nullopt;
    }
    return chain;
}

Lattice::ParamResult ActionRouter::parseTriggerList(std::string_view expression, InputKind kind,
                                                    std::vector<TriggerChain>& out) {
    out.clear();
    const auto [allBegin, allEnd] = trimSpan(expression, 0, expression.size());
    if (allBegin == allEnd) return {};

    size_t begin = 0;
    while (begin <= expression.size()) {
        const size_t comma = expression.find(',', begin);
        const size_t rawEnd = comma == std::string_view::npos ? expression.size() : comma;
        const auto [segBegin, segEnd] = trimSpan(expression, begin, rawEnd);
        if (segBegin == segEnd)
            return Lattice::reject(Lattice::ParamError::Invalid, "empty trigger in bind list", segBegin, segEnd);

        TriggerChain chain;
        if (auto result = parseSingleChain(expression.substr(segBegin, segEnd - segBegin), segBegin, kind, chain);
            !result)
            return result;
        out.push_back(std::move(chain));
        if (comma == std::string_view::npos) break;
        begin = comma + 1;
    }
    return {};
}

void ActionRouter::setTarget(Lattice::NodeId node) {
    const auto next = node == Lattice::InvalidNodeId ? context_ : node;
    if (next == target_) return;
    target_ = next;
    resolveBindings();
}

void ActionRouter::resolve(BindEntry& entry) {
    if (entry.verb.empty()) {
        entry.resolved = {};
        return;
    }
    entry.resolved =
        target_ == Lattice::InvalidNodeId ? exports.resolve(entry.role) : exports.resolve(entry.role, target_);
    if (!entry.resolved) return;

    switch (entry.target) {
    case Target::Action:
        if (!entry.resolved.invoke) entry.resolved = {};
        break;
    case Target::Toggle:
    case Target::Add:
    case Target::Axis:
    case Target::Axis2:
        if (!entry.resolved.get || !entry.resolved.set) entry.resolved = {};
        break;
    }
}

void ActionRouter::resolveBindings() {
    for (auto& entry : bindings_) resolve(entry);
}

bool ActionRouter::any(Lattice::RoleId role, BindingFlags flag) const {
    for (const auto& entry : bindings_)
        if (entry.role == role && hasFlag(entry, flag)) return true;
    return false;
}

void ActionRouter::syncRow(size_t row) {
    const auto& entry = bindings_[row];
    colVerb_[row] = entry.verb;
    colTriggers_[row] = entry.triggers;
    colMode_[row] = std::string(modeName(entry.mode));
    colOp_[row] = std::string(targetName(entry.target));
    colDelta_[row] = entry.delta;
}

void ActionRouter::rebuildIndex() {
    byVerb_.clear();
    for (size_t row = 0; row < bindings_.size(); ++row)
        if (!bindings_[row].verb.empty()) byVerb_.emplace(bindings_[row].verb, row);
}

void ActionRouter::upsert(std::string_view verb, std::string_view expression, ActionMode mode, Target target,
                          double delta) {
    std::vector<TriggerChain> chains;
    if (auto result = parseTriggerList(expression, inputKindFor(target), chains); !result) {
        Lattice::Message::warning("ActionRouter", "invalid trigger '{}' for '{}': {}", expression, verb,
                                  result.rejection().message);
        return;
    }

    const std::string key(verb);
    if (const auto found = byVerb_.find(key); found != byVerb_.end()) {
        const size_t row = found->second;
        auto& entry = bindings_[row];
        entry.triggers = std::string(expression);
        entry.chains = std::move(chains);
        entry.mode = mode;
        entry.target = target;
        entry.delta = delta;
        entry.flags = 0;
        syncRow(row);
        resolve(entry);
        ++revision_;
        return;
    }

    const size_t row = bindings_.size();
    bindings_.push_back(BindEntry{.verb = key,
                                  .role = exports.role(verb),
                                  .triggers = std::string(expression),
                                  .chains = std::move(chains),
                                  .mode = mode,
                                  .target = target,
                                  .delta = delta});
    colVerb_.emplace_back();
    colTriggers_.emplace_back();
    colMode_.emplace_back();
    colOp_.emplace_back();
    colDelta_.push_back(delta);
    syncRow(row);
    byVerb_.emplace(key, row);
    resolve(bindings_[row]);
    ++revision_;
    Lattice::Message::info("ActionRouter", "bound '{}' ➜ '{}'", expression, verb);
}

void ActionRouter::bind(std::string_view verb, std::string_view trigger, ActionMode mode) {
    upsert(verb, trigger, mode, Target::Action, 0.0);
}

void ActionRouter::bindToggle(std::string_view verb, std::string_view trigger, ActionMode mode) {
    upsert(verb, trigger, mode, Target::Toggle, 0.0);
}

void ActionRouter::bindAdd(std::string_view verb, std::string_view trigger, double delta, ActionMode mode) {
    upsert(verb, trigger, mode, Target::Add, delta);
}

void ActionRouter::bindAxis(std::string_view verb, std::string_view expression) {
    upsert(verb, expression, ActionMode::OnPress, Target::Axis, 0.0);
}

void ActionRouter::bindAxis2(std::string_view verb, std::string_view expression) {
    upsert(verb, expression, ActionMode::OnPress, Target::Axis2, 0.0);
}

Lattice::ParamResult ActionRouter::setTriggers(std::string_view verb, std::string_view expression) {
    const auto found = byVerb_.find(std::string(verb));
    if (found == byVerb_.end())
        return Lattice::reject(Lattice::ParamError::Invalid, std::format("unknown bind '{}'", verb));

    const size_t row = found->second;
    auto& entry = bindings_[row];
    std::vector<TriggerChain> chains;
    if (auto result = parseTriggerList(expression, inputKindFor(entry.target), chains); !result) return result;

    entry.triggers = std::string(expression);
    entry.chains = std::move(chains);
    entry.flags = 0;
    colTriggers_[row] = entry.triggers;
    ++revision_;
    ++changes_;
    return {};
}

Lattice::ParamResult ActionRouter::addBind(std::string_view verb, std::string_view expression, ActionMode mode,
                                           Target target, double delta) {
    const auto [vBegin, vEnd] = trimSpan(verb, 0, verb.size());
    if (vBegin == vEnd) return Lattice::reject(Lattice::ParamError::Invalid, "bind verb cannot be empty");
    const std::string key(verb.substr(vBegin, vEnd - vBegin));
    if (byVerb_.contains(key))
        return Lattice::reject(Lattice::ParamError::Invalid, std::format("bind '{}' already exists", key));

    std::vector<TriggerChain> chains;
    if (auto result = parseTriggerList(expression, inputKindFor(target), chains); !result) return result;

    const size_t row = bindings_.size();
    bindings_.push_back(BindEntry{.verb = key,
                                  .role = exports.role(key),
                                  .triggers = std::string(expression),
                                  .chains = std::move(chains),
                                  .mode = mode,
                                  .target = target,
                                  .delta = delta});
    colVerb_.emplace_back();
    colTriggers_.emplace_back();
    colMode_.emplace_back();
    colOp_.emplace_back();
    colDelta_.push_back(delta);
    syncRow(row);
    byVerb_.emplace(key, row);
    resolve(bindings_[row]);
    ++revision_;
    ++changes_;
    return {};
}

Lattice::ParamResult ActionRouter::editBind(std::string_view verb, std::optional<std::string_view> expression,
                                            std::optional<ActionMode> mode, std::optional<Target> target,
                                            std::optional<double> delta) {
    const auto found = byVerb_.find(std::string(verb));
    if (found == byVerb_.end())
        return Lattice::reject(Lattice::ParamError::Invalid, std::format("unknown bind '{}'", verb));

    const size_t row = found->second;
    auto& entry = bindings_[row];
    const Target nextTarget = target.value_or(entry.target);
    const ActionMode nextMode = mode.value_or(entry.mode);
    const double nextDelta = delta.value_or(entry.delta);
    const std::string nextTriggers = expression ? std::string(*expression) : entry.triggers;

    std::vector<TriggerChain> chains;
    if (auto result = parseTriggerList(nextTriggers, inputKindFor(nextTarget), chains); !result) return result;

    entry.triggers = std::move(nextTriggers);
    entry.chains = std::move(chains);
    entry.mode = nextMode;
    entry.target = nextTarget;
    entry.delta = nextDelta;
    entry.flags = 0;
    syncRow(row);
    resolve(entry);
    ++revision_;
    ++changes_;
    return {};
}

Lattice::ParamResult ActionRouter::removeBind(std::string_view verb) {
    const auto found = byVerb_.find(std::string(verb));
    if (found == byVerb_.end())
        return Lattice::reject(Lattice::ParamError::Invalid, std::format("unknown bind '{}'", verb));

    const auto idx = static_cast<std::ptrdiff_t>(found->second);
    bindings_.erase(bindings_.begin() + idx);
    colVerb_.erase(colVerb_.begin() + idx);
    colTriggers_.erase(colTriggers_.begin() + idx);
    colMode_.erase(colMode_.begin() + idx);
    colOp_.erase(colOp_.begin() + idx);
    colDelta_.erase(colDelta_.begin() + idx);
    rebuildIndex();
    ++revision_;
    ++changes_;
    return {};
}

void ActionRouter::add(std::string verb, std::string triggers, std::optional<std::string> mode,
                       std::optional<std::string> op, std::optional<double> delta) {
    ActionMode parsedMode = ActionMode::OnPress;
    if (mode) {
        const auto resolved = parseMode(*mode);
        if (!resolved) throw Lattice::Exception<ActionRouter>("unknown bind mode '{}'", *mode);
        parsedMode = *resolved;
    }
    Target parsedTarget = Target::Action;
    if (op) {
        const auto resolved = parseTarget(*op);
        if (!resolved) throw Lattice::Exception<ActionRouter>("unknown bind op '{}'", *op);
        parsedTarget = *resolved;
    }
    requireOk(addBind(verb, triggers, parsedMode, parsedTarget, delta.value_or(0.0)));
}

void ActionRouter::edit(std::string verb, std::optional<std::string> triggers, std::optional<std::string> mode,
                        std::optional<std::string> op, std::optional<double> delta) {
    std::optional<ActionMode> parsedMode;
    if (mode) {
        parsedMode = parseMode(*mode);
        if (!parsedMode) throw Lattice::Exception<ActionRouter>("unknown bind mode '{}'", *mode);
    }
    std::optional<Target> parsedTarget;
    if (op) {
        parsedTarget = parseTarget(*op);
        if (!parsedTarget) throw Lattice::Exception<ActionRouter>("unknown bind op '{}'", *op);
    }
    const std::optional<std::string_view> expr = triggers ? std::optional<std::string_view>(*triggers) : std::nullopt;
    requireOk(editBind(verb, expr, parsedMode, parsedTarget, delta));
}

void ActionRouter::remove(std::string verb) { requireOk(removeBind(verb)); }

const ActionRouter::BindEntry* ActionRouter::findBind(std::string_view verb) const {
    const auto found = byVerb_.find(std::string(verb));
    return found == byVerb_.end() ? nullptr : &bindings_[found->second];
}

void ActionRouter::clearBinds() {
    byVerb_.clear();
    bindings_.clear();
    colVerb_.clear();
    colTriggers_.clear();
    colMode_.clear();
    colOp_.clear();
    colDelta_.clear();
    ++revision_;
}

Lattice::ColumnView ActionRouter::column(size_t index) const {
    switch (index) {
    case 0: return {"verb", Lattice::tableType<std::string>(), colVerb_.data(), colVerb_.size(), sizeof(std::string)};
    case 1:
        return {"triggers", Lattice::tableType<std::string>(), colTriggers_.data(), colTriggers_.size(),
                sizeof(std::string)};
    case 2: return {"mode", Lattice::tableType<std::string>(), colMode_.data(), colMode_.size(), sizeof(std::string)};
    case 3: return {"op", Lattice::tableType<std::string>(), colOp_.data(), colOp_.size(), sizeof(std::string)};
    case 4: return {"delta", Lattice::tableType<double>(), colDelta_.data(), colDelta_.size(), sizeof(double)};
    default: throw Lattice::Exception<ActionRouter>("Column {} is out of range [0, 5)", index);
    }
}

void ActionRouter::resize(size_t rows) {
    const bool shrinking = rows < bindings_.size();
    bindings_.resize(rows);
    colVerb_.resize(rows);
    colTriggers_.resize(rows);
    colMode_.resize(rows, "press");
    colOp_.resize(rows, "action");
    colDelta_.resize(rows, 0.0);
    if (shrinking) rebuildIndex();
    ++revision_;
    ++changes_;
}

void* ActionRouter::mutableElement(size_t column, size_t row) {
    if (row >= bindings_.size())
        throw Lattice::Exception<ActionRouter>("Row {} is out of range [0, {})", row, bindings_.size());
    switch (column) {
    case 0: return &colVerb_[row];
    case 1: return &colTriggers_[row];
    case 2: return &colMode_[row];
    case 3: return &colOp_[row];
    case 4: return &colDelta_[row];
    default: throw Lattice::Exception<ActionRouter>("Column {} is out of range [0, 5)", column);
    }
}

void ActionRouter::writeElement(size_t column, size_t row, const void* value) {
    void* target = mutableElement(column, row);
    if (column == 4)
        *static_cast<double*>(target) = *static_cast<const double*>(value);
    else
        *static_cast<std::string*>(target) = *static_cast<const std::string*>(value);
    written(column, row);
}

void ActionRouter::written(size_t column, size_t row) {
    if (row >= bindings_.size()) return;
    auto& entry = bindings_[row];
    if (column == 0) {
        const auto [vBegin, vEnd] = trimSpan(colVerb_[row], 0, colVerb_[row].size());
        const std::string nextVerb = colVerb_[row].substr(vBegin, vEnd - vBegin);
        if (nextVerb != entry.verb && !nextVerb.empty() && byVerb_.contains(nextVerb)) {
            colVerb_[row] = entry.verb;
            throw Lattice::Exception<ActionRouter>("bind '{}' already exists", nextVerb);
        }
        if (!entry.verb.empty()) byVerb_.erase(entry.verb);
        entry.verb = nextVerb;
        colVerb_[row] = nextVerb;
        entry.role = nextVerb.empty() ? Lattice::InvalidRoleId : exports.role(nextVerb);
        if (!nextVerb.empty()) byVerb_.emplace(nextVerb, row);
        resolve(entry);
    } else if (column == 1) {
        std::vector<TriggerChain> chains;
        if (auto result = parseTriggerList(colTriggers_[row], inputKindFor(entry.target), chains); !result) {
            colTriggers_[row] = entry.triggers;
            throw Lattice::Exception<ActionRouter>("{}", result.rejection().message);
        }
        entry.triggers = colTriggers_[row];
        entry.chains = std::move(chains);
        entry.flags = 0;
    } else if (column == 2) {
        const auto parsed = parseMode(colMode_[row]);
        if (!parsed) {
            const std::string bad = colMode_[row];
            colMode_[row] = std::string(modeName(entry.mode));
            throw Lattice::Exception<ActionRouter>("unknown bind mode '{}'", bad);
        }
        entry.mode = *parsed;
    } else if (column == 3) {
        const auto parsed = parseTarget(colOp_[row]);
        if (!parsed) {
            const std::string bad = colOp_[row];
            colOp_[row] = std::string(targetName(entry.target));
            throw Lattice::Exception<ActionRouter>("unknown bind op '{}'", bad);
        }
        std::vector<TriggerChain> chains;
        if (auto result = parseTriggerList(entry.triggers, inputKindFor(*parsed), chains); !result) {
            colOp_[row] = std::string(targetName(entry.target));
            throw Lattice::Exception<ActionRouter>("{}", result.rejection().message);
        }
        entry.target = *parsed;
        entry.chains = std::move(chains);
        entry.flags = 0;
        resolve(entry);
    } else if (column == 4) {
        entry.delta = colDelta_[row];
    }
    ++revision_;
    ++changes_;
}

bool ActionRouter::triggerDown(TriggerId trigger) const {
    for (auto* input : inputs_)
        if (input && input->down(trigger)) return true;
    return false;
}

bool ActionRouter::chainMatches(const TriggerChain& chain) const {
    for (TriggerId required : chain.triggers)
        if (!triggerDown(required)) return false;
    return true;
}

bool ActionRouter::chainEnabled(const TriggerChain& chain, bool isAxis) const {
    if (!chainMatches(chain)) return false;
    for (const auto& other : bindings_) {
        const bool otherAxis = other.target == Target::Axis || other.target == Target::Axis2;
        if (otherAxis != isAxis) continue;
        for (const auto& otherChain : other.chains) {
            if (&otherChain == &chain) continue;
            if (isAxis && otherChain.source != chain.source) continue;
            if (otherChain.triggers.size() <= chain.triggers.size() || !chainMatches(otherChain)) continue;
            if (std::includes(otherChain.triggers.begin(), otherChain.triggers.end(), chain.triggers.begin(),
                              chain.triggers.end()))
                return false;
        }
    }
    return true;
}

void ActionRouter::tickAxis(BindEntry& entry) {
    if (entry.target == Target::Axis2) {
        glm::vec2 value{};
        for (const auto& chain : entry.chains) {
            if (chain.source == InvalidTriggerId || !chainEnabled(chain, true)) continue;
            for (auto* input : inputs_)
                if (input) value += input->axis2(chain.source);
        }
        if (entry.resolved.set) (void)entry.resolved.set(entry.resolved.object, Lattice::Value{value});
        return;
    }
    double value = 0.0;
    for (const auto& chain : entry.chains) {
        if (chain.source == InvalidTriggerId || !chainEnabled(chain, true)) continue;
        for (auto* input : inputs_)
            if (input) value += input->axis(chain.source);
    }
    if (entry.resolved.set) (void)entry.resolved.set(entry.resolved.object, Lattice::Value{value});
}

void ActionRouter::tickButton(BindEntry& entry) {
    bool now = false;
    for (const auto& chain : entry.chains) {
        if (!chain.triggers.empty() && chainEnabled(chain, false)) {
            now = true;
            break;
        }
    }

    const bool wasDown = hasFlag(entry, WasDown);
    const bool pressed = now && !wasDown;
    const bool released = !now && wasDown;
    setFlag(entry, Down, now);
    setFlag(entry, Pressed, pressed);
    setFlag(entry, Released, released);

    const bool fire = (entry.mode == ActionMode::OnPress && pressed) || (entry.mode == ActionMode::OnHold && now) ||
                      (entry.mode == ActionMode::OnRelease && released);
    if (fire) {
        auto& resolved = entry.resolved;
        switch (entry.target) {
        case Target::Axis:
        case Target::Axis2: break;
        case Target::Action: {
            Lattice::ActionContext context{context_};
            resolved.invoke(resolved.object, context, {});
        } break;
        case Target::Toggle:
            (void)resolved.set(resolved.object, Lattice::Value{!resolved.get(resolved.object).get<bool>()});
            break;
        case Target::Add:
            (void)resolved.set(resolved.object,
                               Lattice::Value{resolved.get(resolved.object).get<double>() + entry.delta});
            break;
        }
    }
    setFlag(entry, WasDown, now);
}

void ActionRouter::tick() {
    for (auto& entry : bindings_) {
        if (entry.verb.empty() || entry.chains.empty()) continue;
        if (entry.target == Target::Action || entry.target == Target::Toggle || entry.target == Target::Add) {
            setFlag(entry, Down, false);
            setFlag(entry, Pressed, false);
            setFlag(entry, Released, false);
        }

        // Resolved at every tick, not kept: a resolved export points into the object and the tables of exports, which a
        // replaced implementation (the same node) or new exports anywhere move.
        resolve(entry);
        if (!entry.resolved) continue;

        if (entry.target == Target::Axis || entry.target == Target::Axis2)
            tickAxis(entry);
        else
            tickButton(entry);
    }
}
