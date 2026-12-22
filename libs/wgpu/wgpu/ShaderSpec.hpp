#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>

#include <lattice-tools/Exception.hpp>

#include "Kernel.hpp"
#include "ShaderFile.hpp"
#include "Types.hpp"

namespace Wgpu {

/// Проверка соответствия константы WGSL (`const NAME: u32 = <n>u;`) значению в C++.
struct ShaderConstantCheck {
    std::string_view name;
    int64_t expected = 0;
};

/// Декларативное описание вычислительного шейдера: путь относительно `<MODULE>_SHADERS`
/// (или генератор исходника), ожидаемый `workgroupSize`, проверки `requireShaderConstant` и ключ кэша.
struct ShaderSpec {
    std::string_view moduleDir;
    std::string_view file;
    std::string_view entry = "main";
    uint32_t workgroupSize = 0;
    std::span<const ShaderConstantCheck> constants{};
    std::function<std::string()> sourceGenerator{};
    std::string_view customKey{};

    std::string cacheKey() const {
        if (!customKey.empty()) return std::string(customKey);
        std::string key;
        key.reserve(moduleDir.size() + file.size() + entry.size() + 3);
        key.append(moduleDir).push_back('/');
        key.append(file).push_back('#');
        key.append(entry);
        return key;
    }

    ShaderDesc load() const {
        const std::string label = file.empty() ? std::string(customKey) : std::string(file);
        std::string source = sourceGenerator
                                 ? sourceGenerator()
                                 : readShader(std::filesystem::path(moduleDir) / std::filesystem::path(file));
        for (const auto& check : constants) requireShaderConstant(source, check.name, check.expected, label);
        if (workgroupSize != 0) {
            const uint32_t actual = Wgpu::workgroupSize(source, std::string(entry));
            if (actual != workgroupSize)
                throw Lattice::Exception<ShaderSpec>("{}: workgroup size {} != expected {}", label, actual,
                                                     workgroupSize);
        }
        return {.source = std::move(source), .label = label};
    }
};

} // namespace Wgpu
