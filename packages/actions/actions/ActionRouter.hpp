#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <Lattice/kernel/Consts.hpp>
#include <Lattice/kernel/Exports.hpp>
#include <Lattice/kernel/NodeViews.hpp>
#include <lattice-tools/TableAPI.hpp>

#include "InputAPI.hpp"

enum class ActionMode { OnPress, OnHold, OnRelease };
enum class Target { Action, Toggle, Add, Axis, Axis2 };

/// Routes input triggers to runtime exports (actions and params) and exposes bindings as a Lattice::Table.
/// Infrastructure object: receives the runtime exports view through its constructor.
class ActionRouter final : public Lattice::Table {
public:
    struct TriggerChain {
        TriggerId source = InvalidTriggerId;
        std::vector<TriggerId> triggers;
    };

    struct BindEntry {
        std::string verb;
        Lattice::RoleId role = Lattice::InvalidRoleId;
        std::string triggers;
        std::vector<TriggerChain> chains;
        ActionMode mode = ActionMode::OnPress;
        Target target = Target::Action;
        double delta = 0.0;
        uint8_t flags = 0;
        Lattice::ResolvedExport resolved;
    };

    /// @param context node reported to invoked actions through ActionContext.
    ActionRouter(ExportsView exports, Lattice::NodeId context, std::vector<InputAPI*> inputs = {});

    void tick();
    void registerInput(InputAPI& input);
    /// The router is shared: an input owner must unregister before it is destroyed.
    void unregisterInput(InputAPI& input);

    void resolve(BindEntry& entry);
    void resolveBindings();

    /// Node from which bindings resolve exports: its own and its ancestors' local exports
    /// plus global ones. Invalid means the context node; a change re-resolves bindings.
    /// Composition assigns it from the input target (Focus<InputTargetAPI>).
    void setTarget(Lattice::NodeId node);
    Lattice::NodeId target() const noexcept { return target_; }

    /// Parses one trigger chain (`A+Shift`, `Mod+KeyQ`); names no input registered become triggers.
    std::optional<TriggerChain> parseTriggerChain(std::string_view expression, InputKind kind = InputKind::Button);
    Lattice::ParamResult parseTriggerList(std::string_view expression, InputKind kind, std::vector<TriggerChain>& out);

    /// Base bindings (from config/composition).
    void bind(std::string_view verb, std::string_view trigger, ActionMode mode = ActionMode::OnPress);
    void bindToggle(std::string_view verb, std::string_view trigger, ActionMode mode = ActionMode::OnPress);
    void bindAdd(std::string_view verb, std::string_view trigger, double delta, ActionMode mode = ActionMode::OnPress);
    void bindAxis(std::string_view verb, std::string_view trigger);
    void bindAxis2(std::string_view verb, std::string_view trigger);

    /// Runtime editing operations.
    Lattice::ParamResult setTriggers(std::string_view verb, std::string_view expression);
    Lattice::ParamResult addBind(std::string_view verb, std::string_view expression,
                                 ActionMode mode = ActionMode::OnPress, Target target = Target::Action,
                                 double delta = 0.0);
    Lattice::ParamResult editBind(std::string_view verb, std::optional<std::string_view> expression,
                                  std::optional<ActionMode> mode, std::optional<Target> target,
                                  std::optional<double> delta);
    Lattice::ParamResult removeBind(std::string_view verb);

    /// String-parameterized actions bound in composition.
    void add(std::string verb, std::string triggers, std::optional<std::string> mode = std::nullopt,
             std::optional<std::string> op = std::nullopt, std::optional<double> delta = std::nullopt);
    void edit(std::string verb, std::optional<std::string> triggers = std::nullopt,
              std::optional<std::string> mode = std::nullopt, std::optional<std::string> op = std::nullopt,
              std::optional<double> delta = std::nullopt);
    void remove(std::string verb);

    const BindEntry* findBind(std::string_view verb) const;
    const std::vector<BindEntry>& bindings() const noexcept { return bindings_; }
    uint64_t revision() const noexcept { return revision_; }
    int64_t changes() const noexcept { return changes_; }
    void markClean() noexcept { changes_ = 0; }

    /// Input queries by role.
    bool down(Lattice::RoleId role) const { return any(role, Down); }
    bool pressed(Lattice::RoleId role) const { return any(role, Pressed); }
    bool released(Lattice::RoleId role) const { return any(role, Released); }

    void clearBinds();

    static std::string_view modeName(ActionMode mode) noexcept;
    static std::optional<ActionMode> parseMode(std::string_view name) noexcept;
    static std::string_view targetName(Target target) noexcept;
    static std::optional<Target> parseTarget(std::string_view name) noexcept;

    // Lattice::Table contract
    using Lattice::Table::column;
    size_t rows() const noexcept override { return bindings_.size(); }
    size_t columns() const noexcept override { return 5; }
    Lattice::ColumnView column(size_t index) const override;
    void resize(size_t rows) override;

protected:
    void* mutableElement(size_t column, size_t row) override;
    void writeElement(size_t column, size_t row, const void* value) override;
    void written(size_t column, size_t row) override;

private:
    enum BindingFlags : uint8_t { WasDown = 1 << 0, Down = 1 << 1, Pressed = 1 << 2, Released = 1 << 3 };

    ExportsView exports;
    Lattice::NodeId context_ = Lattice::InvalidNodeId;
    Lattice::NodeId target_ = Lattice::InvalidNodeId;
    std::vector<InputAPI*> inputs_;
    std::vector<BindEntry> bindings_;
    std::unordered_map<std::string, size_t> byVerb_;
    std::vector<std::string> colVerb_;
    std::vector<std::string> colTriggers_;
    std::vector<std::string> colMode_;
    std::vector<std::string> colOp_;
    std::vector<double> colDelta_;
    TriggerRegistry triggers_;
    uint64_t revision_ = 0;
    int64_t changes_ = 0;

    static InputKind inputKindFor(Target target) noexcept;
    static bool hasFlag(const BindEntry& entry, BindingFlags flag) { return (entry.flags & flag) != 0; }
    static void setFlag(BindEntry& entry, BindingFlags flag, bool value);

    bool any(Lattice::RoleId role, BindingFlags flag) const;
    bool triggerDown(TriggerId trigger) const;
    bool chainMatches(const TriggerChain& chain) const;
    bool chainEnabled(const TriggerChain& chain, bool isAxis) const;
    void tickAxis(BindEntry& entry);
    void tickButton(BindEntry& entry);
    void syncRow(size_t row);
    void rebuildIndex();
    void upsert(std::string_view verb, std::string_view expression, ActionMode mode, Target target, double delta);
    Lattice::ParamResult parseSingleChain(std::string_view expression, size_t offset, InputKind kind,
                                          TriggerChain& out);
};
