-- Plain particle contracts: fields of particles in parts, publication for readers.
target("ParticleDynamics")
    set_kind("headeronly")
    add_headerfiles("(particledynamics/*.hpp)")
    add_includedirs(".", {public = true})
    -- Parallel::StageAPI under the publisher: it declares the fields it reads.
    add_deps("Data", "Tasks", "Transfer.cpu", "Parallel", {public = true})
    add_packages("glm", {public = true})
    -- Header-only Lattice headers; no runtime.
    add_packages("lattice", {links = {}, syslinks = {}, public = true})
