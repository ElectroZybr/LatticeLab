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

target("Integrators.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Integrators")

target("Integrators.bench")
    add_rules("lab.bench")
    add_files("bench/*.cpp")
    add_deps("Integrators")
