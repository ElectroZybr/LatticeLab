-- Simulation boundaries: the model and its executors side by side.
--   Boundaries      model: space, geometry program and builder, materials and laws, layout
--   Boundaries.cpu  executors on the CPU over columns of rows and fields of parts
--   Boundaries.wgpu executors on the GPU over fields of parts
-- Plain C++: no Lattice runtime, no domain (atoms) and no rendering.
target("Boundaries")
    set_kind("static")
    add_files("boundaries/*.cpp")
    add_headerfiles("(boundaries/*.hpp)")
    add_includedirs(".", {public = true})
    add_packages("glm", {public = true})
    -- Header-only Lattice::Exception; no runtime linkage.
    add_packages("lattice", {links = {}, syslinks = {}, public = true})
    -- Transfer::Source under BoundarySourceAPI: boundaries as published data.
    add_deps("Transfer", {public = true})

target("Boundaries.cpu")
    set_kind("static")
    add_files("boundariescpu/*.cpp")
    add_headerfiles("(boundariescpu/*.hpp)")
    -- ParticleDynamics: stages that act on particle columns and declare them.
    add_deps("Boundaries", "Data", "ParticleDynamics", "Parallel.cpu", "Tasks", {public = true})

-- Executors on the GPU over fields of parts: the same program, materials and laws in WGSL.
target("Boundaries.wgpu")
    set_kind("static")
    -- WGSL sources are files in shaders/, read when an executor is created.
    add_files("boundarieswgpu/*.cpp")
    add_defines("BOUNDARIES_SHADERS=\"" .. path.join(os.scriptdir(), "shaders"):gsub("\\", "/") .. "\"")
    add_headerfiles("(boundarieswgpu/*.hpp)")
    -- Стадии над полями частей: модели и закон стенок — из Boundaries.cpu.
    add_deps("Boundaries", "Boundaries.cpu", "Parallel.wgpu", "Wgpu", {public = true})

-- The model, every backend and their equivalence on the same data (GPU skipped without an adapter).
target("Boundaries.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Boundaries.cpu", "Boundaries.wgpu", "Tasks")
    -- Shaders only the tests use: distances of points by the geometry machine.
    add_defines("BOUNDARIES_TESTS_SHADERS=\"" .. path.join(os.scriptdir(), "tests/shaders"):gsub("\\", "/") .. "\"")

-- Benchmarks of the hot paths (BmRunner, no runtime): xmake run Boundaries.bench [name]
target("Boundaries.bench")
    add_rules("lab.bench")
    add_files("bench/*.cpp")
    add_deps("Boundaries.cpu", "Boundaries.wgpu", "Tasks")
