#pragma once

#include <cctype>
#include <string>
#include <string_view>

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>

namespace Rgui {

/// Creates a child element under `parent`, sets `class` if non-empty, appends literal text via CreateTextNode (safe, no
/// RML escaping needed).
inline Rml::Element* mk(Rml::Element& parent, std::string_view tag, std::string_view cls = {},
                        std::string_view text = {}) {
    auto* doc = rmlui_dynamic_cast<Rml::ElementDocument*>(&parent);
    if (!doc) doc = parent.GetOwnerDocument();
    if (!doc) return nullptr;
    auto el = doc->CreateElement(std::string(tag));
    if (!cls.empty()) el->SetAttribute("class", std::string(cls));
    if (!text.empty()) el->AppendChild(doc->CreateTextNode(std::string(text)));
    return parent.AppendChild(std::move(el));
}

/// Same as mk(), but parses `rml` markup via SetInnerRML (for trusted static widget templates).
inline Rml::Element* mkRml(Rml::Element& parent, std::string_view tag, std::string_view cls, std::string_view rml) {
    auto* el = mk(parent, tag, cls);
    if (el && !rml.empty()) el->SetInnerRML(std::string(rml));
    return el;
}

inline std::string lowerAscii(std::string_view text) {
    std::string out(text);
    for (char& c : out) c = char(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

inline std::string upperAscii(std::string_view text) {
    std::string out(text);
    for (char& c : out) c = char(std::toupper(static_cast<unsigned char>(c)));
    return out;
}

} // namespace Rgui
