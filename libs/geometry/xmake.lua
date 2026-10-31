option("geometry_gpu")
    set_default(false)
    set_showmenu(true)
    set_description("Enable GPU transfer coverage in Geometry.tests")
option_end()

target("Geometry")
    set_kind("headeronly")
    add_headerfiles("(geometry/*.hpp)")
    add_includedirs(".", {public = true})
    add_deps("Data", {public = true})

target("Geometry.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Geometry")
    if has_config("geometry_gpu") then
        add_deps("Transfer.wgpu")
        add_defines("GEOMETRY_GPU")
    end

target("Geometry.bench")
    add_rules("lab.bench")
    add_files("bench/*.cpp")
    add_deps("Geometry")
