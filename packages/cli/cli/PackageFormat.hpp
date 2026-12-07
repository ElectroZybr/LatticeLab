#pragma once

#include <optional>
#include <string>

#include <lattice-tools/TextFormatter.hpp>
#include <lattice-tools/Value.hpp>

namespace Console {

/// Formats `PackageHost`'s `list` (array) or `info` (object) output for the terminal.
/// Returns `std::nullopt` if `value` is not a package info payload.
std::optional<std::string> formatPackageValue(const Lattice::Value& value, const Lattice::TextTheme& theme);

} // namespace Console
