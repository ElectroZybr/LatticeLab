-- Runs checks of any kind by name, knowing nothing of what they check.
target("Checks.core")
    set_kind("static")
    add_files("checks/*.cpp")
    add_includedirs(".", {public = true})
    add_deps("Lattice", {public = true})
    add_packages("lbm-runner", {public = true})

target("Checks")
    set_kind("shared")
    add_files("compose.cpp")
    add_deps("Checks.core")
    -- The run path of lbm-runner does not pass through the static core.
    add_packages("lbm-runner")

target("Checks.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Checks.core")
