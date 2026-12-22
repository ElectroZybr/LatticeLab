-- Package: this machine — the node and its devices (libs/machine) in the tree — and the
-- network of nodes (libs/control): other nodes are children connected by address and key.
target("Nodes.core")
    set_kind("static")
    add_files("nodes/*.cpp")
    add_includedirs(".", {public = true})
    add_deps("Lattice", "Machine.wgpu", "Control", "Fabric", "Transfer.fabric", "Topology", "Async", {public = true})

target("Nodes")
    set_kind("shared")
    add_files("compose.cpp", "bench/*.cpp")
    add_deps("Nodes.core")
    add_packages("lbm-runner")

target("Nodes.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Nodes.core", "Data.cpu", "Data.wgpu", "StdIo.core")
    add_deps("Nodes", "StdIo", {inherit = false})
    add_packages("lattice-logger")
    set_rundir(path.absolute("../..", os.scriptdir()))
