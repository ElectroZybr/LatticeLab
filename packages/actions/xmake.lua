-- Input routing over runtime exports. ActionRouter is ordinary infrastructure code
-- without a branch of its own; the Shell package places one router in its branch.
target("Actions.core")
    set_kind("static")
    set_targetdir("$(builddir)/lib")
    if not is_plat("windows", "mingw") then
        add_cxflags("-fPIC")
    end
    add_files("actions/*.cpp")
    add_includedirs(".", {public = true})
    add_deps("Lattice", {public = true})

target("Actions.tests")
    add_packages("lattice-test")
    set_kind("binary")
    set_targetdir("$(builddir)/tests")
    add_files("tests/*.cpp")
    add_deps("Actions.core")
