add_requires("glm")

-- Rendering building blocks over WGPU: Render, viewports, scene objects, cameras,
-- controllers. Ordinary classes; compose.cpp builds the render branch of a window.
target("Graphics.core")
    set_kind("static")
    set_targetdir("$(builddir)/lib")
    if not is_plat("windows", "mingw") then
        add_cxflags("-fPIC")
    end
    -- WGSL sources are files in shaders/, read when an object is created.
    add_files("graphics/**.cpp")
    add_defines("GRAPHICS_SHADERS=\"" .. path.join(os.scriptdir(), "shaders"):gsub("\\", "/") .. "\"")
    add_includedirs(".", {public = true})
    add_packages("glm", {public = true})
    -- Boundaries.wgpu: the geometry machine, for the surface of published boundaries.
    add_deps("Wgpu", "Shell.core", "Boundaries.wgpu", {public = true})
    add_deps("Transfer.wgpu", {public = true})

-- Composition: the render branch of one window (Shell nests it).
target("Graphics")
    set_kind("shared")
    set_targetdir(".")
    add_files("compose.cpp")
    -- ParticleDynamics: the contract of published particles, not a simulation.
    add_deps("Lattice", "Graphics.core", "ParticleDynamics", "Machine.wgpu")

target("Graphics.tests")
    add_packages("lattice-test")
    set_kind("binary")
    set_targetdir("$(builddir)/tests")
    add_files("tests/*.cpp")
    add_deps("Graphics.core", "Boundaries.cpu", "Transfer.tasks")
    add_defines("TEST_SHADERS=\"" .. path.join(os.scriptdir(), "tests/shaders"):gsub("\\", "/") .. "\"")

-- Frame costs of scene objects on the GPU (BmRunner, no runtime): xmake run Graphics.bench [name]
target("Graphics.bench")
    set_kind("binary")
    set_targetdir("$(builddir)/bench")
    add_files("bench/*.cpp")
    add_deps("Graphics.core")
    add_packages("lbm-runner")
