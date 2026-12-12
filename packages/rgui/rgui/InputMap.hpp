#pragma once

#include <cstdint>
#include <string_view>

#include <RmlUi/Core/Input.h>
#include <window-manager/WindowEvent.hpp>

namespace Rgui {

/// Translates W3C UI Events `code` string to an RmlUi KeyIdentifier.
Rml::Input::KeyIdentifier toRmlKey(std::string_view code) noexcept;

/// Translates WindowMod bitmask to RmlUi Input::KeyModifier bitmask.
int toRmlMods(uint8_t windowMods) noexcept;

/// Translates CSS cursor name from RmlUi into a standard WindowCursor.
WindowCursor toWindowCursor(std::string_view cssCursor) noexcept;

} // namespace Rgui
