target("Graphics-wgui")
    set_kind("shared")
    add_files("compose.cpp", "graphics-wgui/*.cpp", "graphics-wgui/platform/*.cpp")
    if is_plat("linux") then add_syslinks("gbm") end
    add_includedirs(".")
    add_rules("wgui.panels")
    add_deps("Lattice", "Wgui.api", "Wgui.web", "Graphics.core")
