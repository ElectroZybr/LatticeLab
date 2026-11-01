-- Parallel algorithms (reduce, scan, copy) as a model with backends: the Blocks grouping
-- shared by backends, the CPU backend over spans and a Tasks::Team; plain C++, no runtime.
target("Algorithms")
    set_kind("headeronly")
    add_headerfiles("(algorithms/*.hpp)")
    add_includedirs(".", {public = true})

target("Algorithms.cpu")
    set_kind("headeronly")
    add_headerfiles("(algorithmscpu/*.hpp)")
    add_deps("Algorithms", "Tasks", {public = true})
    add_packages("lattice", {links = {}, syslinks = {}, public = true})

target("Algorithms.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Algorithms.cpu")

target("Algorithms.bench")
    add_rules("lab.bench")
    add_files("bench/*.cpp")
    add_deps("Algorithms.cpu")
