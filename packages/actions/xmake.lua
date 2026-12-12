-- Abstract input routing over runtime exports: ActionRouter (Lattice::Table), InputAPI, InputState, InputTargetAPI.
target("Actions.core")
    set_kind("static")
    add_files("actions/*.cpp")
    add_includedirs(".", {public = true})
    add_packages("glm", {public = true})
    add_deps("Lattice", {public = true})

target("Actions")
    set_kind("shared")
    add_files("compose.cpp")
    add_deps("Actions.core")

target("Actions.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Actions.core")
