-- Command queue of a thread that owns state (a simulation) and a pool that runs the
-- partitions of a CPU kernel (an arena of oneTBB): plain C++, no runtime.
target("Tasks")
    set_kind("shared")
    add_rules("utils.symbols.export_all", {export_classes = true, export_filter = function (symbol)
        return symbol:startswith("?") and not symbol:startswith("??_G") and not symbol:startswith("??_E")
    end})
    add_files("tasks/*.cpp")
    add_headerfiles("(tasks/*.hpp)")
    add_includedirs(".", {public = true})
    add_deps("Async", {public = true})
    -- Public: the headers of Tasks instantiate oneTBB templates in their consumers.
    add_packages("tbb", {public = true})
    if is_plat("linux") then
        add_syslinks("pthread", {public = true})
    end

target("Tasks.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Tasks")
