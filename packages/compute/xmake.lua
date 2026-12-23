-- Unified infrastructure package owning the shared Compute::Runtime, device sync,
-- centralized placement/plan tables, and Manual/HEFT placement scheduler.
target("Compute.manager")
    set_kind("static")
    add_files("compute/*.cpp")
    add_headerfiles("(compute/*.hpp)")
    add_includedirs(".", {public = true})
    add_deps("Compute.cpu", "Compute.wgpu", "Topology", {public = true})
    add_packages("lattice", {links = {}, syslinks = {}, public = true})

target("Compute")
    set_kind("shared")
    add_files("compose.cpp")
    add_deps("Lattice", "Compute.manager")

target("Compute.pkg.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Compute.manager", "Lattice", "Nodes.core", "Wgpu")
    add_deps("Compute", "Nodes", "StdIo", {inherit = false})
    add_packages("lattice-logger")
    set_rundir(path.absolute("../..", os.scriptdir()))

target("Compute.pkg.bench")
    add_rules("lab.bench")
    add_files("bench/*.cpp")
    add_deps("Compute.manager")
