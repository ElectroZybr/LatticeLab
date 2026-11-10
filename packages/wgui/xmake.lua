add_requires("ixwebsocket v12.1.0", {configs = {use_tls = false}})
if is_plat("linux") then
    add_requires("pkgconfig::dbus-1", {alias = "dbus-1"})
end

-- The contract of packages with panels: headers only, so they link nothing of the workspace.
target("Wgui.api")
    set_kind("headeronly")
    add_includedirs(".", {public = true})

-- A package with panels keeps only web/*.vue and web/panels.js; Wgui.web builds the module into build/wgui/<target>,
-- and WGUI_PANELS tells its compose.cpp where. The package also needs add_deps("Wgui.web").
rule("wgui.panels")
    on_load(function (target)
        import("core.project.config")
        local out = path.join(path.absolute(config.builddir(), os.projectdir()), "wgui", target:name())
        target:add("defines", 'WGUI_PANELS="' .. out:gsub("\\", "/") .. '"')
    end)

target("Wgui.core")
    set_kind("static")
    add_files("wgui/*.cpp")
    add_includedirs(".", {public = true})
    add_defines('WGUI_MODULE_ROOT="' .. os.scriptdir():gsub("\\", "/") .. '"')
    add_packages("ixwebsocket")
    if is_plat("linux") then
        add_files("wgui/platform/KWin.cpp")
        add_packages("dbus-1", {public = true})
    end
    add_deps("Lattice", "StdIo.core", "Wgui.api", {public = true})

-- The page, then the modules of every package with the rule wgui.panels: one after another, as they share node_modules.
target("Wgui.web")
    set_kind("phony")
    on_build(function (target)
        import("core.project.config")
        import("core.project.depend")
        import("core.project.project")
        import("lib.detect.find_tool")
        local web = path.join(target:scriptdir(), "web")
        local npm = function (args, envs)
            local found = assert(find_tool("npm"), "Wgui web assets require Node.js 22.12+ and npm")
            os.vrunv(found.program, args, {curdir = web, envs = envs})
        end
        depend.on_changed(function () npm({"ci"}) end, {dependfile = target:dependfile("modules"),
            files = {path.join(web, "package-lock.json")}, changed = not os.isdir(path.join(web, "node_modules"))})
        local files = table.join(os.files(path.join(web, "src/**")), {
            path.join(web, "package.json"), path.join(web, "index.html"), path.join(web, "popout.html"),
            path.join(web, "vite.config.js")
        })
        depend.on_changed(function () npm({"run", "build"}) end, {dependfile = target:dependfile("web"), files = files,
            changed = not os.isfile(path.join(web, "dist/index.html"))})
        for _, panels in pairs(project.targets()) do
            if panels:rule("wgui.panels") then
                local source = path.join(panels:scriptdir(), "web")
                local out = path.join(path.absolute(config.builddir(), os.projectdir()), "wgui", panels:name())
                depend.on_changed(function () npm({"run", "panels"}, {WGUI_PANELS = source, WGUI_PANELS_OUT = out}) end, {
                    dependfile = target:dependfile("panels-" .. panels:name()),
                    files = table.join(os.files(path.join(source, "**")), {path.join(web, "panels.vite.js")}),
                    changed = not os.isfile(path.join(out, "panels.js"))})
            end
        end
    end)

target("Wgui")
    set_kind("shared")
    add_files("compose.cpp")
    add_deps("Wgui.core", "Wgui.web")

target("Wgui.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_packages("ixwebsocket")
    add_deps("Wgui.core")
