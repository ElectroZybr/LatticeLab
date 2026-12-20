#pragma once
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <lattice-tools/TextStyle.hpp>
#include <rgui/ViewAPI.hpp>
#include "rgui/ui/EventScope.hpp"
#include "rgui/ui/ExportWatch.hpp"

namespace Rgui::Ui {
using El = Rml::Element;
using BoolCb = std::function<void(bool)>;
using StrCb = std::function<void(std::string_view)>;
using NumCb = std::function<void(double)>;
using Ex = Lattice::ExportsView;
using ExId = Lattice::ExportId;
inline constexpr ExId NoExport = Lattice::InvalidExportId;
struct UnitDisplayInfo {
    std::string symbol, displaySymbol;
    bool valid = false;
};
struct ParamSettingsInfo {
    double step = 0, sensitivity = 0.01;
    bool relativeSensitivity = true, logScale = false;
    std::optional<double> min, max;
    std::string unit;
};
struct SliderOpts {
    double min = 0, max = 1, step = 0;
    bool log = false, isInt = false;
};
struct Control {
    Rml::ObserverPtr<El> el;
    ExportWatch watch;
    std::function<void()> syncFn;
    std::shared_ptr<void> state;
    El* element() const noexcept { return el.get(); }
    void sync() {
        if (syncFn) syncFn();
    }
};
std::filesystem::path controlsStylesheet();
UnitDisplayInfo describeUnit(Ex ex, int64_t unitId);
int64_t resolveUnit(Ex ex, std::string_view expr);
int64_t divideUnits(Ex ex, int64_t num, int64_t den);
std::optional<double> convertUnit(Ex ex, double val, std::string_view from, std::string_view to);
ParamSettingsInfo resolveParamSettings(Ex ex, ExId id, bool create = false);
enum class ButtonStyle : uint8_t { Solid, Icon, Ghost, Chip };
El* Icon(El& p, std::string_view src, bool color = false);
El* Button(El& p, EventScope& s, std::string_view lb, std::function<void()> fn, ButtonStyle st = ButtonStyle::Solid,
           std::string_view ic = {});
inline El* IconButton(El& p, EventScope& s, std::string_view ic, std::function<void()> fn) {
    return Button(p, s, {}, std::move(fn), ButtonStyle::Icon, ic);
}
inline El* GhostButton(El& p, EventScope& s, std::string_view lb, std::function<void()> fn) {
    return Button(p, s, lb, std::move(fn), ButtonStyle::Ghost);
}
El* Chip(El& p, EventScope& s, std::string_view lb, bool act, std::function<void()> fn);
Control Switch(El& p, EventScope& s, BoolCb fn = {}, Ex ex = {}, ExId id = NoExport);
Control Checkbox(El& p, EventScope& s, std::string_view lb, BoolCb fn = {}, Ex ex = {}, ExId id = NoExport);
Control SegmentedControl(El& p, EventScope& s, std::vector<std::string> opts = {}, StrCb fn = {}, Ex ex = {},
                         ExId id = NoExport);
Control Select(El& p, EventScope& s, std::vector<std::string> opts = {}, StrCb fn = {}, Ex ex = {}, ExId id = NoExport);
Control ValueInput(El& p, EventScope& s, NumCb fn = {}, Ex ex = {}, ExId id = NoExport);
Control NumberDrag(El& p, EventScope& s, Rgui::PanelHost* host = nullptr, NumCb fn = {}, Ex ex = {},
                   ExId id = NoExport);
Control NumberSlider(El& p, EventScope& s, SliderOpts opts = {}, NumCb fn = {}, Ex ex = {}, ExId id = NoExport);
Control ColorPicker(El& p, EventScope& s, std::function<void(Lattice::TextStyle)> fn = {}, Ex ex = {},
                    ExId id = NoExport);
} // namespace Rgui::Ui
