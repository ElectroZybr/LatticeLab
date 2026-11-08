-- Devices, the transports between their memories and the routes data takes: a model of data,
-- for routing, placement and the forecast of a cluster. Knows no transport, network or runtime.
target("Topology")
    set_kind("static")
    add_files("topology/*.cpp")
    add_headerfiles("(topology/*.hpp)")
    add_includedirs(".", {public = true})
    -- Header-only Lattice::Exception; no runtime linkage.
    add_packages("lattice", {links = {}, syslinks = {}, public = true})

target("Topology.tests")
    add_rules("lab.test")
    add_files("tests/unit/*.cpp")
    add_deps("Topology")

target("Topology.bench")
    add_rules("lab.bench")
    add_files("tests/bench/*.cpp")
    add_deps("Topology")
