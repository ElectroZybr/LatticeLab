-- Typed data resources over Transfer. No Lattice runtime or GPU dependency.
option("data_gpu")
    set_default(false)
    set_showmenu(true)
    set_description("Enable GPU array coverage and benchmarks in Data.tests/Data.bench")
option_end()

target("Data.wgpu")
    set_kind("headeronly")
    add_headerfiles("(datawgpu/*.hpp)")
    add_deps("Data", "Transfer.wgpu", {public = true})

target("Data")
    set_kind("headeronly")
    add_headerfiles("(data/*.hpp)")
    add_includedirs(".", {public = true})
    add_packages("lattice", {links = {}, syslinks = {}, public = true})
    add_deps("Transfer.cpu", {public = true})

target("Data.tests")
    add_packages("lattice-test")
    set_kind("binary")
    set_targetdir("$(builddir)/tests")
    add_files("tests/*.cpp")
    add_deps("Data")
    if has_config("data_gpu") then
        add_deps("Data.wgpu")
        add_defines("DATA_GPU", "DATA_TESTS_SHADERS=\"" .. path.join(os.scriptdir(), "tests/shaders"):gsub("\\", "/") .. "\"")
    end

target("Data.bench")
    set_kind("binary")
    set_targetdir("$(builddir)/bench")
    add_files("bench/*.cpp")
    add_deps("Data")
    add_packages("lbm-runner")
    if has_config("data_gpu") then
        add_deps("Data.wgpu")
        add_defines("DATA_GPU")
    end
