-- Forces between particles: pure models and mirrored CPU/WGPU backends over Compute.
--   ForceFields       header-only model: LennardJones, Signature (Pairs)
--   ForceFields.cpu   CPU backend: addPairForces, pairsScalar, registerPairs
--   ForceFields.wgpu  header-only WGPU backend: pairs, kPairsShader, registerPairs (shaders/*.wgsl)
target("ForceFields")
    set_kind("headeronly")
    add_headerfiles("(forcefields/*.hpp)")
    add_includedirs(".", {public = true})
    add_deps("Boundaries", "Compute.core", {public = true})

target("ForceFields.cpu")
    set_kind("static")
    add_files("forcefields-cpu/*.cpp")
    add_headerfiles("(forcefields-cpu/*.hpp)")
    add_deps("ForceFields", "Compute.cpu", {public = true})

target("ForceFields.wgpu")
    set_kind("headeronly")
    add_headerfiles("(forcefields-wgpu/*.hpp)")
    add_defines('FORCEFIELDS_SHADERS="' .. path.join(os.scriptdir(), "shaders"):gsub("\\", "/") .. '"', {public = true})
    add_deps("ForceFields", "Compute.wgpu", {public = true})
    after_build(function (target)
        import("lab.layout")
        layout.place(path.join(target:scriptdir(), "shaders"))
    end)

target("ForceFields.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("ForceFields.cpu", "ForceFields.wgpu", "Boundaries.cpu", "Boundaries.wgpu")

-- xmake run ForceFields.bench [name]
target("ForceFields.bench")
    add_rules("lab.bench")
    add_files("bench/*.cpp")
    add_deps("ForceFields.cpu", "ForceFields.wgpu")
