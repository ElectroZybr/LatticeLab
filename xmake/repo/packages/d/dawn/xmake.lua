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

    on_test(function (package)
        assert(package:has_cfuncs("wgpuCreateInstance", {includes = "webgpu/webgpu.h"}))
    end)
