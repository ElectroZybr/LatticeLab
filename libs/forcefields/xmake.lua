-- Forces between particles: the model and its executors side by side, as in boundaries.
--   ForceFields      model: potentials as plain values, the force and energy of a pair
--   ForceFields.cpu  executors on the CPU over position and force columns
-- Plain C++: no Lattice runtime, no domain (atoms) and no rendering.
target("ForceFields")
    set_kind("headeronly")
    add_headerfiles("(forcefields/*.hpp)")
    add_includedirs(".", {public = true})
    add_packages("glm", {public = true})

target("ForceFields.cpu")
    set_kind("static")
    add_files("forcefieldscpu/*.cpp")
    add_headerfiles("(forcefieldscpu/*.hpp)")
    -- Boundaries::Space: separations take the minimum image along periodic axes.
    -- ParticleDynamics: the stages act on particle columns and declare them.
    add_deps("ForceFields", "Boundaries", "ParticleDynamics", "Parallel.cpu", "Tasks", {public = true})

-- Силы на GPU над полями частей: шейдеры — файлы в shaders/.
target("ForceFields.wgpu")
    set_kind("static")
    add_files("forcefieldswgpu/*.cpp")
    add_headerfiles("(forcefieldswgpu/*.hpp)")
    add_defines("FORCEFIELDS_SHADERS=\"" .. path.join(os.scriptdir(), "shaders"):gsub("\\", "/") .. "\"")
    add_deps("ForceFields.cpu", "Parallel.wgpu", {public = true})

target("ForceFields.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("ForceFields.cpu", "ForceFields.wgpu")

-- xmake run ForceFields.bench [name]
target("ForceFields.bench")
    add_rules("lab.bench")
    add_files("bench/*.cpp")
    add_deps("ForceFields.cpu", "Tasks")
