includes("../actions")

add_requires("stb")
add_requires("glfw >=3.4", {configs = {wayland = is_plat("linux")}})
add_requires("libsdl3", {alias = "sdl3"})

-- Header-only window & frame contracts: renderers and GUI depend on this without linking GLFW or WindowManager.core.
target("WindowManager.api")
    set_kind("headeronly")
    add_includedirs(".", {public = true})
    add_packages("glm", {public = true})

-- Native window backends (SDL3/GLFW) and multi-window host loop.
target("WindowManager.core")
    set_kind("static")
    add_files("window-manager/*.cpp")
    add_files("window-manager/platform/StbImage.cpp")
    if is_plat("macosx") then
        add_files("window-manager/platform/MetalLayer.mm")
        add_frameworks("Cocoa", "QuartzCore")
    elseif is_plat("linux") then
        add_syslinks("dl")
        -- Static libSDL3.a and libglfw3.a both embed wayland-scanner protocol descriptors.
        add_shflags("-Wl,--allow-multiple-definition", {force = true, public = true})
        add_ldflags("-Wl,--allow-multiple-definition", {force = true, public = true})
    elseif is_plat("windows") then
        add_syslinks("comdlg32")
    end
    add_packages("stb", "glfw", "sdl3", {public = true})
    add_deps("WindowManager.api", "Actions.core", {public = true})

target("WindowManager")
    set_kind("shared")
    add_files("compose.cpp")
    add_deps("WindowManager.core")

target("WindowManager.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("WindowManager.core")
