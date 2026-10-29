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
    set_kind("binary")
    set_targetdir("$(builddir)/tests")
    add_files("tests/*.cpp")
    add_packages("lattice-test")
    add_deps("Geometry")
    if has_config("geometry_gpu") then
        add_deps("Transfer.wgpu")
        add_defines("GEOMETRY_GPU")
    end

target("Geometry.bench")
    set_kind("binary")
    set_targetdir("$(builddir)/bench")
    add_files("bench/*.cpp")
    add_packages("lbm-runner")
    add_deps("Geometry")
