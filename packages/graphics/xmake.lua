-- Rendering building blocks over WGPU: Render, viewports, scene objects, cameras,
-- controllers. Ordinary classes; compose.cpp builds the scene and the frame of a window.
add_requires("lab@opencascade >=7.9.1", {alias = "opencascade", configs = {shared = true}})
target("Graphics.core")
    set_kind("static")
    -- WGSL sources are files in shaders/, read when an object is created.
    add_files("graphics/**.cpp")
    add_defines("GRAPHICS_SHADERS=\"" .. path.join(os.scriptdir(), "shaders"):gsub("\\", "/") .. "\"")
    add_includedirs(".", {public = true})
    add_packages("glm", {public = true})
    add_packages("opencascade")
    -- Boundaries.wgpu: the geometry machine, for the surface of published boundaries.
    add_deps("Wgpu", "Shell.core", "Boundaries.wgpu", {public = true})
    add_deps("Transfer.wgpu", {public = true})
    add_deps("Boundaries.cpu")

-- Composition: the scene (a branch from [Startup]) and the frame of a window (Shell nests it).
target("Graphics")
    set_kind("shared")
    add_files("compose.cpp")
    -- ParticleDynamics: the contract of published particles, not a simulation.
    add_deps("Lattice", "Graphics.core", "ParticleDynamics", "Machine.wgpu")
    set_values("lab.files", "config")

target("Graphics.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Graphics.core", "Boundaries.cpu", "Transfer.tasks")
    add_defines("TEST_SHADERS=\"" .. path.join(os.scriptdir(), "tests/shaders"):gsub("\\", "/") .. "\"")

-- Frame costs of scene objects on the GPU (BmRunner, no runtime): xmake run Graphics.bench [name]
target("Graphics.bench")
    add_rules("lab.bench")
    add_files("bench/*.cpp")
    add_deps("Graphics.core")
