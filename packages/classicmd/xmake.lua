-- Ordinary MD classes; usable without loading the package.
target("ClassicMD.core")
    set_kind("headeronly")
    add_headerfiles("(classicmd/*.hpp)")
    add_includedirs(".", {public = true})
    add_deps("Data", "ParticleDynamics", "Integrators", "Tasks", "Boundaries.cpu", {public = true})
    -- Header-only Lattice::PipelineAPI; no runtime linkage.
    add_packages("lattice", {links = {}, syslinks = {}, public = true})

target("ClassicMD")
    set_kind("shared")
    set_targetdir(".")
    add_files("compose.cpp")
    add_deps("Lattice", "ClassicMD.core", "Machine")

target("ClassicMD.tests")
    add_packages("lattice-test")
    set_kind("binary")
    set_targetdir("$(builddir)/tests")
    add_files("tests/*.cpp")
    add_deps("ClassicMD.core")

target("ClassicMD.bench")
    set_kind("binary")
    set_targetdir("$(builddir)/bench")
    add_files("bench/*.cpp")
    add_deps("ClassicMD.core")
    add_packages("lbm-runner")
    if is_plat("linux") then add_syslinks("pthread") end
