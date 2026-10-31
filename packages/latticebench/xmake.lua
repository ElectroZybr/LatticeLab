-- Benchmark runner infrastructure over Lattice BmRunner.
target("Bench.core")
    set_kind("static")
    add_files("latticebench/*.cpp")
    add_includedirs(".", {public = true})
    add_deps("Lattice", {public = true})
    add_packages("lbm-runner", {public = true})

target("Bench")
    set_kind("shared")
    add_files("compose.cpp")
    add_deps("Bench.core")
    -- The run path of lbm-runner does not pass through the static core.
    add_packages("lbm-runner")

target("Bench.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Bench.core")
