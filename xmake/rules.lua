rule("lab.defaults")
    on_load(function (target)
        import("core.project.config")
        target:add("defines", 'BUILD_VERSION="' .. target:version() .. '"')
        if config.mode() == "release" and config.get("native") then target:add("cxxflags", "-march=native") end
        if target:is_static() then
            target:set("targetdir", path.join(config.builddir(), "lib"))
            if not target:is_plat("windows", "mingw") then
                target:add("cxflags", "-fPIC")
            end
        elseif target:is_shared() then
            target:set("targetdir", target:scriptdir())
        end
    end)
    after_build(function (target)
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
        local outdir = target:is_shared() and os.projectdir() or target:targetdir()
        for _, filename in ipairs(table.unique(libraries)) do
            os.cp(filename, outdir, {copy_if_different = true})
        end
    end)
rule_end()

rule("lab.test")
    on_load(function (target)
        import("core.project.config")
        target:set("kind", "binary")
        target:set("default", false)
        target:set("group", "tests")
        target:set("targetdir", path.join(config.builddir(), "tests"))
        target:add("packages", "lattice-test")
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
