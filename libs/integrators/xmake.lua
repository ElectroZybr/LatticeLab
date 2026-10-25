-- Plain integrators: the scheme of a step around the rest of it (a Lattice::PipelineAPI).
-- src/KDK.cpp and src/StepOps.hpp are not ported yet and are not built.
target("Integrators")
    set_kind("static")
    set_targetdir("$(builddir)/lib")
    if not is_plat("windows", "mingw") then
        add_cxflags("-fPIC")
    end
    add_files("integrators/Verlet.cpp")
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
