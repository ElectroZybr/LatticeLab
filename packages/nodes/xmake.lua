-- Package: this machine — the node and its devices (libs/machine) in the tree — and the
-- network of nodes (libs/control): other nodes are children connected by address and key.
target("Nodes")
    set_kind("shared")
    add_files("compose.cpp", "nodes/*.cpp", "bench/*.cpp")
    add_includedirs(".")
    add_deps("Lattice", "Machine.wgpu", "Control", "Fabric", "Transfer.fabric", "Topology", "Async", "CLI.core", "StdIo.core")
    add_packages("lbm-runner")

target("Nodes.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp", "nodes/KnownNodes.cpp", "nodes/Network.cpp")
    add_includedirs(".")
    add_deps("Control", "Fabric", "Transfer.fabric", "Topology", "Async", "StdIo.core", "CLI.core", "Lattice", "Machine.wgpu", "Data.wgpu")
    add_deps("Nodes", "StdIo", {inherit = false})
    add_packages("lattice-logger")
    set_rundir(path.absolute("../..", os.scriptdir()))
