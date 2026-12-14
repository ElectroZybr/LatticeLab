-- Lattice builds with clang-cl only (TypeName.hpp); packages do not inherit the project toolchain.
if is_plat("windows") then
    add_requireconfs("**", {configs = {toolchains = "clang-cl"}})
    -- xmake-repo's python 3.14.3 win64 archive lacks python.exe at root.
    add_requireconfs("python", "**.python", {version = "3.12.10", override = true})
end

-- The core: a release or a commit of its main (`xmake lattice-update`, docs/ru/Versioning.md); a
-- working copy with --lattice_source=../Lattice.
local lattice_version = "95895ecc9b7af5f77e0b78e3c384091cb1685f8f"
local lattice_packages = {
    "lattice", "lattice-tools", "lattice-messages", "lattice-logger", "lattice-sysinfo", "lattice-test", "lbm-runner"
}
local lattice_source = get_config("lattice_source")
if lattice_source and lattice_source ~= "" then
    add_repositories("lattice-local " .. path.absolute(lattice_source, os.projectdir()))
else
    add_repositories("lattice https://github.com/ElectroZybr/Lattice.git main")
    -- Every core package at one version, dependencies of other packages included.
    for _, name in ipairs(lattice_packages) do
        add_requireconfs(name, "**." .. name, {version = lattice_version, override = true})
    end
end
add_requires("lattice", {configs = {shared = true}})
add_requires("lattice-logger", "lattice-sysinfo", "lbm-runner", "lattice-test")
add_requires("glm 1.0.1", "toml++ 3.4.0", "yaml-cpp >=0.8.0", "nlohmann_json v3.12.0", "indicators 2.3")

-- WebGPU: Dawn from its prebuilt releases (recipe in xmake/repo), one shared copy in the process.
add_repositories("lab " .. path.join(os.projectdir(), "xmake/repo"))
add_requires("dawn")
add_requires("cppzmq", "tbb", "asio 1.36.0")
-- A system ZeroMQ may lack CurveZMQ support.
add_requireconfs("cppzmq.zeromq", {override = true, system = false, configs = {curve = true}})
-- Static libsodium enables -fPIE when --enable-shared=no, breaking .so linkage on Linux x86_64.
if is_plat("linux") then
    add_requireconfs("cppzmq.zeromq.libsodium", {override = true, configs = {cxflags = "-fPIC"}})
end

-- Runtime dependency shared by the composed packages.
target("Lattice")
    set_kind("phony")
    add_packages("lattice", {public = true})
    on_load(function (target)
        local lattice = target:pkg("lattice")
        if lattice and not target:is_plat("windows") then
            target:add("rpathdirs", path.join(lattice:installdir(), "lib"), {public = true})
        end
    end)
target_end()
