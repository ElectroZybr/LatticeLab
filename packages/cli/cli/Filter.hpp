#pragma once

#include <array>
#include <expected>
#include <string>
#include <string_view>

namespace Console {

/// Output filter after `|`: `grep [-v] <text>`, `head [N]`, `tail [N]`, `count`. Lines are
/// matched without their colors and kept with them. The error names a wrong filter.
constexpr std::array<std::string_view, 4> filterNames() { return {"count", "grep", "head", "tail"}; }

std::expected<std::string, std::string> applyFilter(std::string_view filter, std::string_view output);

}
