#include "YamlParser.hpp"
#include <lattice-tools/Charconv.hpp>
#include <yaml-cpp/yaml.h>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cctype>
#include <cmath>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <regex>
#include <sstream>

namespace {
using namespace Lattice;
using Error = Exception<YamlParser>;

Value scalar(const YAML::Node& node) {
    const auto& text = node.Scalar();
    const auto& tag = node.Tag();
    if (tag == "!" || tag == "tag:yaml.org,2002:str") return text;
    const bool implicit = tag.empty() || tag == "?";
    if (implicit || tag == "tag:yaml.org,2002:bool") {
        if (text == "true" || text == "True" || text == "TRUE") return true;
        if (text == "false" || text == "False" || text == "FALSE") return false;
        if (!implicit) throw Error("Invalid YAML boolean '{}'", text);
    }
    if (implicit || tag == "tag:yaml.org,2002:int") {
        static const std::regex integer{R"([-+]?(0x[0-9a-fA-F]+|0o[0-7]+|[0-9]+))"};
        if (std::regex_match(text, integer)) {
            std::string digits = text;
            const bool negative = digits.front() == '-';
            if (digits.front() == '+' || negative) digits.erase(0, 1);
            int base = 10;
            if (digits.starts_with("0x")) {
                base = 16;
                digits.erase(0, 2);
            } else if (digits.starts_with("0o")) {
                base = 8;
                digits.erase(0, 2);
            }
            if (negative) digits.insert(digits.begin(), '-');
            int64_t result;
            const auto conversion = std::from_chars(digits.data(), digits.data() + digits.size(), result, base);
            if (conversion.ec != std::errc{} || conversion.ptr != digits.data() + digits.size())
                throw Error("YAML integer '{}' is outside int64 range", text);
            return result;
        }
        if (!implicit) throw Error("Invalid YAML integer '{}'", text);
    }
    if (implicit || tag == "tag:yaml.org,2002:float") {
        if (text == ".inf" || text == ".Inf" || text == ".INF" || text == "+.inf" || text == "+.Inf" || text == "+.INF")
            return std::numeric_limits<double>::infinity();
        if (text == "-.inf" || text == "-.Inf" || text == "-.INF") return -std::numeric_limits<double>::infinity();
        if (text == ".nan" || text == ".NaN" || text == ".NAN") return std::numeric_limits<double>::quiet_NaN();
        static const std::regex floating{R"([-+]?(\.[0-9]+|[0-9]+(\.[0-9]*)?)([eE][-+]?[0-9]+)?)"};
        if (std::regex_match(text, floating)) {
            const auto view = std::string_view(text).substr(text.front() == '+' ? 1 : 0);
            double result;
            const auto conversion = Lattice::fromChars(view.data(), view.data() + view.size(), result);
            if (conversion.ec != std::errc{} || conversion.ptr != view.data() + view.size())
                throw Error("YAML number '{}' is outside double range", text);
            return result;
        }
        if (!implicit) throw Error("Invalid YAML floating-point value '{}'", text);
    }
    if (!implicit) throw Error("Unsupported YAML tag '{}'", tag);
    return text;
}

Value parse(const YAML::Node& node, std::vector<YAML::Node>& ancestors) {
    if (node.IsNull()) throw Error("YAML null has no representation in Lattice::Value");
    if (node.IsScalar()) return scalar(node);
    if (std::ranges::any_of(ancestors, [&](const auto& parent) { return parent.is(node); }))
        throw Error("Cyclic YAML aliases cannot be represented by a Document");
    ancestors.push_back(node);
    Value result;
    if (node.IsSequence()) {
        Array array;
        for (const auto& item : node) array.push_back(parse(item, ancestors));
        result = std::move(array);
    } else if (node.IsMap()) {
        Object object;
        for (const auto& item : node) {
            if (!item.first.IsScalar()) throw Error("YAML mapping keys must be strings");
            const auto key = item.first.Scalar();
            if (!object.emplace(key, parse(item.second, ancestors)).second) throw Error("Duplicate YAML key '{}'", key);
        }
        result = std::move(object);
    } else
        throw Error("Unsupported YAML node");
    ancestors.pop_back();
    return result;
}

// Formatting doubles with a decimal/exponent keeps nested Value arrays/objects
// from silently turning 1.0 into an integer on the next load.
void emitNumber(YAML::Emitter& out, double value) {
    if (std::isnan(value)) {
        out << YAML::Auto << ".nan";
        return;
    }
    if (std::isinf(value)) {
        out << YAML::Auto << (value < 0 ? "-.inf" : ".inf");
        return;
    }
    auto text = Lattice::formatNumber(value);
    if (text.find_first_of(".eE") == std::string::npos) text += ".0";
    out << YAML::Auto << text;
}

void emit(YAML::Emitter& out, const Value& value) {
    std::visit(
        [&](const auto& item) {
            using T = std::decay_t<decltype(item)>;
            if constexpr (std::is_same_v<T, StringPtr> || std::is_same_v<T, ArrayPtr> || std::is_same_v<T, ObjectPtr>)
                if (!item) throw Error("Null values cannot be written as Lattice YAML");
            if constexpr (std::is_same_v<T, StringPtr>)
                out << YAML::DoubleQuoted << *item;
            else if constexpr (std::is_same_v<T, ObjectPtr>) {
                out << YAML::BeginMap;
                // Stable output makes configuration diffs readable.
                std::vector<std::string> keys;
                for (const auto& [key, unused] : *item) keys.push_back(key);
                std::ranges::sort(keys);
                for (const auto& key : keys) {
                    // Keep ordinary tree/parameter keys readable; quote YAML
                    // reserved scalars and keys whose syntax needs escaping.
                    static const std::regex plainKey{R"([A-Za-z_][A-Za-z0-9_.:-]*)"};
                    std::string lower = key;
                    std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return char(std::tolower(c)); });
                    const bool plain = std::regex_match(key, plainKey) && key.back() != ':' && lower != "null" &&
                                       lower != "true" && lower != "false" && lower != "yes" && lower != "no" &&
                                       lower != "on" && lower != "off";
                    out << YAML::Key;
                    if (plain)
                        out << YAML::Auto;
                    else
                        out << YAML::DoubleQuoted;
                    out << key << YAML::Value;
                    emit(out, item->at(key));
                }
                out << YAML::EndMap;
            } else if constexpr (std::is_same_v<T, ArrayPtr>) {
                out << YAML::BeginSeq;
                for (const auto& element : *item) emit(out, element);
                out << YAML::EndSeq;
            } else if constexpr (std::is_same_v<T, double>)
                emitNumber(out, item);
            else if constexpr (std::is_same_v<T, glm::vec2> || std::is_same_v<T, glm::vec3> ||
                               std::is_same_v<T, glm::vec4>) {
                out << YAML::Flow << YAML::BeginSeq;
                for (int i = 0; i < item.length(); ++i) emitNumber(out, item[i]);
                out << YAML::EndSeq;
            } else
                out << YAML::Auto << item;
        },
        static_cast<const Value::variant&>(value));
}

YAML::Node mapping(const std::vector<YAML::Node>& documents) {
    if (documents.size() != 1 || !documents.front().IsMap())
        throw Error("Expected one YAML document with a mapping root");
    return documents.front();
}

Value parsed(const YAML::Node& node) {
    std::vector<YAML::Node> ancestors;
    return parse(node, ancestors);
}

bool same(const Value& left, const Value& right) {
    if (left.index() != right.index()) return false;
    if (left.is<Object>()) {
        const auto& a = left.require<Object>();
        const auto& b = right.require<Object>();
        return a.size() == b.size() && std::ranges::all_of(a, [&](const auto& entry) {
                   const auto found = b.find(entry.first);
                   return found != b.end() && same(entry.second, found->second);
               });
    }
    if (left.is<Array>()) return std::ranges::equal(left.require<Array>(), right.require<Array>(), same);
    return left.toString() == right.toString();
}

std::string rendered(const Value& value) {
    YAML::Emitter output;
    emit(output, value);
    if (!output.good()) throw Error("Failed to format YAML: {}", output.GetLastError());
    return std::string(output.c_str()) + '\n';
}

/// Keep the source of unchanged mapping entries. The parser locates keys and verifies that edits preserve data,
/// including documents whose formatting uses YAML features such as aliases and block scalars.
class SourceEdits {
public:
    explicit SourceEdits(std::string source)
        : source_(std::move(source)), tree_(mapping(YAML::LoadAll(source_))), previous_(parsed(tree_)) {}

    std::string update(std::string canonical) const {
        const auto next = parsed(mapping(YAML::LoadAll(canonical)));
        if (same(previous_, next)) return source_;
        if (const auto edits = editMap(tree_, previous_.require<Object>(), next.require<Object>(), source_.size())) {
            if (matches(*edits, next)) return *edits;
        }
        // For example, a flow mapping can have several keys on one line. Keep its comments as standalone lines.
        return comments(0, source_.size(), {}, false) + canonical;
    }

private:
    struct Entry {
        std::string key;
        YAML::Node node;
        size_t start, column;
    };

    size_t lineStart(size_t at) const {
        if (at == 0) return 0;
        const auto newline = source_.rfind('\n', at - 1);
        return newline == std::string::npos ? 0 : newline + 1;
    }

    std::string_view newline() const {
        const auto at = source_.find('\n');
        return at != std::string::npos && at > 0 && source_[at - 1] == '\r' ? "\r\n" : "\n";
    }

    std::optional<std::vector<Entry>> entries(const YAML::Node& map, size_t end) const {
        if (map.Style() == YAML::EmitterStyle::Flow || map.size() == 0) return {};
        std::vector<Entry> result;
        for (const auto& item : map) {
            const auto mark = item.first.Mark();
            if (mark.pos < 0 || size_t(mark.pos) >= end) return {};
            const auto at = size_t(mark.pos);
            const auto start = lineStart(at);
            const auto column = at - start;
            if (std::string_view(source_).substr(start, column).find_first_not_of(' ') != std::string_view::npos ||
                (!result.empty() && (column != result.front().column || start <= result.back().start)))
                return {};
            result.push_back({item.first.Scalar(), item.second, start, column});
        }
        return result;
    }

    bool matches(const std::string& source, const Value& expected) const {
        try {
            return same(parsed(mapping(YAML::LoadAll(source))), expected);
        } catch (const std::exception&) { return false; }
    }

    std::string comments(size_t start, size_t end, std::string replacement, bool keepBlank = true) const {
        for (auto line = start; line < end;) {
            const auto newline = std::min(end, source_.find('\n', line));
            auto visible = newline;
            if (visible > line && source_[visible - 1] == '\r') --visible;
            const auto first = source_.find_first_not_of(" \t", line);
            if (keepBlank && first >= visible && newline < end) replacement.append(source_, line, newline + 1 - line);
            for (auto hash = source_.find('#', line); hash < visible; hash = source_.find('#', hash + 1)) {
                if (hash != line && source_[hash - 1] != ' ' && source_[hash - 1] != '\t') continue;
                // A # in quoted text or in a literal scalar can look like a comment. It changes the parsed value
                // if removed, while removing an actual YAML comment leaves the original document intact.
                auto without = source_;
                without.erase(hash, visible - hash);
                if (!matches(without, previous_)) continue;
                if (line == start && hash != first && !replacement.empty()) {
                    const auto newlineAt = replacement.find('\n');
                    const auto at = newlineAt > 0 && replacement[newlineAt - 1] == '\r' ? newlineAt - 1 : newlineAt;
                    replacement.insert(at, " " + source_.substr(hash, visible - hash));
                } else {
                    const auto indentation = std::min(first, hash) - line;
                    replacement.append(indentation, ' ');
                    replacement.append(source_, hash, newline - hash);
                    replacement += '\n';
                }
                break;
            }
            if (newline == end) break;
            line = newline + 1;
        }
        return replacement;
    }

    std::string renderEntry(const std::string& key, const Value& value, size_t column) const {
        std::istringstream lines(rendered(Object{{key, value}}));
        std::string text;
        for (std::string line; std::getline(lines, line);) {
            text.append(column, ' ');
            text += line;
            text += newline();
        }
        return text;
    }

    std::optional<std::string> editMap(const YAML::Node& ast, const Object& before, const Object& after, size_t end,
                                       size_t start = 0) const {
        const auto keys = entries(ast, end);
        if (!keys || keys->front().start < start || after.empty()) return {};
        std::string updated = source_.substr(start, keys->front().start - start);
        for (size_t i = 0; i < keys->size(); ++i) {
            const auto& key = (*keys)[i];
            const auto limit = i + 1 < keys->size() ? (*keys)[i + 1].start : end;
            const auto next = after.find(key.key);
            if (next == after.end()) {
                updated += comments(key.start, limit, {});
                continue;
            }
            const auto& oldValue = before.at(key.key);
            const auto& newValue = next->second;
            if (same(oldValue, newValue)) {
                updated.append(source_, key.start, limit - key.start);
                continue;
            }
            if (oldValue.is<Object>() && newValue.is<Object>()) {
                const auto child =
                    editMap(key.node, oldValue.require<Object>(), newValue.require<Object>(), limit, key.start);
                if (child) {
                    updated += *child;
                    continue;
                }
            }
            updated += comments(key.start, limit, renderEntry(key.key, newValue, key.column));
        }
        std::vector<std::string> added;
        for (const auto& [key, value] : after)
            if (!before.contains(key)) added.push_back(key);
        std::ranges::sort(added);
        for (const auto& key : added) {
            if (!updated.empty() && updated.back() != '\n') updated += newline();
            updated += renderEntry(key, after.at(key), keys->front().column);
        }
        return updated;
    }

    std::string source_;
    YAML::Node tree_;
    Value previous_;
};
}

Lattice::Document YamlParser::parseFile(const std::filesystem::path& path) const {
    try {
        return Lattice::Document{parsed(mapping(YAML::LoadAllFromFile(path.string()))).get<Lattice::Object>()};
    } catch (const std::exception& error) { throw Error("Failed to read YAML '{}': {}", path.string(), error.what()); }
}

void YamlParser::writeFile(const std::filesystem::path& path, const Lattice::Document& document) const {
    auto output = rendered(Value{document.root()});
    if (std::filesystem::exists(path)) {
        std::ifstream file(path, std::ios::binary);
        if (!file) throw Error("Cannot read '{}' before saving", path.string());
        const std::string source{std::istreambuf_iterator<char>{file}, {}};
        if (file.bad()) throw Error("Failed while reading '{}'", path.string());
        try {
            if (!source.empty()) output = SourceEdits(source).update(std::move(output));
        } catch (const std::exception& error) {
            throw Error("Failed to update YAML '{}': {}", path.string(), error.what());
        }
        if (output == source) return;
    }
    auto temporary = path;
    temporary += "." + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".tmp";
    try {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        if (!file) throw Error("Cannot write '{}'", path.string());
        file << output;
        file.close();
        if (!file) throw Error("Failed while writing '{}'", path.string());
        std::filesystem::rename(temporary, path);
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        throw;
    }
}
