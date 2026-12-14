-- GPU compute library over WebGPU (Dawn): device, buffers, layouts, command lists and
-- kernels. No rendering (the renderer builds its passes and pipelines on it), no runtime Lattice.
target("Wgpu")
    set_kind("shared")
    add_rules("utils.symbols.export_all", {export_classes = true, export_filter = function (symbol)
        return symbol:startswith("?") and not symbol:startswith("??_G") and not symbol:startswith("??_E")
    end})
    add_files("wgpu/*.cpp")
    add_defines('WGPU_SOURCE_ROOT="' .. os.projectdir():gsub("\\", "/") .. '"')
    add_headerfiles("(wgpu/*.hpp)")
    add_includedirs(".", {public = true})
    add_packages("dawn", {public = true})
    set_values("lab.packages", "dawn")
    -- Tasks for the CPU side of tests and benches.
    add_deps("Tasks", {public = true})
    -- Standalone Logger and header-only utilities; no runtime linkage.
    add_packages("lattice-logger", {public = true})

target("Wgpu.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Wgpu")
    add_defines("WGPU_TESTS_SHADERS=\"" .. path.join(os.scriptdir(), "tests/shaders"):gsub("\\", "/") .. "\"")

-- GPU against CPU on the same work (BmRunner): xmake run Wgpu.bench [name]
target("Wgpu.bench")
    add_rules("lab.bench")
    add_files("bench/*.cpp")
    add_deps("Wgpu")
    add_defines("WGPU_BENCH_SHADERS=\"" .. path.join(os.scriptdir(), "bench/shaders"):gsub("\\", "/") .. "\"")
