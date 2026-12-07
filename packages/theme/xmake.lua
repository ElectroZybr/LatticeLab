includes("../stdio")

-- The look of the application: the palette shared by the console and graphical interfaces, and the stylesheets of
-- Wgui — the theme's and the user's snippets — as params. Their defaults are files of config/: Serialization applies
-- them, variants in the project's config/ are chosen on the nodes.
target("Theme")
    set_kind("shared")
    add_files("compose.cpp", "theme/*.cpp")
    add_includedirs(".")
    add_deps("Lattice", "StdIo.api")
    set_values("lab.files", "config")
