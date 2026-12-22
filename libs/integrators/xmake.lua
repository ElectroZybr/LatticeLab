-- Plain integrators over Compute: pure models and mirrored CPU/WGPU backends.
--   Integrators       header-only model: StepParams, VerletPredict/Correct, KdkKickDrift/Kick
--   Integrators.cpu   CPU kernels (scalar, avx2), registerVerlet / registerKdk
--   Integrators.wgpu  WGPU kernels, ShaderSpecs (shaders/*.wgsl), registerVerlet / registerKdk
target("Integrators")
    set_kind("headeronly")
    add_headerfiles("(integrators/*.hpp)")
    add_includedirs(".", {public = true})
    add_deps("ParticleDynamics", "Compute", {public = true})

target("Integrators.cpu")
    set_kind("static")
    add_files("integrators-cpu/*.cpp")
    add_headerfiles("(integrators-cpu/*.hpp)")
    add_deps("Integrators", "Compute.cpu", {public = true})

target("Integrators.wgpu")
    set_kind("static")
    add_files("integrators-wgpu/*.cpp")
    add_headerfiles("(integrators-wgpu/*.hpp)")
    add_defines('INTEGRATORS_SHADERS="' .. path.join(os.scriptdir(), "shaders"):gsub("\\", "/") .. '"')
    add_deps("Integrators", "Compute.wgpu", {public = true})
    after_build(function (target)
        import("lab.layout")
        layout.place(path.join(target:scriptdir(), "shaders"))
    end)

target("Integrators.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Integrators.cpu", "Integrators.wgpu")

target("Integrators.bench")
    add_rules("lab.bench")
    add_files("bench/*.cpp")
    add_deps("Integrators.cpu", "Integrators.wgpu")
