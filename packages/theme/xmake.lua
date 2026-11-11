-- The look of the application: the palette shared by the console and graphical interfaces, as params.
target("Theme")
    set_kind("shared")
    add_files("compose.cpp")
    add_deps("Lattice")
