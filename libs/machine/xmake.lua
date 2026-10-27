-- This machine and its devices: the model and its executors side by side.
--   Machine       the node (lattice-sysinfo description), devices, CPU memory by NUMA node
--   Machine.wgpu  GPU devices over libs/wgpu
-- Plain C++: no Lattice runtime; the Nodes package composes them.
target("Machine")
    set_kind("headeronly")
    add_headerfiles("(machine/*.hpp)")
    add_includedirs(".", {public = true})
    add_deps("Tasks", "Transfer.cpu", "Transfer.tasks", {public = true})
    add_packages("lattice-sysinfo", {public = true})

target("Machine.wgpu")
    set_kind("headeronly")
    add_headerfiles("(machinewgpu/*.hpp)")
    add_deps("Machine", "Transfer.wgpu", {public = true})
