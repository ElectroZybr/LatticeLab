-- `xmake lattice-update`: the version of the core in xmake/dependencies.lua — the latest commit of
-- its main on GitHub, or a release. The hash is written by this task, never by hand.
task("lattice-update")
    set_category("plugin")
    on_run(function ()
        import("core.base.option")
        import("lib.detect.find_tool")
        local version = option.get("release")
        if not version then
            local git = assert(find_tool("git"), "git is needed to read the core's main")
            local heads = os.iorunv(git.program, {"ls-remote", "https://github.com/ElectroZybr/Lattice.git", "refs/heads/main"})
            version = assert(heads:match("^(%x+)"), "the core's main is not readable")
        end
        local file = path.join(os.projectdir(), "xmake", "dependencies.lua")
        local text, count = io.readfile(file):gsub('local lattice_version = "[^"]*"', 'local lattice_version = "' .. version .. '"')
        assert(count == 1, "no `local lattice_version = \"…\"` in " .. file)
        io.writefile(file, text)
        -- The recipes come from the core's main as well: a new version may need new ones.
        os.execv(os.programfile(), {"repo", "-u", "-y"})
        cprint("${bright green}core: %s", version)
    end)
    set_menu {
        usage = "xmake lattice-update [options]",
        description = "Pin the core to the latest commit of its main, or to a release.",
        options = {{nil, "release", "kv", nil, "A release of the core instead of main, e.g. 1.1.0."}}
    }
task_end()
