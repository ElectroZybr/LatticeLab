add_requires("rmlui 6.3", {configs = {shared = true}})

-- Header-only UI view contract: panels and compositor packages depend on this without linking Rgui.core or Wgpu.
target("Rgui.api")
    set_kind("headeronly")
    add_includedirs(".", {public = true})
    add_packages("rmlui", {public = true})

target("Rgui.core")
    set_kind("static")
    add_files("rgui/*.cpp")
    add_defines('RGUI_SHADERS="' .. path.join(os.scriptdir(), "shaders"):gsub("\\", "/") .. '"')
    add_defines('RGUI_ASSETS="' .. path.join(os.scriptdir(), "assets"):gsub("\\", "/") .. '"')
    add_includedirs(".", {public = true})
    add_packages("glm", {public = true})
    add_deps("Rgui.api", "Wgpu", "Shell.api", "Actions.core", {public = true})

target("Rgui")
    set_kind("shared")
    add_files("compose.cpp")
    set_values("lab.files", "assets")
    add_deps("Lattice", "Rgui.core", "Machine.wgpu")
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
    add_deps("Rgui.core")
