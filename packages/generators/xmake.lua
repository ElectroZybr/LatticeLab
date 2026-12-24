-- Composable particle scene generators (RandomFill, LatticeFill) over Geometry and ParticleSinkAPI.
target("Generators.core")
    set_kind("headeronly")
    add_headerfiles("(generators/*.hpp)")
    add_includedirs(".", {public = true})
    add_deps("ParticleDynamics", "Geometry", {public = true})
    add_packages("lattice", {links = {}, syslinks = {}, public = true})

target("Generators")
    set_kind("shared")
    add_files("compose.cpp")
    add_deps("Lattice", "Generators.core")

target("Generators.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Generators.core", "Lattice", "Nodes.core", "ClassicMD.core", "Compute.cpu", "Compute.wgpu",
             "Machine.wgpu", "Wgpu")
    add_deps("Generators", "Geometry.pkg", "ClassicMD", "Compute", "Nodes", "StdIo", "Graphics", {inherit = false})
    add_packages("lattice-logger")
    set_rundir(path.absolute("../..", os.scriptdir()))
