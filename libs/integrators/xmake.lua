-- Plain integrators: the scheme of a step around the rest of it (a Lattice::PipelineAPI).
target("Integrators")
    set_kind("static")
    set_targetdir("$(builddir)/lib")
    if not is_plat("windows", "mingw") then
        add_cxflags("-fPIC")
    end
    add_files("integrators/*.cpp")
    add_headerfiles("(integrators/*.hpp)")
    add_includedirs(".", {public = true})
    add_deps("ParticleDynamics", {public = true})
    -- Header-only Lattice::PipelineAPI; no runtime linkage.
    add_packages("lattice", {links = {}, syslinks = {}, public = true})

target("Integrators.tests")
    add_packages("lattice-test")
    set_kind("binary")
    set_targetdir("$(builddir)/tests")
    add_files("tests/*.cpp")
    add_deps("Integrators")

target("Integrators.bench")
    set_kind("binary")
    set_targetdir("$(builddir)/bench")
    add_files("bench/*.cpp")
    add_deps("Integrators")
    add_packages("lbm-runner")
    if is_plat("linux") then add_syslinks("pthread") end
