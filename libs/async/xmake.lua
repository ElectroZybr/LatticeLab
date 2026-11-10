-- Completion of asynchronous work and its lazy progress: plain C++, no runtime.
target("Async")
    set_kind("shared")
    add_rules("utils.symbols.export_all", {export_classes = true})
    add_files("async/*.cpp")
    add_headerfiles("(async/*.hpp)")
    add_includedirs(".", {public = true})
    add_packages("lattice", {links = {}, syslinks = {}, public = true})
