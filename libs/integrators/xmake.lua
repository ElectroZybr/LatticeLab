-- Plain integrators: the scheme of a step around the rest of it (a Lattice::PipelineAPI).
target("Integrators")
    set_kind("static")
    add_files("integrators/*.cpp")
    add_headerfiles("(integrators/*.hpp)")
    add_includedirs(".", {public = true})
    -- Parallel.cpu: половины схем — ядра над полями частей.
    add_deps("ParticleDynamics", "Parallel.cpu", {public = true})
    -- Header-only Lattice::PipelineAPI; no runtime linkage.
    add_packages("lattice", {links = {}, syslinks = {}, public = true})

-- Половины схем на GPU: шейдеры — файлы в shaders/, читаются при создании ядра.
target("Integrators.wgpu")
    set_kind("static")
    add_files("integratorswgpu/*.cpp")
    add_headerfiles("(integratorswgpu/*.hpp)")
    add_defines("INTEGRATORS_SHADERS=\"" .. path.join(os.scriptdir(), "shaders"):gsub("\\", "/") .. "\"")
    add_deps("Integrators", "Parallel.wgpu", {public = true})

target("Integrators.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Integrators", "Integrators.wgpu")

target("Integrators.bench")
    add_rules("lab.bench")
    add_files("bench/*.cpp")
    add_deps("Integrators")
