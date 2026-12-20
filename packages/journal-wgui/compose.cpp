#include <Lattice/Composition.hpp>
#include <cmath>
#include <wgui/FloatingView.hpp>
#include <wgui/PanelView.hpp>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Journal-wgui",
    .name = "Journal interface",
    .description = "Notification toasts and message journal panel for Wgui",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
    .dependencies = {{.id = "Wgui"}, {.id = "Journal"}},
};

namespace {

struct Settings {
    double timeout = 3.0;

    Lattice::ParamResult setTimeout(double next) {
        if (!std::isfinite(next) || next < 0.0)
            return Lattice::reject(Lattice::ParamError::Invalid, "Notification timeout must be >= 0");
        timeout = next;
        return {};
    }
};

auto composeJournalPanel(Lattice::NodeBuild& node) {
    auto view = node.construct<PanelView>(PanelView{WGUI_PANELS, "journal"});
    view.param("web", &PanelView::web);
    view.param("kind", &PanelView::kind);
    return view;
}

auto composeJournalNotifications(Lattice::NodeBuild& node) {
    auto view = node.construct<FloatingView>(FloatingView{WGUI_PANELS, "journal-notifications"});
    view.param("web", &FloatingView::web);
    view.param("kind", &FloatingView::kind);
    return view;
}

} // namespace

extern "C" void provide(Lattice::PackageBuild& pkg) {
    pkg.impl<PanelView, composeJournalPanel>("Messages");
    pkg.impl<FloatingView, composeJournalNotifications>("Notifications");
}

extern "C" void compose(Lattice::NodeBuild root) {
    auto settings = root.construct<Settings>();
    settings.param("timeout", &Settings::timeout).setter(&Settings::setTimeout).range(0.0, 60.0).unit("s");
}
