-- Package: this machine — the node and its devices (libs/machine) in the tree.
target("Nodes")
    set_kind("shared")
    set_targetdir(".")
    add_files("compose.cpp")
    add_deps("Lattice", "Machine.wgpu")
