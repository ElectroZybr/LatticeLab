-- Runtime configuration serializer; a standalone package depending on StdIo.
target("Serialization.core")
    set_kind("static")
    add_files("serialization/*.cpp")
    add_includedirs(".", {public = true})
    add_deps("Lattice", "StdIo.core", {public = true})
    -- Data::Color: a cell type the configuration writes as "#RRGGBB".
    add_deps("Data")

target("Serialization")
    set_kind("shared")
    add_files("compose.cpp")
    add_deps("Lattice", "Serialization.core")

target("Serialization.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Lattice", "Serialization.core", "Data")
    add_deps("StdIo", "Serialization", {inherit = false})
    set_rundir(path.absolute("../..", os.scriptdir()))
