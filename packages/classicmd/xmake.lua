-- Ordinary MD classes over Compute; backend-agnostic model without WGPU or Lattice runtime.
target("ClassicMD.core")
    set_kind("headeronly")
    add_headerfiles("(classicmd/*.hpp)")
    add_includedirs(".", {public = true})
    add_deps("Data.cpu", "ParticleDynamics", "Integrators", "Boundaries", "ForceFields", "Compute.core",
             "Tasks", {public = true})
    add_packages("lattice", {links = {}, syslinks = {}, public = true})

target("ClassicMD")
    set_kind("shared")
    add_files("compose.cpp")
    add_deps("Lattice", "ClassicMD.core", "Machine", "Integrators.cpu", "Integrators.wgpu", "Boundaries.cpu",
             "Boundaries.wgpu", "ForceFields.cpu", "ForceFields.wgpu")

target("ClassicMD.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("ClassicMD.core", "Lattice", "Nodes.core", "Integrators.cpu", "Integrators.wgpu", "Boundaries.cpu",
             "Boundaries.wgpu", "ForceFields.cpu", "ForceFields.wgpu", "Compute.cpu", "Compute.wgpu", "Machine.wgpu",
             "Wgpu")
    -- The real packages, loaded by the composition test.
    add_deps("ClassicMD", "Compute", "Nodes", "StdIo", "Graphics", {inherit = false})
    add_packages("lattice-logger")
    set_rundir(path.absolute("../..", os.scriptdir()))

target("ClassicMD.bench")
    add_rules("lab.bench")
    add_files("bench/*.cpp")
    add_deps("ClassicMD.core", "Integrators.cpu", "Boundaries.cpu", "ForceFields.cpu", "Compute.cpu", "Machine")
