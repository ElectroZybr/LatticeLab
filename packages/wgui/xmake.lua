includes("../actions")

add_requires("ixwebsocket v12.1.0", {configs = {use_tls = false}})
if is_plat("linux") then
    add_requires("node-api-headers v1.9.0")
end
if is_plat("linux") then
    add_requires("pkgconfig::dbus-1", {alias = "dbus-1"})
end

-- The contract of packages with panels: headers only, so they link nothing of the workspace.
target("Wgui.api")
    set_kind("headeronly")
    add_includedirs(".", {public = true})

-- Wgui.web builds the package's web/ and stages its optional config/ in the application root.
-- WGUI_PANELS tells compose.cpp the path to web/. The package also needs add_deps("Wgui.web").
rule("wgui.panels")
    on_load(function (target)
        local web = path.join(path.relative(target:scriptdir(), os.projectdir()), "web")
        target:add("defines", 'WGUI_PANELS="' .. web:gsub("\\", "/") .. '"')
    end)

target("Wgui.core")
    set_kind("static")
    add_files("wgui/*.cpp")
    add_includedirs(".", {public = true})
    add_packages("ixwebsocket")
    if is_plat("linux") then
        add_files("wgui/platform/KWin.cpp")
        add_packages("dbus-1", {public = true})
    end
    add_deps("Lattice", "Actions.core", "Wgui.api", "Json", {public = true})

-- The page, then the modules of every package with the rule wgui.panels, into the application root: one after
-- another, as they share node_modules.
target("Wgui.web")
    set_kind("phony")
    -- Built along with the page: Electron loads it, nothing links it.
    if is_plat("linux") then add_deps("Wgui.handles", {inherit = false}) end
    on_build(function (target)
        import("core.project.depend")
        import("core.project.project")
        import("lib.detect.find_tool")
        import("lab.layout")
        local web = path.join(target:scriptdir(), "web")
        layout.place(path.join(target:scriptdir(), "config"))
        local npm = function (args, envs)
            local name = is_host("windows") and "npm.cmd" or "npm"
            local found = assert(find_tool(name, {shell = is_host("windows")}), "Wgui web assets require Node.js 22.12+ and npm")
            os.vrunv(found.program, args, {curdir = web, envs = envs, shell = is_host("windows")})
        end
        local page = path.join(layout.root(), "packages", "wgui", "web")
        depend.on_changed(function () npm({"ci"}) end, {dependfile = target:dependfile("modules"),
            files = {path.join(web, "package-lock.json")}, changed = not os.isdir(path.join(web, "node_modules"))})
        local files = table.join(os.files(path.join(web, "src/**")), os.files(path.join(web, "packages/**")), {
            path.join(web, "package.json"), path.join(web, "index.html"), path.join(web, "popout.html"),
            path.join(web, "vite.config.js"), path.join(target:scriptdir(), "config", "style.css"),
            path.join(target:scriptdir(), "config", "theme", "style", "standard.css")
        })
        depend.on_changed(function () npm({"run", "build"}, {WGUI_WEB_OUT = page}) end, {
            dependfile = target:dependfile("web"), files = files, changed = not os.isfile(path.join(page, "index.html"))})
        for _, panels in pairs(project.targets()) do
            if panels:rule("wgui.panels") then
                local source = path.join(panels:scriptdir(), "web")
                local config = path.join(panels:scriptdir(), "config")
                if os.isdir(config) then layout.place(config) end
                local out = path.join(layout.root(), path.relative(source, os.projectdir()))
                depend.on_changed(function () npm({"run", "panels"}, {WGUI_PANELS = source, WGUI_PANELS_OUT = out}) end, {
                    dependfile = target:dependfile("panels-" .. panels:name()),
                    files = table.join(os.files(path.join(source, "**")), {path.join(web, "panels.vite.js")}),
                    changed = not os.isfile(path.join(out, "panels.js"))})
            end
        end
    end)

-- The native module of the Electron main process: shared GPU buffers of frames over the local socket (Linux).
if is_plat("linux") then
    target("Wgui.handles")
        set_kind("shared")
        set_basename("handles")
        set_extension(".node")
        set_prefixname("")
        add_files("electron/handles.cpp")
        add_packages("node-api-headers")
end

target("Wgui")
    set_kind("shared")
    add_files("compose.cpp")
    set_values("lab.files", "electron", "THIRD_PARTY_NOTICES.txt",
               "wgui/platform/kwin-placement.js")
    add_deps("Wgui.core", "Wgui.web")

target("Wgui.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp|HandleChannel_tests.cpp")
    if is_plat("linux") then add_files("tests/HandleChannel_tests.cpp") end
    add_packages("ixwebsocket")
    add_deps("Wgui.core", "StdIo.core")
