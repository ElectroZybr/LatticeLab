-- Completion of asynchronous work and its lazy progress: plain C++, no runtime.
target("Async")
    set_kind("static")
    set_targetdir("$(builddir)/lib")
    add_files("async/*.cpp")
    add_headerfiles("(async/*.hpp)")
    add_includedirs(".", {public = true})
    add_packages("lattice", {links = {}, syslinks = {}, public = true})
    if not is_plat("windows", "mingw") then add_cxflags("-fPIC") end
