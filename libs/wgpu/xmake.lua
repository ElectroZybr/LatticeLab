-- GPU compute library over wgpu-native: device, buffers, layouts, command lists and
-- kernels. No rendering (the renderer builds its passes and pipelines on it), no runtime Lattice.
target("Wgpu")
    set_kind("shared")
    add_rules("utils.symbols.export_all", {export_classes = true})
    add_files("wgpu/*.cpp")
    add_defines('WGPU_SOURCE_ROOT="' .. os.projectdir():gsub("\\", "/") .. '"')
    add_headerfiles("(wgpu/*.hpp)")
    add_includedirs(".", {public = true})
    add_packages("wgpu-native", {public = true})
    set_values("lab.packages", "wgpu-native")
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
