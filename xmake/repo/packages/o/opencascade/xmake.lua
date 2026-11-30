-- Only OCCT's modeling kernel is used; rendering remains in Graphics/WGPU. Prefer an installed CMake package,
-- otherwise build the same modeling components from source on all three desktop platforms.
package("opencascade")
    set_homepage("https://dev.opencascade.org/")
    set_description("Open CASCADE geometric modeling kernel")
    set_license("LGPL-2.1-only WITH OCCT-exception-1.0")
    add_urls("https://github.com/Open-Cascade-SAS/OCCT/archive/refs/tags/V$(version).tar.gz",
             {version = function (version) return version:gsub("%.", "_") end})
    add_versions("7.9.1", "de442298cd8860f5580b01007f67f0ecd0b8900cfa4da467fa3c823c2d1a45df")
    add_deps("cmake")
    local libraries = {"TKMesh", "TKFillet", "TKBool", "TKBO", "TKPrim", "TKShHealing", "TKTopAlgo",
                       "TKGeomAlgo", "TKBRep", "TKGeomBase", "TKG3d", "TKG2d", "TKMath", "TKernel"}
    add_links(table.unpack(libraries))
    on_fetch(function (package, opt)
        if opt.system then
            local result = package:find_package("cmake::OpenCASCADE", {force = true, configs = {
                components = {"FoundationClasses", "ModelingData", "ModelingAlgorithms"},
                link_libraries = libraries
            }})
            if result then
                -- CMake 4 may emit a build-local linker dependency file; it is not a consumer link option.
                result.ldflags = nil
                for _, dir in ipairs(result.includedirs or {}) do
                    local header = path.join(dir, "Standard_Version.hxx")
                    if os.isfile(header) then
                        result.version = io.readfile(header):match('define%s+OCC_VERSION_COMPLETE%s+"([^"]+)"')
                    end
                end
                return result
            end
        end
    end)
    on_install("linux", "windows", "macosx", function (package)
        local configs = {"-DCMAKE_BUILD_TYPE=" .. (package:is_debug() and "Debug" or "Release"),
                         "-DBUILD_LIBRARY_TYPE=" .. (package:config("shared") and "Shared" or "Static"),
                         "-DBUILD_MODULE_Visualization=OFF", "-DBUILD_MODULE_ApplicationFramework=OFF",
                         "-DBUILD_MODULE_DataExchange=OFF", "-DBUILD_MODULE_DETools=OFF",
                         "-DBUILD_MODULE_Draw=OFF", "-DUSE_TBB=OFF", "-DUSE_TCL=OFF", "-DUSE_TK=OFF",
                         "-DUSE_FREETYPE=OFF", "-DUSE_OPENGL=OFF", "-DBUILD_USE_VCPKG=OFF",
                         "-DBUILD_SAMPLES_MFC=OFF", "-DBUILD_SAMPLES_QT=OFF", "-DBUILD_RESOURCES=OFF",
                         "-DBUILD_Inspector=OFF", "-DINSTALL_SAMPLES=OFF", "-DINSTALL_TEST_CASES=OFF",
                         "-DINSTALL_DIR_LAYOUT=Unix", "-DINSTALL_DIR_BIN=bin", "-DINSTALL_DIR_LIB=lib",
                         "-DINSTALL_DIR_INCLUDE=include/opencascade"}
        import("package.tools.cmake").install(package, configs)
        package:add("includedirs", "include/opencascade")
    end)
    on_test(function (package)
        assert(package:has_cxxfuncs("BRepPrimAPI_MakeBox(1., 1., 1.).Shape()",
                                  {includes = "BRepPrimAPI_MakeBox.hxx"}))
    end)
