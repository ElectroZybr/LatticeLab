-- xmake lua xmake/smoke.lua <archive-directory>
import("utils.archive.extract")

local function check(archivefile)
    local temporary = os.tmpfile() .. "-release"
    local environment = os.getenvs()
    try {
        function ()
            os.mkdir(temporary)
            extract(archivefile, temporary)
            local roots = os.dirs(path.join(temporary, "*"))
            assert(#roots == 1 and #os.files(path.join(temporary, "*")) == 0,
                   "archive must contain one application directory")
            local root = roots[1]
            local executable = path.join(root, is_host("windows") and "LatticeLab.exe" or "LatticeLab")
            for _, filename in ipairs({executable, path.join(root, "lattice.toml"), path.join(root, "LICENSE")}) do
                assert(os.isfile(filename), "missing release file: " .. filename)
            end
            for _, directory in ipairs({"config", "assets", "libs/boundaries/shaders", "packages/graphics/shaders"}) do
                assert(os.isdir(path.join(root, directory)), "missing release directory: " .. directory)
            end
            local modules = {}
            for _, filename in ipairs(os.files(path.join(root, "packages/*/*"))) do
                local extension = path.extension(filename)
                if extension == ".dll" or extension == ".so" or extension == ".dylib" then
                    table.insert(modules, (path.basename(filename):gsub("^lib", "")))
                end
            end
            assert(#modules > 0, "release contains no runtime packages")
            local config = path.join(root, "smoke.toml")
            local commands = path.join(temporary, "commands.txt")
            io.writefile(config, '[Startup]\nStdIo = "on"\nCLI = "on"\n')
            io.writefile(commands, "tree\nquit\n")
            for _, name in ipairs({"LD_LIBRARY_PATH", "DYLD_LIBRARY_PATH", "DYLD_FALLBACK_LIBRARY_PATH"}) do
                os.setenv(name, nil)
            end
            if is_host("windows") then
                local windows = assert(os.getenv("SystemRoot"))
                os.setenv("PATH", path.joinenv({path.join(windows, "System32"), windows}))
            end
            local stdout, stderr = os.iorunv(executable, {"-v", "-c", config}, {
                stdin = commands, curdir = root, timeout = 60000
            })
            local output = (stdout or "") .. (stderr or "")
            for _, name in ipairs(modules) do
                assert(output:find("Found package: " .. name .. " v", 1, true),
                       "runtime did not discover package " .. name .. ":\n" .. output)
            end
            print(path.filename(archivefile) .. ": isolated startup passed, " .. #modules .. " packages discovered")
        end,
        finally {
            function (ok, error)
                os.setenvs(environment)
                os.tryrm(temporary)
                if not ok then raise(error) end
            end
        }
    }
end

function main(directory)
    assert(directory, "usage: xmake lua xmake/smoke.lua <archive-directory>")
    local archives = table.join(os.files(path.join(directory, "*.zip")), os.files(path.join(directory, "*.tar.gz")))
    assert(#archives > 0, "no release archives in " .. directory .. "; complete packaging before checking startup")
    table.sort(archives)
    for _, archivefile in ipairs(archives) do check(path.absolute(archivefile)) end
end
