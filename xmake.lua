set_project("LatticeLab")
set_version("0.1.4")
set_languages("c++23")

add_rules("mode.debug", "mode.release")
add_rules("plugin.compile_commands.autoupdate", {outputdir = "."})

includes("xmake/options.lua")
includes("xmake/rules.lua")
add_rules("lab.defaults")
includes("xmake/dependencies.lua")
includes("xmake/modules.lua")
includes("xmake/tasks.lua")

target("LatticeLab")
    set_kind("binary")
    set_targetdir(".")
    add_files("main.cpp")
    add_deps("Lattice")
