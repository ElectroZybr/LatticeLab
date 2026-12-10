-- Global placement scheduler across all SchedulableAPI programs in the runtime.
target("Scheduler.core")
    set_kind("static")
    add_files("scheduler/*.cpp")
    add_includedirs(".", {public = true})
    add_deps("Parallel", "Topology", "Lattice", {public = true})

target("Scheduler")
    set_kind("shared")
    add_files("compose.cpp")
    add_deps("Scheduler.core")

target("Scheduler.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp")
    add_deps("Scheduler.core")
    add_deps("Scheduler", {inherit = false})
