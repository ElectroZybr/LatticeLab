#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <Lattice/kernel/Value.hpp>
#include "Lattice/kernel/Consts.hpp"
#include "Lattice/kernel/TreeView.hpp"

namespace Console {

std::string_view trim(std::string_view value);
std::optional<Lattice::Value> parseValue(std::string_view source, const Lattice::Value& current);

/// `#<id>` and a name are both path segments: `#12/child`, `folder/#15`.
Lattice::NodeId resolveTreePath(const Lattice::TreeView& tree, Lattice::NodeId current, std::string_view expression);

std::optional<std::vector<std::string>> parseArguments(std::string_view source);

struct ChainLink {
    std::string_view command;
    bool afterSuccess = false; // `&&`: runs only when the previous command succeeded
};
/// `command | filter | filter`: a single unquoted `|` separates filters.
struct Pipeline {
    std::string_view command;
    std::vector<std::string_view> filters;
};
Pipeline splitPipeline(std::string_view command);

/// Case-insensitive substring match; an empty needle matches everything.
bool containsText(std::string_view text, std::string_view needle);

/// Case-insensitive prefix match.
bool startsWithText(std::string_view text, std::string_view prefix);

/// `<path> <?pattern>`: the arguments of an action by name, optional ones marked.
std::string argumentUsage(std::span<const std::string> names, size_t required);

/// `a; b && c`: separators inside quotes or after `\` do not split.
std::vector<ChainLink> splitChain(std::string_view line);

}
