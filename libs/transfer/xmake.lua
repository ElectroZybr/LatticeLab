-- Versioned data and CPU storage; header-only Lattice errors, no runtime linkage.
option("transfer_gpu")
    set_default(false)
    set_showmenu(true)
    set_description("Enable WGPU coverage and benchmarks in Transfer.tests/Transfer.bench")
option_end()

target("Transfer")
    set_kind("shared")
    add_rules("utils.symbols.export_all", {export_classes = true, export_filter = function (symbol)
        return symbol:startswith("?") and not symbol:startswith("??_G") and not symbol:startswith("??_E")
    end})
    add_files("transfer/*.cpp")
    add_headerfiles("(transfer/*.hpp)")
    add_includedirs(".", {public = true})
    add_packages("lattice", {links = {}, syslinks = {}, public = true})
    add_deps("Async", {public = true})

target("Transfer.cpu")
    set_kind("shared")
    add_rules("utils.symbols.export_all", {export_classes = true, export_filter = function (symbol)
        return symbol:startswith("?") and not symbol:startswith("??_G") and not symbol:startswith("??_E")
    end})
    add_files("transfer-cpu/*.cpp")
    add_headerfiles("(transfer-cpu/*.hpp)")
    add_deps("Transfer", {public = true})

target("Transfer.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Transfer.cpu", "Transfer.tasks", "Transfer.fabric")
    if has_config("transfer_gpu") then
        add_deps("Transfer.wgpu")
        add_defines("TRANSFER_GPU")
    end

target("Transfer.bench")
    add_rules("lab.bench")
    add_files("bench/*.cpp")
    add_deps("Transfer.cpu")
    if has_config("transfer_gpu") then
        add_deps("Transfer.wgpu")
        add_defines("TRANSFER_GPU")
    end

target("Transfer.tasks")
    set_kind("headeronly")
    add_headerfiles("(transfer/adapters/Tasks.hpp)")
    add_includedirs(".", {public = true})
    add_deps("Transfer", "Tasks", {public = true})

-- A dataset between nodes over Fabric: pulled by the consumer into CPU memory.
target("Transfer.fabric")
    set_kind("static")
    add_files("transfer/adapters/Fabric.cpp")
    add_headerfiles("(transfer/adapters/Fabric.hpp)")
    add_deps("Transfer.cpu", "Fabric", {public = true})

target("Transfer.wgpu")
    set_kind("shared")
    add_rules("utils.symbols.export_all", {export_classes = true, export_filter = function (symbol)
        return symbol:startswith("?") and not symbol:startswith("??_G") and not symbol:startswith("??_E")
    end})
    add_files("transfer-wgpu/*.cpp")
    add_headerfiles("(transfer-wgpu/*.hpp)")
    add_deps("Transfer.cpu", "Wgpu", {public = true})
