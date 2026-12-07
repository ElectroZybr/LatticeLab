add_requires("stb")

target("Capture.core")
    set_kind("static")
    add_files("capture/*.cpp")
    add_includedirs(".", {public = true})
    add_packages("stb")
    add_deps("Graphics.core", {public = true})

target("Capture")
    set_kind("shared")
    add_files("compose.cpp")
    add_deps("Lattice", "Capture.core")

target("Capture.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Capture.core", "Lattice")
