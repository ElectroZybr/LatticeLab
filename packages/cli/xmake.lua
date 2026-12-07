-- Runtime shell infrastructure: works with exports and the tree through views
-- passed by composition.
includes("../stdio")

target("CLI.core")
    set_kind("static")
    add_files("cli/*.cpp")
    add_includedirs(".", {public = true})
    add_packages("indicators")
    add_packages("lattice-sysinfo", {public = true})
    add_deps("Lattice", "Async", "StdIo.core", {public = true})

target("lcli")
    set_kind("binary")
    add_files("lcli/main.cpp")
    add_includedirs(".")
    on_load(function (target)
        import("lab.layout")
        target:set("targetdir", layout.root())
        target:set("rundir", layout.root())
    end)

target("CLI")
    set_kind("shared")
    add_files("compose.cpp")
    add_deps("CLI.core")
    add_deps("lcli", {inherit = false})
    set_values("lab.files", "config")

target("CLI.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("CLI.core")
