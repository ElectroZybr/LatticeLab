-- The application root: build/<mode>/<plat>/LatticeLab, laid out as the release. Packages go to
-- packages/<dir>, resources of modules to the same paths as in the sources; a release copies the root.
import("core.project.config")

function root()
    return path.join(path.absolute(config.builddir(), os.projectdir()), config.mode(), config.plat(), "LatticeLab")
end

-- Shared libraries of libs/: lib/ of the root; on Windows next to the application, where DLLs are found.
function libdir()
    return (config.plat() == "windows" or config.plat() == "mingw") and root() or path.join(root(), "lib")
end

function is_library(target)
    return path.relative(target:scriptdir(), os.projectdir()):startswith("libs")
end

-- A file or folder of the sources in the root: a link where the system allows it, so edits show without a build.
function place(source)
    local destination = path.join(root(), path.relative(source, os.projectdir()))
    if os.islink(destination) or os.exists(destination) then
        if is_host("windows") then os.rm(destination) else return end
    end
    os.mkdir(path.directory(destination))
    if is_host("windows") then os.cp(source, destination) else os.ln(source, destination) end
end

-- A copy of the root with every link replaced by what it points to: a release has no links to the sources.
function copy_resolved(source, destination, skip)
    if not os.isdir(source) then
        os.cp(source, destination)
        return
    end
    os.mkdir(destination)
    for _, entry in ipairs(os.filedirs(path.join(source, "*"))) do
        local name = path.filename(entry)
        if not (skip and skip[name]) then copy_resolved(entry, path.join(destination, name)) end
    end
end
