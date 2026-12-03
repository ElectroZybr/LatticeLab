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
    if (!onScreen(x, y, width)) return false;
    const fullScreen = window.fullScreen;
    const maximized = isMaximized(window);
    if (fullScreen) window.fullScreen = false;
    if (maximized) window.setMaximize(false, false);
    const actual = window.frameGeometry;
    window.frameGeometry = { x, y, width: width > 0 ? width : actual.width, height: height > 0 ? height : actual.height };
    if (maximized) window.setMaximize(true, true);
    if (fullScreen) window.fullScreen = true;
    return true;
}

function track(window) {
    if (window.pid !== pid || !window.normalWindow) return;
    let name = null;
    let placed = false;
    let closed = false;
    let revision = 0;
    let settling = false;

    const report = () => {
        if (placed && !settling && !window.fullScreen && !isMaximized(window))
            callDBus(service, path, iface, "moved", name, window.frameGeometry.x, window.frameGeometry.y, revision);
    };
    const identify = () => {
        const next = nameOf(window);
        if (!next || next === name) return;
        name = next;
        const receive = (found, x, y, width, height, current) => {
            if (closed || name !== next) return;
            revision = current;
            const shouldReport = !placed || settling || found;
            settling = false;
            if (found) {
                placed = false;
                // Wayland can deliver the old geometry while the requested rectangle is still settling.
                settling = place(window, x, y, width, height);
            }
            placed = true;
            if (shouldReport) report();
            callDBus(service, path, iface, "watchPosition", next, revision, receive);
        };
        placed = false;
        callDBus(service, path, iface, "position", next, receive);
    };

    window.captionChanged.connect(identify);
    window.closed.connect(() => { closed = true; });
    window.frameGeometryChanged.connect(report);
    window.interactiveMoveResizeFinished.connect(report);
    identify();
}

workspace.windowAdded.connect(track);
workspace.windowList().forEach(track);
