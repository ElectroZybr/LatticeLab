#pragma once

#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <lattice-tools/Exception.hpp>
#include <lattice-tools/Value.hpp>
#include <stdio/Document.hpp>
#include <stdio/IOSubsystem.hpp>
#include <stdio/LoaderAPI.hpp>

#include "ActionRouter.hpp"

// Binds of any trigger (keys, mouse, other devices) to exports, from the [binds] section of a document.
class BindsLoader final : public LoaderAPI {
    ActionRouter& actionMap_;
    IOSubsystem& io_;

public:
    BindsLoader(ActionRouter& actionMap, IOSubsystem& io) : actionMap_(actionMap), io_(io) {}

    void loadFile(std::string path) {
        auto document = io_.read(path);
        if (const auto* bindings = document.section(section())) load(*bindings);
    }

    Lattice::ParamResult loadPreset(const std::filesystem::path& file) {
        try {
            const auto document = io_.read(file);
            const auto* bindings = document.section(section());
            if (!bindings || !bindings->is<Lattice::Object>())
                return Lattice::reject(Lattice::ParamError::Invalid, "document has no [binds] section");

            std::vector<ParsedBind> parsed;
            parseObject(bindings->require<Lattice::Object>(), "", parsed);
            actionMap_.clearBinds();
            for (const auto& entry : parsed) applyParsed(entry);
            actionMap_.markClean();
            return {};
        } catch (const std::exception& error) {
            return Lattice::reject(Lattice::ParamError::Invalid,
                                   std::format("{}: {}", file.filename().string(), error.what()));
        }
    }

    Document capture() const {
        Lattice::Object binds;
        for (const auto& entry : actionMap_.bindings()) {
            if (entry.verb.empty()) continue;
            binds.insert_or_assign(entry.verb, encodeEntry(entry));
        }
        return Document{Lattice::Object{{"binds", Lattice::Value{std::move(binds)}}}};
    }

    std::string_view section() const override { return "binds"; }

    void load(const Lattice::Value& section) override {
        if (!section.is<Lattice::Object>()) return;
        std::vector<ParsedBind> parsed;
        parseObject(section.require<Lattice::Object>(), "", parsed);
        for (const auto& entry : parsed) applyParsed(entry);
    }

private:
    struct ParsedBind {
        std::string verb;
        std::string triggers;
        ActionMode mode = ActionMode::OnPress;
        Target target = Target::Action;
        double delta = 0.0;
    };

    static bool isOp(std::string_view name) { return name == "add" || name == "sub" || name == "toggle"; }

    static bool asNumber(const Lattice::Value& value, double& out) {
        if (value.is<double>()) {
            out = value.get<double>();
            return true;
        }
        if (value.is<int64_t>()) {
            out = static_cast<double>(value.get<int64_t>());
            return true;
        }
        return false;
    }

    static std::pair<std::string, std::string> splitVerb(std::string path) {
        const auto pos = path.rfind('.');
        if (pos == std::string::npos || pos + 1 >= path.size()) return {std::move(path), "action"};
        std::string last = path.substr(pos + 1);
        if (!isOp(last)) return {std::move(path), "action"};
        path.resize(pos);
        return {std::move(path), std::move(last)};
    }

    static InputKind inputKindFor(Target target) noexcept {
        if (target == Target::Axis) return InputKind::Axis;
        if (target == Target::Axis2) return InputKind::Axis2;
        return InputKind::Button;
    }

    static Lattice::Value encodeEntry(const ActionRouter::BindEntry& entry) {
        if (entry.target == Target::Action && entry.mode == ActionMode::OnPress) return Lattice::Value{entry.triggers};
        Lattice::Array row;
        row.emplace_back(entry.triggers);
        if (entry.target != Target::Action) row.emplace_back(std::string(ActionRouter::targetName(entry.target)));
        if (entry.target == Target::Add) row.emplace_back(entry.delta);
        if (entry.target != Target::Axis && entry.target != Target::Axis2 && entry.mode != ActionMode::OnPress)
            row.emplace_back(std::string(ActionRouter::modeName(entry.mode)));
        return Lattice::Value{std::move(row)};
    }

    void parseObject(const Lattice::Object& table, const std::string& prefix, std::vector<ParsedBind>& out) {
        for (const auto& [key, value] : table) {
            const std::string path = prefix.empty() ? key : prefix + "." + key;
            if (value.is<Lattice::Object>()) {
                parseObject(value.require<Lattice::Object>(), path, out);
                continue;
            }
            if (!path.empty()) out.push_back(parseBind(path, value));
        }
    }

    ParsedBind parseBind(std::string path, const Lattice::Value& value) {
        auto [verb, op] = splitVerb(std::move(path));
        if (verb.empty()) throw Lattice::Exception<BindsLoader>("bind verb cannot be empty");

        Lattice::Array args;
        if (value.is<Lattice::Array>())
            args = value.get<Lattice::Array>();
        else
            args.push_back(value);
        if (args.empty() || !args[0].is<std::string>())
            throw Lattice::Exception<BindsLoader>("bind '{}' needs a trigger string", verb);

        ParsedBind entry{.verb = std::move(verb), .triggers = args[0].get<std::string>()};
        for (size_t i = 1; i < args.size(); ++i) applyToken(args[i], op, entry);

        entry.target = resolveTarget(op, entry.verb);
        if (op == "sub") entry.delta = -entry.delta;

        std::vector<ActionRouter::TriggerChain> chains;
        if (auto res = actionMap_.parseTriggerList(entry.triggers, inputKindFor(entry.target), chains); !res)
            throw Lattice::Exception<BindsLoader>("bind '{}': {}", entry.verb, res.rejection().message);
        return entry;
    }

    static void applyToken(const Lattice::Value& arg, std::string& op, ParsedBind& entry) {
        if (arg.is<std::string>()) {
            const auto token = arg.get<std::string>();
            if (isOp(token) || token == "action" || token == "axis" || token == "axis2")
                op = token;
            else if (const auto mode = ActionRouter::parseMode(token))
                entry.mode = *mode;
            else
                throw Lattice::Exception<BindsLoader>("unknown bind attribute '{}' for '{}'", token, entry.verb);
            return;
        }
        if (!asNumber(arg, entry.delta))
            throw Lattice::Exception<BindsLoader>("unexpected bind argument for '{}'", entry.verb);
    }

    static Target resolveTarget(std::string_view op, std::string_view verb) {
        if (op == "sub") return Target::Add;
        if (const auto target = ActionRouter::parseTarget(op)) return *target;
        throw Lattice::Exception<BindsLoader>("unknown bind op '{}' for '{}'", op, verb);
    }

    void applyParsed(const ParsedBind& entry) {
        switch (entry.target) {
        case Target::Action: actionMap_.bind(entry.verb, entry.triggers, entry.mode); break;
        case Target::Toggle: actionMap_.bindToggle(entry.verb, entry.triggers, entry.mode); break;
        case Target::Add: actionMap_.bindAdd(entry.verb, entry.triggers, entry.delta, entry.mode); break;
        case Target::Axis: actionMap_.bindAxis(entry.verb, entry.triggers); break;
        case Target::Axis2: actionMap_.bindAxis2(entry.verb, entry.triggers); break;
        }
    }
};
