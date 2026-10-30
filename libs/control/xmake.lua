-- Built here with CURVE (libsodium) on every OS: a system libzmq may lack it.
add_requires("cppzmq")
add_requireconfs("cppzmq.zeromq", {override = true, system = false, configs = {curve = true}})

-- Control network between nodes: binary messages over ZeroMQ, CurveZMQ keys and an allow
-- list of peers, the handshake. Plain C++, no runtime.
target("Control")
    set_kind("static")
    set_targetdir("$(builddir)/lib")
    if not is_plat("windows", "mingw") then
        add_cxflags("-fPIC")
    end
    add_files("control/*.cpp")
    add_headerfiles("(control/*.hpp)")
    add_includedirs(".", {public = true})
    -- Header-only Lattice::Exception; no runtime linkage.
    add_packages("lattice", {links = {}, syslinks = {}, public = true})
    add_packages("cppzmq")

target("Control.tests")
    add_packages("lattice-test")
    set_kind("binary")
    set_targetdir("$(builddir)/tests")
    add_files("tests/*.cpp")
    add_deps("Control")

target("Control.bench")
    set_kind("binary")
    set_targetdir("$(builddir)/bench")
    add_files("bench/*.cpp")
    add_deps("Control")
    add_packages("lbm-runner", "cppzmq")
