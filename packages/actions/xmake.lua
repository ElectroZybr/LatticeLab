-- Input routing over runtime exports. ActionRouter and BindsLoader are ordinary infrastructure code
-- without a branch of its own; a window package (Shell, Wgui) places them in its branch.
includes("../stdio")

target("Actions.core")
    set_kind("static")
    add_files("actions/*.cpp")
    add_includedirs(".", {public = true})
    add_deps("Lattice", "StdIo.core", {public = true})

target("Actions.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Actions.core")
