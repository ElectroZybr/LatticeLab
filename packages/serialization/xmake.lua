-- Runtime configuration serializer; the StdIo package places it in its branch.
target("Serialization.core")
    set_kind("static")
    set_targetdir("$(builddir)/lib")
    if not is_plat("windows", "mingw") then
        add_cxflags("-fPIC")
    end
    add_files("serialization/*.cpp")
    add_includedirs(".", {public = true})
    add_deps("Lattice", "StdIo.core", {public = true})
    -- StdData::Color: a cell type the configuration writes as "#RRGGBB".
    add_deps("StdData")

target("Serialization.tests")
    add_packages("lattice-test")
    set_kind("binary")
    set_targetdir("$(builddir)/tests")
    add_files("tests/*.cpp")
    add_deps("Lattice", "Serialization.core", "StdData")
    add_deps("StdIo", {inherit = false})
    set_rundir(path.absolute("../..", os.scriptdir()))
