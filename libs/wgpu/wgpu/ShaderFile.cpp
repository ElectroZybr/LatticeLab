#include "ShaderFile.hpp"

#include <fstream>
#include <iterator>

#include <lattice-tools/Exception.hpp>

namespace Wgpu {

namespace {

struct ShaderFile {};
using Error = Lattice::Exception<ShaderFile>;

bool isWord(char c) { return c == '_' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

}

std::string readShader(const std::filesystem::path& path) {
    std::ifstream file(path);
    if (!file) throw Error("cannot read shader '{}'", path.string());
    return {std::istreambuf_iterator<char>(file), {}};
}

int64_t shaderConstant(std::string_view text, std::string_view name) {
    constexpr std::string_view keyword = "const ";
    for (size_t i = text.find(keyword); i != std::string_view::npos; i = text.find(keyword, i + 1)) {
        size_t j = i + keyword.size();
        if (text.substr(j, name.size()) != name || j + name.size() >= text.size() || isWord(text[j + name.size()]))
            continue;
        j = text.find('=', j + name.size());
        if (j == std::string_view::npos) return -1;
        while (++j < text.size() && text[j] == ' ') {}
        int64_t value = -1;
        for (; j < text.size() && text[j] >= '0' && text[j] <= '9'; ++j)
            value = (value < 0 ? 0 : value * 10) + (text[j] - '0');
        return value;
    }
    return -1;
}

void requireShaderConstant(std::string_view text, std::string_view name, int64_t expected, std::string_view shader) {
    const int64_t actual = shaderConstant(text, name);
    if (actual != expected)
        throw Error("shader '{}': {} is {} but the code expects {}", shader, name, actual, expected);
}

}
