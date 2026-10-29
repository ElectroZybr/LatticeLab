-- Parallel algorithms (reduce, scan) as a model with backends; plain C++, no runtime.
target("Algorithms")
    set_kind("headeronly")
    add_headerfiles("(algorithms/*.hpp)")
    add_includedirs(".", {public = true})
    add_packages("lattice", {links = {}, syslinks = {}, public = true})

target("Algorithms.cpu")
    set_kind("headeronly")
    add_headerfiles("(algorithmscpu/*.hpp)")
    add_deps("Algorithms", "Tasks", {public = true})

target("Algorithms.tests")
    set_kind("binary")
    set_targetdir("$(builddir)/tests")
    add_files("tests/*.cpp")
    add_deps("Algorithms.cpu")
    add_packages("lattice-test")
    if is_plat("linux") then add_syslinks("pthread") end

target("Algorithms.bench")
    set_kind("binary")
    set_targetdir("$(builddir)/bench")
    add_files("bench/*.cpp")
    add_deps("Algorithms.cpu")
    add_packages("lbm-runner")
    if is_plat("linux") then add_syslinks("pthread") end
