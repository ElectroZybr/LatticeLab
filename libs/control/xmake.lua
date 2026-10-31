-- Control network between nodes: binary messages over ZeroMQ, CurveZMQ keys and an allow
-- list of peers, the handshake, the channel of requests and events, the beacon in the local
-- network. Plain C++, no runtime.
target("Control")
    set_kind("static")
    add_files("control/*.cpp")
    add_headerfiles("(control/*.hpp)")
    add_includedirs(".", {public = true})
    -- Header-only Lattice::Exception; no runtime linkage.
    add_packages("lattice", {links = {}, syslinks = {}, public = true})
    add_packages("cppzmq")
    add_deps("Async", {public = true})
    -- The beacon's UDP socket (platform/Windows.hpp).
    if is_plat("windows", "mingw") then
        add_syslinks("ws2_32", "iphlpapi", {public = true})
    end

target("Control.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Control")

target("Control.bench")
    add_rules("lab.bench")
    add_files("bench/*.cpp")
    add_deps("Control")
    add_packages("cppzmq")
