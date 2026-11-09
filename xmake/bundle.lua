-- xmake lua xmake/bundle.lua v<project-version> [output-directory]
-- With no output directory, validate the requested release version only.
import("core.project.config")
import("core.project.project")
import("lib.detect.find_tool")
import("utils.binary.deplibs", {alias = "dependencies"})
import("utils.binary.rpath")
import("utils.archive.archive")

local function shared(filename)
    return filename:endswith(".dll") or filename:endswith(".dylib") or filename:match("%.so[%d%.]*$")
end

function main(version, output)
    config.load()
    project.load_targets()
    local application = assert(project.target("LatticeLab"))
    assert(version == "v" .. application:version(), "release tag must match v" .. application:version())
    if not output then return end
    assert(not config.get("native"), "configure with --native=n before packaging")

    local patchelf
    if application:is_plat("linux") then
        patchelf = find_tool("patchelf")
        if not patchelf then
            import("core.base.option")
            import("private.action.require.impl.install_packages")
            option.save()
            option.set("yes", true)
            local packages = install_packages("patchelf")
            option.restore()
            for _, package in ipairs(packages) do package:envs_enter() end
            patchelf = assert(find_tool("patchelf", {force = true}), "cannot locate installed patchelf")
        end
    end

    local suffix = ({linux = "linux-x64", windows = "win64", macosx = "macos-x64"})[config.plat()]
    assert(suffix and (config.arch() == "x86_64" or config.arch() == "x64"), "unsupported release platform/architecture")
    local name = "LatticeLab-" .. version .. "-" .. suffix
    local outputdir = path.absolute(output)
    local root = path.join(outputdir, name)
    -- Only replace the generated directory for this release, never the caller's output directory.
    os.tryrm(root)
    os.mkdir(root)
    local binaries, libraries, copied = {}, {}, {}
    local libdir = application:is_plat("windows") and root or path.join(root, "lib")

    local function copy_binary(source, destination)
        os.mkdir(path.directory(destination))
        local previous = copied[destination]
        if previous then
            assert(hash.sha256(previous) == hash.sha256(source), "conflicting libraries: " .. destination)
            return
        end
        os.cp(source, destination, {writeable = true})
        copied[destination] = source
        table.insert(binaries, destination)
    end

    copy_binary(application:targetfile(), path.join(root, application:filename()))
    for _, target in ipairs(project.ordertargets()) do
        if target:is_shared() then
            local directory = path.relative(target:scriptdir(), os.projectdir())
            assert(directory:startswith("packages" .. path.sep()), "shared target outside packages: " .. target:name())
            copy_binary(target:targetfile(), path.join(root, directory, target:filename()))
        end
        if target:is_shared() or target:name() == "LatticeLab" then
            for _, owner in ipairs(table.join({target}, target:orderdeps())) do
                for _, package in ipairs(owner:orderpkgs()) do
                    for _, filename in ipairs(table.wrap(package:libraryfiles())) do
                        if shared(filename) then libraries[filename] = true end
                    end
                end
            end
        end
    end
    if application:is_plat("windows") then
        local compiler = assert(application:toolchain("clang-cl"), "Windows releases require clang-cl")
        local redist = assert((compiler:config("vcvars") or {}).VCToolsRedistDir, "Visual C++ redist directory not found")
        local runtime = os.files(path.join(redist, "x64", "Microsoft.VC*.CRT", "*.dll"))
        assert(#runtime > 0, "Visual C++ runtime DLLs not found")
        for _, filename in ipairs(runtime) do libraries[filename] = true end
    end
    local hints = table.keys(libraries)
    local fingerprints = {}
    local function fingerprint(filename)
        if not fingerprints[filename] then fingerprints[filename] = hash.sha256(filename) end
        return fingerprints[filename]
    end
    -- Resolve real sonames too: package metadata may list libfoo.so while the binary needs libfoo.so.1.
    for source in pairs(table.clone(copied)) do
        local original = copied[source]
        for _, dependency in ipairs(dependencies(original, {recursive = true, resolve_path = true, resolve_hint_paths = hints}) or {}) do
            local basename = path.filename(dependency)
            local packaged = libraries[dependency]
            for _, hint in ipairs(hints) do
                if basename:lower() == path.filename(hint):lower() or
                   (os.isfile(dependency) and path.directory(dependency) == path.directory(hint) and
                    fingerprint(dependency) == fingerprint(hint)) then
                    packaged = true
                    if not os.isfile(dependency) then dependency = hint end
                end
            end
            if packaged or basename:match("^libstdc%+%+%.so") or basename:match("^libgcc_s%.so") then
                assert(os.isfile(dependency), "unresolved dependency: " .. dependency)
                libraries[dependency] = true
            end
        end
    end
    for source in pairs(libraries) do copy_binary(source, path.join(libdir, path.filename(source))) end

    for _, directory in ipairs({"assets", "config"}) do os.cp(directory, path.join(root, directory)) end
    for _, directory in ipairs(os.dirs("libs/*/shaders")) do os.cp(directory, path.join(root, directory)) end
    for _, directory in ipairs(os.dirs("packages/*/shaders")) do os.cp(directory, path.join(root, directory)) end
    if project.target("Wgui") then
        local web = "packages/wgui/web/dist"
        assert(os.isfile(path.join(web, "index.html")), "build Wgui web assets: xmake build -y Wgui.web")
        os.cp(web, path.join(root, web))
        os.cp("packages/wgui/electron", path.join(root, "packages/wgui/electron"))
        os.cp("packages/wgui/wgui/platform/kwin-placement.js", path.join(root, "packages/wgui/wgui/platform/kwin-placement.js"))
        os.cp("packages/wgui/THIRD_PARTY_NOTICES.txt", path.join(root, "packages/wgui/THIRD_PARTY_NOTICES.txt"))
        os.cp("packages/wgui/lattice.toml", path.join(root, "packages/wgui/lattice.toml"))
        os.cp("packages/wgui/composition.toml", path.join(root, "packages/wgui/composition.toml"))
    end
    os.cp("lattice.toml", path.join(root, "lattice.toml"))
    os.cp("LICENSE", path.join(root, "LICENSE"))
    io.writefile(path.join(root, "README.txt"), "Run LatticeLab from this directory. User settings are stored in user/.\n")

    if application:is_plat("linux") then
        for _, binary in ipairs(binaries) do
            local relative = path.relative(libdir, path.directory(binary)):gsub("\\", "/")
            local origin = relative == "." and "$ORIGIN" or "$ORIGIN/" .. relative
            for _, dependency in ipairs(os.iorunv(patchelf.program, {"--print-needed", binary}):split("\n", {trim = true})) do
                if path.is_absolute(dependency) then
                    local filename = path.filename(dependency)
                    assert(os.isfile(path.join(libdir, filename)), "unbundled absolute dependency: " .. dependency)
                    os.vrunv(patchelf.program, {"--replace-needed", dependency, filename, binary})
                end
            end
            os.vrunv(patchelf.program, {"--set-rpath", origin, binary})
        end
    elseif application:is_plat("macosx") then
        for _, binary in ipairs(binaries) do
            for _, dependency in ipairs(dependencies(binary) or {}) do
                local filename = path.filename(dependency)
                if os.isfile(path.join(libdir, filename)) then
                    os.vrunv("install_name_tool", {"-change", dependency, "@rpath/" .. filename, binary})
                else
                    assert(dependency:startswith("/usr/lib/") or dependency:startswith("/System/Library/"),
                           "unbundled dependency: " .. dependency)
                end
            end
            if path.directory(binary) == libdir then
                os.vrunv("install_name_tool", {"-id", "@rpath/" .. path.filename(binary), binary})
            end
            rpath.clean(binary)
            local relative = path.relative(libdir, path.directory(binary)):gsub("\\", "/")
            local origin = relative == "." and "@loader_path" or "@loader_path/" .. relative
            os.vrunv("install_name_tool", {"-add_rpath", origin, binary})
            for _, directory in ipairs(rpath.list(binary) or {}) do
                assert(directory:startswith("@loader_path"), "nonportable rpath: " .. directory)
            end
            os.vrunv("codesign", {"--force", "--sign", "-", binary})
        end
    end
    local extension = application:is_plat("windows") and ".zip" or ".tar.gz"
    local archivefile = path.join(outputdir, name .. extension)
    os.tryrm(archivefile)
    archive(archivefile, name, {curdir = outputdir})
    print("Release archive: " .. archivefile)
end
