-- Ordinary libraries independent of the runtime; always available to packages.
includes("../libs/*/xmake.lua")

local selected = get_config("lab_packages") or ""
for _, dir in ipairs(os.dirs(path.join(os.projectdir(), "packages/*"))) do
    if os.isfile(path.join(dir, "xmake.lua")) and
       (selected == "" or ("," .. selected .. ","):find("," .. path.filename(dir) .. ",", 1, true)) then
        includes(dir)
    end
end
