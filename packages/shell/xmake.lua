-- The router module has no branch of its own; Shell composes it.
includes("../actions")

add_requires("stb")
add_requires("glfw >=3.4", {configs = {wayland = is_plat("linux")}})

-- Header-only window & frame contracts: renderers depend on this without linking GLFW or Shell.core.
target("Shell.api")
    set_kind("headeronly")
    add_includedirs(".", {public = true})
    add_packages("glm", {public = true})

-- Window, input devices, keybinds and the window loop: ordinary classes.
target("Shell.core")
    set_kind("static")
    add_files("shell/*.cpp", "shell/platform/*.cpp")
    if is_plat("macosx") then
        add_files("shell/platform/*.mm")
        add_frameworks("QuartzCore", "AppKit")
    elseif is_plat("linux") then
        add_syslinks("dl")
    end
    add_packages("stb", "glfw", {public = true})
    add_deps("Shell.api", "Actions.core", {public = true})

target("Shell")
    set_kind("shared")
    add_files("compose.cpp")
    set_values("lab.files", "config")
    add_deps("Shell.core")

target("Shell.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Shell.core")
