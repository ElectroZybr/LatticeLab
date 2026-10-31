-- Parallel algorithms (reduce, scan) as a model with backends: descriptions over Parallel
-- accesses and Data arrays, executed by a backend; plain C++, no runtime.
target("Algorithms")
    set_kind("headeronly")
    add_headerfiles("(algorithms/*.hpp)")
    add_includedirs(".", {public = true})
    add_deps("Parallel", "Data", {public = true})

target("Algorithms.cpu")
    set_kind("headeronly")
    add_headerfiles("(algorithmscpu/*.hpp)")
    add_deps("Algorithms", "Parallel.cpu", "Tasks", {public = true})

target("Algorithms.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Algorithms.cpu")

target("Algorithms.bench")
    add_rules("lab.bench")
    add_files("bench/*.cpp")
    add_deps("Algorithms.cpu")
