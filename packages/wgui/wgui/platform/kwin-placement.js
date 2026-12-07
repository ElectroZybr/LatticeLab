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

function screenFor(x, y, width, height) {
    const screens = workspace.screens;
    const visible = screens.find((screen) => {
        const area = screen.geometry;
        return x < area.x + area.width && x + width > area.x && y >= area.y && y < area.y + area.height;
    });
    if (!visible) return null;
    const centerX = x + width / 2;
    const centerY = y + height / 2;
    return screens.find(({ geometry: area }) =>
        centerX >= area.x && centerX < area.x + area.width &&
        centerY >= area.y && centerY < area.y + area.height) ?? visible;
}

function positionOnScreen(box, from, to) {
    const { x, y, width, height } = to.geometry;
    const offsetX = from ? box.x - from.geometry.x : (width - box.width) / 2;
    const offsetY = from ? box.y - from.geometry.y : (height - box.height) / 2;
    return {
        x: x + Math.min(Math.max(0, offsetX), Math.max(0, width - box.width)),
        y: y + Math.min(Math.max(0, offsetY), Math.max(0, height - box.height)),
        width: box.width,
        height: box.height,
    };
}

function track(window) {
    if (window.pid !== pid || !window.normalWindow) return;
    let name = null;
    let placed = false;
    let closed = false;
    let revision = 0;
    let settling = false;
    let normalBox = null;
    let pendingPosition = null;
    let restoringOutput = null;

    const report = () => {
        if (!placed || closed) return;
        if (restoringOutput) {
            if (window.output !== restoringOutput) return;
            restoringOutput = null;
        }
        if (window.fullScreen || isMaximized(window)) {
            const box = normalBox ?? window.frameGeometry;
            const source = screenFor(box.x, box.y, box.width, box.height);
            if (!window.output || (normalBox && source === window.output)) return;
            // Save a normal position on the new output while KWin owns the expanded frame.
            normalBox = positionOnScreen(box, source, window.output);
            if (pendingPosition) pendingPosition = normalBox;
            callDBus(service, path, iface, "moved", name, normalBox.x, normalBox.y, revision);
            return;
        }
        if (pendingPosition) {
            const { x, y } = pendingPosition;
            const actual = window.frameGeometry;
            pendingPosition = null;
            if (x !== actual.x || y !== actual.y) {
                // Electron owns the size. Retain the frame's current extent while moving it.
                settling = true;
                window.frameGeometry = { x, y, width: actual.width, height: actual.height };
            }
        }
        if (!settling) {
            normalBox = window.frameGeometry;
            callDBus(service, path, iface, "moved", name, normalBox.x, normalBox.y, revision);
        }
    };
    const identify = () => {
        const next = nameOf(window);
        if (!next || next === name) return;
        name = next;
        normalBox = null;
        pendingPosition = null;
        restoringOutput = null;
        const receive = (found, x, y, width, height, current) => {
            if (closed || name !== next) return;
            revision = current;
            const shouldReport = !placed || settling || found;
            settling = false;
            restoringOutput = null;
            if (found) {
                placed = false;
                const actual = window.frameGeometry;
                normalBox = { x, y, width: width > 0 ? width : actual.width, height: height > 0 ? height : actual.height };
                const screen = screenFor(x, y, normalBox.width, normalBox.height);
                pendingPosition = screen ? normalBox : null;
                // Keep the requested normal position until a frame in normal mode is available.
                if (screen && (window.fullScreen || isMaximized(window)) && screen !== window.output) {
                    restoringOutput = screen;
                    workspace.sendClientToScreen(window, screen);
                }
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
    window.outputChanged.connect(() => {
        if (window.fullScreen || isMaximized(window)) report();
    });
    window.fullScreenChanged.connect(report);
    window.maximizedChanged.connect(report);
    window.interactiveMoveResizeFinished.connect(report);
    identify();
}

workspace.windowAdded.connect(track);
workspace.windowList().forEach(track);
callDBus(service, path, iface, "ready");
