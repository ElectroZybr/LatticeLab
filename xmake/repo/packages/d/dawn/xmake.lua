-- Dawn, the WebGPU implementation of Chromium, from the prebuilt releases of github.com/google/dawn. The release
-- is a static library; the package links it into one shared library that exports only the WebGPU API, so the
-- process holds one copy of Dawn (libs/wgpu, Graphics and frame sources share its device).
package("dawn")
    set_homepage("https://dawn.googlesource.com/dawn")
    set_description("Dawn: the WebGPU implementation of Chromium, prebuilt releases")
    set_license("BSD-3-Clause")

    -- A release names the Dawn commit it was built from.
    local commits = {["20261109.214834"] = "7435fd87c506828e9b119c0052bfa19a8ba589c5"}
    if is_plat("linux") then
        add_urls("https://github.com/google/dawn/releases/download/v$(version).tar.gz", {version = function (version)
            local commit = commits[tostring(version)]
            return tostring(version) .. "/Dawn-" .. commit .. "-ubuntu-latest-Release"
        end})
        add_versions("20261109.214834", "2125482707ba81132ecd356b78418f72d02b55007abc51d4335a91b8b4cae266")
        add_syslinks("dl", "pthread")
    elseif is_plat("macosx") then
        local target = is_arch("arm64") and "macos-latest-Release" or "macos-15-intel-Release"
        add_urls("https://github.com/google/dawn/releases/download/v$(version).tar.gz", {version = function (version)
            local commit = commits[tostring(version)]
            return tostring(version) .. "/Dawn-" .. commit .. "-" .. target
        end})
        if is_arch("arm64") then
            add_versions("20261109.214834", "7c6713eb4cb55b24e18b45d78be2b5c681b616f7b8e800046f7b1991a41aec72")
        else
            add_versions("20261109.214834", "4e77fa395075364e22a4e260297acb6727e0729d1194c513260e93c65b387d20")
        end
    elseif is_plat("windows") then
        add_urls("https://github.com/google/dawn/releases/download/v$(version).tar.gz", {version = function (version)
            local commit = commits[tostring(version)]
            return tostring(version) .. "/Dawn-" .. commit .. "-windows-latest-Release"
        end})
        add_versions("20261109.214834", "7570acce74fef379c477a634e8ff86f882ec9bb8f51218a9a1e0930393cb6196")
        add_defines("WGPU_SHARED_LIBRARY")
    end

    on_install("linux", function (package)
        os.cp("include/*", package:installdir("include"))
        local lib = package:installdir("lib")
        -- Only the WebGPU entry points leave the library: absl, Tint and the rest stay inside.
        io.writefile("exports.map", "{ global: wgpu*; local: *; };\n")
        os.vrunv("c++", {"-shared", "-o", path.join(lib, "libwebgpu_dawn.so"), "-Wl,-soname,libwebgpu_dawn.so",
                         "-Wl,--whole-archive", "lib64/libwebgpu_dawn.a", "-Wl,--no-whole-archive",
                         "-Wl,--version-script=exports.map", "-ldl", "-lpthread"})
        package:add("links", "webgpu_dawn")
    end)

    on_install("macosx", function (package)
        os.cp("include/*", package:installdir("include"))
        local lib = package:installdir("lib")
        os.mkdir(lib)
        io.writefile("exports.list", "_wgpu*\n")
        os.vrunv("clang++", {"-dynamiclib", "-o", path.join(lib, "libwebgpu_dawn.dylib"),
                             "-install_name", "@rpath/libwebgpu_dawn.dylib",
                             "-Wl,-force_load,lib/libwebgpu_dawn.a",
                             "-Wl,-exported_symbols_list,exports.list",
                             "-framework", "Cocoa", "-framework", "IOKit",
                             "-framework", "CoreFoundation", "-framework", "Foundation",
                             "-framework", "IOSurface", "-framework", "QuartzCore",
                             "-framework", "Metal"})
        package:add("links", "webgpu_dawn")
    end)

    on_install("windows", function (package)
        os.cp("include/*", package:installdir("include"))
        local bin = package:installdir("bin")
        local lib = package:installdir("lib")
        os.mkdir(bin)
        os.mkdir(lib)
        local header = io.readfile("include/dawn/webgpu.h")
        local exports = {"LIBRARY webgpu_dawn", "EXPORTS"}
        for name in header:gmatch("WGPU_EXPORT[^;]-%f[%w_](wgpu[%w_]+)%s*%(") do
            table.insert(exports, "    " .. name)
        end
        assert(#exports > 200, "failed to extract WebGPU exports from include/dawn/webgpu.h")
        io.writefile("exports.def", table.concat(exports, "\n") .. "\n")

        import("lib.detect.find_tool")
        local msvc = package:toolchain("msvc")
        assert(msvc:check(), "Visual Studio / MSVC toolchain is required to link webgpu_dawn.dll")
        local envs = os.joinenvs(msvc:runenvs())
        local link = assert(find_tool("link", {envs = envs}), "MSVC link.exe not found")
        local machine = package:is_arch("arm64") and "/MACHINE:ARM64" or "/MACHINE:X64"
        os.vrunv(link.program, {"/DLL", "/NOLOGO", "/OPT:REF", machine, "/DEF:exports.def",
                                "/OUT:" .. path.join(bin, "webgpu_dawn.dll"),
                                "/IMPLIB:" .. path.join(lib, "webgpu_dawn.lib"),
                                "lib/webgpu_dawn.lib",
                                "user32.lib", "gdi32.lib", "ole32.lib", "advapi32.lib",
                                "onecore_apiset.lib", "dxguid.lib", "kernel32.lib"},
                 {envs = envs})
        package:add("links", "webgpu_dawn")
    end)

    on_test(function (package)
        assert(package:has_cfuncs("wgpuCreateInstance", {includes = "webgpu/webgpu.h"}))
    end)
