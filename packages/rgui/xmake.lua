add_requires("stb")
add_requires("lunasvg")
add_requires("rmlui 6.3", {configs = {shared = true}})

-- Header-only UI view contract: panels and compositor packages depend on this without linking Rgui.core or Wgpu.
target("Rgui.api")
    set_kind("headeronly")
    add_includedirs(".", {public = true})
    add_packages("rmlui", "glm", {public = true})
    add_deps("Lattice", {public = true})

-- Header-only GPU external texture contract: only GPU panels (Graphics-rgui, Telemetry-rgui) depend on this.
target("Rgui.gpu")
    set_kind("headeronly")
    add_includedirs(".", {public = true})
    add_deps("Rgui.api", "Wgpu", {public = true})

target("Rgui.core")
    set_kind("static")
    add_files("rgui/*.cpp", "rgui/shell/*.cpp")
    add_defines('RGUI_SHADERS="' .. path.join(os.scriptdir(), "shaders"):gsub("\\", "/") .. '"')
    add_defines('RGUI_CONFIG="' .. path.join(os.scriptdir(), "config", "rgui"):gsub("\\", "/") .. '"')
    add_includedirs(".", {public = true})
    add_packages("stb", "lunasvg")
    add_deps("Rgui.api", "Rgui.gpu", "Wgpu", "WindowManager.api", {public = true})

target("Rgui.ui")
    set_kind("static")
    add_files("rgui/ui/**.cpp")
    add_includedirs(".", {public = true})
    add_deps("Rgui.api", "Lattice", {public = true})

target("Rgui")
    set_kind("shared")
    add_files("compose.cpp")
    set_values("lab.files", "config", "native.yaml")
    add_deps("Lattice", "Rgui.core", "Rgui.ui", "Machine.wgpu")
    after_build(function (target)
        import("lab.layout")
        for _, owner in ipairs(table.join({target}, target:orderdeps())) do
            for _, pkg in ipairs(owner:orderpkgs()) do
                if pkg:name() == "rmlui" then
                    for _, filename in ipairs(table.wrap(pkg:libraryfiles())) do
                        if filename:match("%.so[%d%.]*$") or filename:endswith(".dylib") or filename:endswith(".dll") then
                            os.cp(filename, layout.libdir(), {copy_if_different = true})
                        end
                    end
                end
            end
        end
    end)

target("Rgui.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Rgui.core", "Rgui.ui", "Lattice", "WindowManager.core")
