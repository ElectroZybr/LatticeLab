-- Bulk data between nodes: tagged messages from and into host memory over TCP (standalone asio)
-- and, on Linux with a system UCX, over InfiniBand, RoCE and shared memory; a connection bound to a
-- one-time token. Plain C++, no runtime.
option("fabric_ucx")
    set_default(true)
    set_showmenu(true)
    set_description("Fabric: the ucx:// backend when a system UCX is found (Linux)")
option_end()
if is_plat("linux") and has_config("fabric_ucx") then
    add_requires("pkgconfig::ucx", {optional = true, alias = "ucx"})
end

target("Fabric")
    set_kind("static")
    add_files("fabric/*.cpp")
    add_headerfiles("(fabric/*.hpp)")
    add_includedirs(".", {public = true})
    -- Header-only Lattice::Exception; no runtime linkage.
    add_packages("lattice", {links = {}, syslinks = {}, public = true})
    add_packages("asio")
    add_deps("Async", {public = true})
    if is_plat("linux") and has_config("fabric_ucx") then
        add_packages("ucx")
        on_config(function (target)
            if target:pkg("ucx") then target:add("defines", "FABRIC_UCX", {public = true}) end
        end)
    end
    if is_plat("windows", "mingw") then
        add_defines("_WIN32_WINNT=0x0A00")
        add_syslinks("ws2_32", "mswsock", {public = true})
    end

target("Fabric.tests")
    add_rules("lab.test")
    add_files("tests/unit/*.cpp")
    add_deps("Fabric")

target("Fabric.bench")
    add_rules("lab.bench")
    add_files("tests/bench/*.cpp")
    add_deps("Fabric")
    add_packages("asio")
