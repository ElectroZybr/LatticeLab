add_requires("ixwebsocket v12.1.0", {configs = {use_tls = false}})
if is_plat("linux") then
    add_requires("pkgconfig::dbus-1", {alias = "dbus-1"})
end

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
    add_deps("Lattice", "StdIo.core", {public = true})

target("Wgui.web")
    set_kind("phony")
    on_build(function (target)
        import("core.project.depend")
        import("lib.detect.find_tool")
        local web = path.join(target:scriptdir(), "web")
        local files = table.join(os.files(path.join(web, "src/**")), {
            path.join(web, "package.json"), path.join(web, "package-lock.json"),
            path.join(web, "index.html"), path.join(web, "popout.html"), path.join(web, "vite.config.js")
        })
        depend.on_changed(function ()
            local npm = assert(find_tool("npm"), "Wgui web assets require Node.js 22.12+ and npm")
            os.vrunv(npm.program, {"ci"}, {curdir = web})
            os.vrunv(npm.program, {"run", "build"}, {curdir = web})
        end, {dependfile = target:dependfile("web"), files = files,
              changed = not os.isfile(path.join(web, "dist/index.html"))})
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
