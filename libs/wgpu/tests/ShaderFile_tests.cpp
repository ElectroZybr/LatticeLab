#include <lattice-test/Tests.hpp>
#include <wgpu/ShaderFile.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>

#include <wgpu/platform/Platform.hpp>

namespace {
struct ShaderFiles : Lattice::Fixture {
    const std::string name =
        "readshader-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const std::filesystem::path source = std::filesystem::path(WGPU_TESTS_SHADERS) / name;
    const std::filesystem::path bundled = Wgpu::Platform::executableDirectory() / "libs/wgpu/tests/shaders" / name;
    ~ShaderFiles() {
        std::error_code ignored;
        std::filesystem::remove_all(source, ignored);
        std::filesystem::remove_all(bundled, ignored);
    }
};
}

TEST(Wgpu_shaderFiles, ShaderFiles) {
    const auto sourceFile = fixture.source / "shader.wgsl";
    const auto bundledFile = fixture.bundled / "shader.wgsl";
    std::filesystem::create_directories(fixture.source);
    std::ofstream(sourceFile) << "source";
    REQUIRE(Wgpu::readShader(sourceFile) == "source", "development reads the module's source file");

    std::filesystem::create_directories(fixture.bundled);
    std::ofstream(bundledFile) << "bundled";
    REQUIRE(Wgpu::readShader(sourceFile) == "bundled", "the archive takes priority over an existing checkout");

    std::filesystem::remove(sourceFile);
    REQUIRE(Wgpu::readShader(sourceFile) == "bundled", "the archive works without the original source file");

    std::filesystem::remove(bundledFile);
    bool failed = false;
    try {
        (void)Wgpu::readShader(sourceFile);
    } catch (const std::exception&) { failed = true; }
    REQUIRE(failed, "a missing shader is reported");
}
