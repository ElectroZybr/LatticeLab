-- Versioned data and CPU storage; header-only Lattice errors, no runtime linkage.
target("Transfer")
    set_kind("static")
    set_targetdir("$(builddir)/lib")
    add_files("transfer/*.cpp")
    add_headerfiles("(transfer/*.hpp)")
    add_includedirs(".", {public = true})
    add_packages("lattice", {links = {}, syslinks = {}, public = true})
    if not is_plat("windows", "mingw") then add_cxflags("-fPIC") end

target("Transfer.cpu")
    set_kind("static")
    set_targetdir("$(builddir)/lib")
    add_files("transfercpu/*.cpp")
    add_headerfiles("(transfercpu/*.hpp)")
    add_deps("Transfer", {public = true})
    if not is_plat("windows", "mingw") then add_cxflags("-fPIC") end

target("Transfer.tests")
    add_packages("lattice-test")
    set_kind("binary")
    set_targetdir("$(builddir)/tests")
    add_files("tests/*.cpp")
    add_deps("Transfer.cpu")
    if is_plat("linux") then add_syslinks("pthread") end

target("Transfer.bench")
    set_kind("binary")
    set_targetdir("$(builddir)/bench")
    add_files("bench/*.cpp")
    add_deps("Transfer.cpu")
    add_packages("lbm-runner")
