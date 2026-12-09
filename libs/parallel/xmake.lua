target("Parallel")
    set_kind("static")
    add_files("parallel/*.cpp")
    add_headerfiles("(parallel/*.hpp)")
    add_includedirs(".", {public = true})
    add_deps("Transfer", {public = true})
    add_packages("lattice", {links = {}, syslinks = {}, public = true})

target("Parallel.cpu")
    set_kind("static")
    add_files("parallelcpu/*.cpp")
    add_headerfiles("(parallelcpu/*.hpp)")
    -- Ядра над полями частей и исполнитель программы шага: виды полей — из Data.
    add_deps("Parallel", "Tasks", "Data", {public = true})

-- Ядра над полями частей на GPU и гибридный исполнитель (CPU + WGPU).
target("Parallel.wgpu")
    set_kind("static")
    add_files("parallelwgpu/*.cpp")
    add_headerfiles("(parallelwgpu/*.hpp)")
    add_deps("Parallel.cpu", "Data.wgpu", {public = true})

target("Parallel.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Parallel.wgpu", "Data", "Geometry", "Transfer.wgpu", "Wgpu")

target("Parallel.bench")
    add_rules("lab.bench")
    add_files("bench/*.cpp")
    add_deps("Parallel.cpu", "Data")
