-- The serializer module has no branch of its own; StdIo composes it.
includes("../serialization")

target("StdIo.api")
    set_kind("headeronly")
    add_includedirs(".", {public = true})

-- Ordinary implementation can be linked and used without loading a plugin.
target("StdIo.core")
    set_kind("static")
    add_files("stdio/*.cpp")
    add_includedirs(".", {public = true})
    add_packages("toml++", "yaml-cpp", "nlohmann_json", {public = true})
    -- Only Value headers are used; ordinary IO does not link the runtime.
    add_packages("lattice", {links = {}, syslinks = {}})

target("StdIo")
    set_kind("shared")
    add_files("compose.cpp")
    add_deps("Lattice", "StdIo.core", "Serialization.core")

target("StdIo.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_packages("lattice", {links = {}, syslinks = {}})
    add_deps("StdIo.core")
