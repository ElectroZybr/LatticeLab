-- Versioned data and CPU storage; header-only Lattice errors, no runtime linkage.
option("transfer_gpu")
    set_default(false)
    set_showmenu(true)
    set_description("Enable WGPU coverage and benchmarks in Transfer.tests/Transfer.bench")
option_end()

target("Transfer")
    set_kind("static")
    set_targetdir("$(builddir)/lib")
    add_files("transfer/*.cpp")
    add_headerfiles("(transfer/*.hpp)")
    add_includedirs(".", {public = true})
    add_packages("lattice", {links = {}, syslinks = {}, public = true})
    add_deps("Async", {public = true})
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
    add_deps("Transfer.cpu", "Transfer.tasks")
    if has_config("transfer_gpu") then
        add_deps("Transfer.wgpu")
        add_defines("TRANSFER_GPU")
    end
    if is_plat("linux") then add_syslinks("pthread") end

target("Transfer.bench")
    set_kind("binary")
    set_targetdir("$(builddir)/bench")
    add_files("bench/*.cpp")
    add_deps("Transfer.cpu")
    add_packages("lbm-runner")
    if has_config("transfer_gpu") then
        add_deps("Transfer.wgpu")
        add_defines("TRANSFER_GPU")
    end

target("Transfer.tasks")
    set_kind("headeronly")
    add_headerfiles("(transfertasks/*.hpp)")
    add_includedirs(".", {public = true})
    add_deps("Transfer", "Tasks", {public = true})

target("Transfer.wgpu")
    set_kind("static")
    set_targetdir("$(builddir)/lib")
    add_files("transferwgpu/*.cpp")
    add_headerfiles("(transferwgpu/*.hpp)")
    add_deps("Transfer.cpu", "Wgpu", {public = true})
    if not is_plat("windows", "mingw") then add_cxflags("-fPIC") end
