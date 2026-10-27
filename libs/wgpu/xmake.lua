add_requires("wgpu-native")

-- GPU compute library over wgpu-native: device, buffers, layouts, command lists and
-- GPU data structures (GpuSoA). No rendering (the renderer builds its passes and
-- pipelines on it), no runtime Lattice.
target("Wgpu")
    set_kind("static")
    set_targetdir("$(builddir)/lib")
    if not is_plat("windows", "mingw") then
        add_cxflags("-fPIC")
    end
    add_files("wgpu/*.cpp")
    add_headerfiles("(wgpu/*.hpp)")
    add_includedirs(".", {public = true})
    add_packages("wgpu-native", {public = true})
    -- GpuSoA uploads StdData::SoA tables; Tasks for the CPU side of tests and benches.
    add_deps("StdData", "Tasks", {public = true})
    -- Standalone Logger and header-only utilities; no runtime linkage.
    add_packages("lattice-logger", {public = true})

target("Wgpu.tests")
    add_packages("lattice-test")
    set_kind("binary")
    set_targetdir("$(builddir)/tests")
    add_files("tests/*.cpp")
    add_deps("Wgpu")
    add_defines("WGPU_TESTS_SHADERS=\"" .. path.join(os.scriptdir(), "tests/shaders"):gsub("\\", "/") .. "\"")

-- GPU against CPU on the same work (BmRunner): xmake run Wgpu.bench [name]
target("Wgpu.bench")
    set_kind("binary")
    set_targetdir("$(builddir)/bench")
    add_files("bench/*.cpp")
    add_deps("Wgpu")
    add_defines("WGPU_BENCH_SHADERS=\"" .. path.join(os.scriptdir(), "bench/shaders"):gsub("\\", "/") .. "\"")
    add_packages("lbm-runner")
