-- Ordinary MD classes; usable without loading the package.
target("ClassicMD.core")
    set_kind("headeronly")
    add_headerfiles("(classicmd/*.hpp)")
    add_includedirs(".", {public = true})
    add_deps("Data.cpu", "ParticleDynamics", "Integrators", "Tasks", "Boundaries.cpu", "ForceFields.cpu", {public = true})
    -- Header-only Lattice::PipelineAPI; no runtime linkage.
    add_packages("lattice", {links = {}, syslinks = {}, public = true})

target("ClassicMD")
    set_kind("shared")
    add_files("compose.cpp")
    add_deps("Lattice", "ClassicMD.core", "Machine", "Integrators.wgpu", "Boundaries.wgpu", "ForceFields.wgpu",
             "Machine.wgpu", "Parallel.wgpu")

target("ClassicMD.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("ClassicMD.core", "Lattice", "Nodes.core", "Integrators.wgpu", "Boundaries.wgpu", "ForceFields.wgpu",
             "Machine.wgpu", "Parallel.wgpu", "Wgpu")
    -- The real packages, loaded by the composition test.
    add_deps("ClassicMD", "Nodes", "Scheduler", "StdIo", {inherit = false})
    add_packages("lattice-logger")
    set_rundir(path.absolute("../..", os.scriptdir()))

target("ClassicMD.bench")
    add_rules("lab.bench")
    add_files("bench/*.cpp")
    add_deps("ClassicMD.core")
