target("Terminal-wgui.core")
    set_kind("static")
    add_files("terminal-wgui/*.cpp")
    add_includedirs(".", {public = true})
    if is_plat("linux") then
        add_syslinks("util")
    end
    add_deps("Lattice", "Wgui.api", {public = true})

target("Terminal-wgui")
    set_kind("shared")
    add_files("compose.cpp")
    add_rules("wgui.panels")
    add_deps("Terminal-wgui.core", "Wgui.web")

target("Terminal-wgui.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Terminal-wgui.core")
