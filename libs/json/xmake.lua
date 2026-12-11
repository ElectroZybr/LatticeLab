-- Header-only conversion between Lattice::Value and nlohmann::json in memory.
target("Json")
    set_kind("headeronly")
    add_includedirs(".", {public = true})
    add_headerfiles("(json/*.hpp)")
    add_packages("nlohmann_json", "glm", {public = true})
    add_packages("lattice", {links = {}, syslinks = {}, public = true})
