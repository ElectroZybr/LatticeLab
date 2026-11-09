// Runs inside KWin for one Wgui run: applications on Wayland can neither read nor set their position.
// A window is told by its title: "LatticeLab" is the main one, "LatticeLab · <name>" any other.
const service = "@SERVICE@";
const pid = @PID@;
const path = "/";
const iface = "org.latticelab.Wgui";

function nameOf(window) {
    if (window.caption === "LatticeLab") return "main";
    const prefix = "LatticeLab · ";
    return window.caption.startsWith(prefix) ? window.caption.slice(prefix.length) : null;
}

function isMaximized(window) {
    const area = workspace.clientArea(KWin.MaximizeArea, window);
    return window.frameGeometry.width === area.width && window.frameGeometry.height === area.height;
}

function onScreen(x, y, width) {
    return workspace.screens.some((screen) => {
        const area = screen.geometry;
        return x < area.x + area.width && x + width > area.x && y >= area.y && y < area.y + area.height;
    });
}

// A maximized or fullscreen window is moved in its normal state, which also picks its screen.
// The size is the saved one: a window leaving the maximized state has not shrunk yet.
function place(window, x, y, width, height) {
    if (!onScreen(x, y, width)) return;
    const fullScreen = window.fullScreen;
    const maximized = isMaximized(window);
    if (fullScreen) window.fullScreen = false;
    if (maximized) window.setMaximize(false, false);
    window.frameGeometry = { x, y, width, height };
    if (maximized) window.setMaximize(true, true);
    if (fullScreen) window.fullScreen = true;
}

function track(window) {
    if (window.pid !== pid || !window.normalWindow) return;
    let name = null;
    let placed = false;

    const report = () => {
        if (placed && !window.move && !window.resize && !window.fullScreen && !isMaximized(window))
            callDBus(service, path, iface, "moved", name, window.frameGeometry.x, window.frameGeometry.y);
    };
    const identify = () => {
        const next = nameOf(window);
        if (!next || next === name) return;
        name = next;
        callDBus(service, path, iface, "position", name, (found, x, y, width, height) => {
            if (found) place(window, x, y, width, height);
            placed = true;
            report();
        });
    };

    window.captionChanged.connect(identify);
    window.frameGeometryChanged.connect(report);
    window.interactiveMoveResizeFinished.connect(report);
    identify();
}

workspace.windowAdded.connect(track);
workspace.windowList().forEach(track);
