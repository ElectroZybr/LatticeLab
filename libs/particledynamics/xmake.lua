-- Plain particle contracts, storage and spatial index.
-- src/NeighborList.* is not ported yet and is not built.
target("ParticleDynamics")
    set_kind("headeronly")
    add_headerfiles("(particledynamics/*.hpp)")
    add_includedirs(".", {public = true})
    add_deps("StdData", "Tasks", "Boundaries", {public = true})
    add_packages("glm", {public = true})
    -- Header-only Lattice::PipelineAPI under ForceField and BoundaryCondition; no runtime.
    add_packages("lattice", {links = {}, syslinks = {}, public = true})

target("ParticleDynamics.tests")
    add_packages("lattice-test")
    set_kind("binary")
    set_targetdir("$(builddir)/tests")
    add_files("tests/*.cpp")
    add_deps("ParticleDynamics")
