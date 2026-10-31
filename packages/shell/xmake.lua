-- The router module has no branch of its own; Shell composes it.
includes("../actions")

add_requires("stb", "glfw")

-- Window, input devices, keybinds and the window loop: ordinary classes.
target("Shell.core")
    set_kind("static")
    add_files("shell/*.cpp")
    -- What the window needs from its OS: the adapter of the target only.
    if is_plat("windows", "mingw") then
        add_files("shell/platform/Windows.cpp")
    elseif is_plat("macosx") then
        add_files("shell/platform/Apple.cpp")
    else
        add_files("shell/platform/Linux.cpp")
    end
    if is_plat("macosx") then
        add_files("shell/*.mm")
        add_frameworks("QuartzCore", "AppKit")
    end
    add_packages("stb", "glfw", {public = true})
    if is_plat("linux") then
        add_syslinks("dl")
    end
    add_includedirs(".", {public = true})
    add_deps("StdIo.core", "Actions.core", {public = true})

target("Shell")
    set_kind("shared")
    add_files("compose.cpp")
    add_deps("Shell.core")

target("Shell.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Shell.core")
