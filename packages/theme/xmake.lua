includes("../stdio")

-- The look of the application: the palette shared by the console and graphical interfaces, and the stylesheets of
-- Wgui — the theme's and the user's snippets — as params. Their defaults are files of config/: Serialization applies
-- them, variants in the project's config/ are chosen on the nodes.
target("Theme")
    set_kind("shared")
    add_files("compose.cpp", "theme/*.cpp")
    if is_plat("windows", "mingw") then
        add_syslinks("gdi32")
    elseif is_plat("macosx") then
        add_frameworks("CoreText", "CoreFoundation")
    end
    add_includedirs(".")
    add_deps("Lattice", "StdIo.api")
    set_values("lab.files", "config")

target("Theme.tests")
    add_rules("lab.test")
    add_files("tests/*.cpp", "theme/Fonts.cpp", "theme/Stylesheets.cpp")
    if is_plat("windows", "mingw") then
        add_syslinks("gdi32")
    elseif is_plat("macosx") then
        add_frameworks("CoreText", "CoreFoundation")
    end
    add_includedirs(".")
    add_deps("Lattice")
