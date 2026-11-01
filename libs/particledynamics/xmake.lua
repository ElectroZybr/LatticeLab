-- Plain particle contracts and storage.
target("ParticleDynamics")
    set_kind("headeronly")
    add_headerfiles("(particledynamics/*.hpp)")
    add_includedirs(".", {public = true})
    -- Parallel::StageAPI under ForceField and BoundaryCondition: stages declare their columns.
    add_deps("Data", "Tasks", "Transfer.cpu", "Parallel", {public = true})
    add_packages("glm", {public = true})
    -- Header-only Lattice headers; no runtime.
    add_packages("lattice", {links = {}, syslinks = {}, public = true})

target("ParticleDynamics.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("ParticleDynamics")
