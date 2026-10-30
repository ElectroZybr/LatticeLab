-- Package: this machine — the node and its devices (libs/machine) in the tree — and the
-- network of nodes (libs/control): other nodes are children connected by address and key.
target("Nodes")
    set_kind("shared")
    set_targetdir(".")
    add_files("compose.cpp", "nodes/*.cpp")
    add_includedirs(".")
    add_deps("Lattice", "Machine.wgpu", "Control", "Async", "CLI.core", "StdIo.core")
