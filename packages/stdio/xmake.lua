-- Document IO package (YAML, TOML, TSV, JSON).
-- Ordinary implementation can be linked and used without loading a plugin.
target("StdIo.core")
    set_kind("static")
    add_files("stdio/*.cpp")
    add_includedirs(".", {public = true})
    add_packages("toml++", "yaml-cpp")
    add_deps("Json")
    -- Only lattice-tools headers are used; ordinary IO does not link the runtime.
    add_packages("lattice", {links = {}, syslinks = {}, public = true})

target("StdIo")
    set_kind("shared")
    add_files("compose.cpp")
    add_deps("Lattice", "StdIo.core")

target("StdIo.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("StdIo.core", "Json")
