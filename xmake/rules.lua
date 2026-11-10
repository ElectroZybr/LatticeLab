rule("lab.defaults")
    on_load(function (target)
        import("core.project.config")
        import("lab.layout")
        target:add("defines", 'BUILD_VERSION="' .. target:version() .. '"')
        if config.mode() == "release" and config.get("native") then target:add("cxxflags", "-march=native") end
        if target:is_static() then
            target:set("targetdir", path.join(config.builddir(), "lib"))
            if not target:is_plat("windows", "mingw") then
                target:add("cxflags", "-fPIC")
            end
        elseif target:is_shared() and layout.is_library(target) then
            -- Libraries with shared state: one copy in lib/ of the root (next to the application on Windows).
            target:set("targetdir", layout.libdir())
            target:add("rpathdirs", "@loader_path")
        elseif target:is_shared() then
            target:set("targetdir", path.join(layout.root(), path.relative(target:scriptdir(), os.projectdir())))
            target:add("rpathdirs", "@loader_path/../../lib")
        elseif target:is_binary() and not target:rule("lab.application") then
            target:add("rpathdirs", layout.libdir())
        end
    end)
    after_build(function (target)
        import("lab.layout")
        -- The shaders of a module and the files it names with set_values("lab.files", ...) go next to its binary.
        if target:is_static() or target:is_shared() or target:is_phony() then
            local module = target:scriptdir()
            if os.isdir(path.join(module, "shaders")) then layout.place(path.join(module, "shaders")) end
            for _, name in ipairs(table.wrap(target:values("lab.files"))) do layout.place(path.join(module, name)) end
        end
        -- Shared libraries of packages named with set_values("lab.packages", ...) go to lib/ of the root.
        if target:is_shared() and layout.is_library(target) and not target:is_plat("windows", "mingw") then
            for _, name in ipairs(table.wrap(target:values("lab.packages"))) do
                for _, filename in ipairs(table.wrap(target:pkg(name):libraryfiles())) do
                    if filename:match("%.so[%d%.]*$") or filename:endswith(".dylib") then
                        os.cp(filename, layout.libdir(), {copy_if_different = true})
                    end
                end
            end
        end
        if not target:is_plat("windows") or (not target:is_binary() and not target:is_shared()) then return end
        -- Modules put their DLL dependencies next to the application; standalone tools next to themselves.
        local libraries = {}
        for _, owner in ipairs(table.join({target}, target:orderdeps())) do
            for _, package in ipairs(owner:orderpkgs()) do
                for _, filename in ipairs(table.wrap(package:libraryfiles())) do
                    if filename:endswith(".dll") then table.insert(libraries, filename) end
                end
            end
        end
        local outdir = target:is_shared() and layout.root() or target:targetdir()
        if outdir ~= layout.root() then
            for _, dep in ipairs(target:orderdeps()) do
                if dep:is_shared() and layout.is_library(dep) then table.insert(libraries, dep:targetfile()) end
            end
        end
        for _, filename in ipairs(table.unique(libraries)) do
            os.cp(filename, outdir, {copy_if_different = true})
        end
    end)
rule_end()

-- The application itself: the root of the release with its configuration.
rule("lab.application")
    on_load(function (target)
        import("lab.layout")
        target:set("targetdir", layout.root())
        target:set("rundir", layout.root())
        target:set("rpathdirs", "@loader_path/lib")
    end)
    after_build(function (target)
        import("lab.layout")
        for _, name in ipairs({"config", "assets", "lattice.toml", "LICENSE"}) do layout.place(path.join(os.projectdir(), name)) end
    end)
rule_end()

rule("lab.test")
    on_load(function (target)
        import("core.project.config")
        import("lab.layout")
        target:set("kind", "binary")
        target:set("default", false)
        target:set("group", "tests")
        target:set("targetdir", path.join(config.builddir(), "tests"))
        target:add("packages", "lattice-test")
        -- Tests that load the real packages find them in the application root.
        target:add("defines", 'LAB_ROOT="' .. layout.root():gsub("\\", "/") .. '"')
    end)
rule_end()

rule("lab.bench")
    on_load(function (target)
        import("core.project.config")
        target:set("kind", "binary")
        target:set("default", false)
        target:set("group", "bench")
        target:set("targetdir", path.join(config.builddir(), "bench"))
        target:add("packages", "lbm-runner")
    end)
rule_end()
