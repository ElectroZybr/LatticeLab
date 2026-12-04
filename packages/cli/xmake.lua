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

target("CLI")
    set_kind("shared")
    add_files("compose.cpp")
    add_deps("CLI.core")
    set_values("lab.files", "config")

target("CLI.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("CLI.core")
