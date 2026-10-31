-- Input routing over runtime exports. ActionRouter is ordinary infrastructure code
-- without a branch of its own; the Shell package places one router in its branch.
target("Actions.core")
    set_kind("static")
    add_files("actions/*.cpp")
    add_includedirs(".", {public = true})
    add_deps("Lattice", {public = true})

target("Actions.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Actions.core")
