-- Typed data model and mirrored CPU/WGPU backends. No Lattice runtime dependency.
--   Data       model: schemas, Buffer, Uniform, Array, Table, Publication, Input (Transfer only)
--   Data.cpu   CPU views and lease access (Transfer.cpu)
--   Data.wgpu  WGPU views and bindings (Transfer.wgpu)
option("data_gpu")
    set_default(false)
    set_showmenu(true)
    set_description("Enable GPU array coverage and benchmarks in Data.tests/Data.bench")
option_end()

target("Data")
    set_kind("headeronly")
    add_headerfiles("(data/*.hpp)")
    add_includedirs(".", {public = true})
    add_packages("lattice", {links = {}, syslinks = {}, public = true})
    add_deps("Transfer", {public = true})

target("Data.cpu")
    set_kind("headeronly")
    add_headerfiles("(data-cpu/*.hpp)")
    add_deps("Data", "Transfer.cpu", {public = true})

target("Data.wgpu")
    set_kind("headeronly")
    add_headerfiles("(data-wgpu/*.hpp)")
    add_defines('DATA_SHADERS="' .. path.join(os.scriptdir(), "shaders"):gsub("\\", "/") .. '"', {public = true})
    add_deps("Data", "Transfer.wgpu", "Wgpu", {public = true})
    after_build(function (target)
        import("lab.layout")
        layout.place(path.join(target:scriptdir(), "shaders"))
    end)

target("Data.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Data.cpu")
    if has_config("data_gpu") then
        add_deps("Data.wgpu")
        add_defines("DATA_GPU")
    end

target("Data.bench")
    add_rules("lab.bench")
    add_files("bench/*.cpp")
    add_deps("Data.cpu")
    if has_config("data_gpu") then
        add_deps("Data.wgpu")
        add_defines("DATA_GPU")
    end
