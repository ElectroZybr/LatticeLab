target("Parallel")
    set_kind("headeronly")
    add_headerfiles("(parallel/*.hpp)")
    add_includedirs(".", {public = true})
    add_deps("Transfer", {public = true})
    add_packages("lattice", {links = {}, syslinks = {}, public = true})

target("Parallel.cpu")
    set_kind("headeronly")
    add_headerfiles("(parallelcpu/*.hpp)")
    add_deps("Parallel", "Tasks", {public = true})

target("Parallel.tests")
    set_kind("binary")
    set_targetdir("$(builddir)/tests")
    add_files("tests/*.cpp")
    add_deps("Parallel.cpu", "Data", "Geometry")
    add_packages("lattice-test")
    if is_plat("linux") then add_syslinks("pthread") end

target("Parallel.bench")
    set_kind("binary")
    set_targetdir("$(builddir)/bench")
    add_files("bench/*.cpp")
    add_deps("Parallel.cpu", "Data")
    add_packages("lbm-runner")
    if is_plat("linux") then add_syslinks("pthread") end
