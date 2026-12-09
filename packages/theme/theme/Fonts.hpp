#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace Theme {

/// Discovers layered config font files and installed system font families for UI and monospace text.
class Fonts {
public:
    explicit Fonts(std::vector<std::filesystem::path> folders = {}, bool includeSystem = true);

    std::string ui;
    std::string mono;
    int64_t size = 13;

    const std::vector<std::string>& uiChoices() const noexcept { return uiChoices_; }
    const std::vector<std::string>& monoChoices() const noexcept { return monoChoices_; }
    const std::vector<std::string>& configFonts() const noexcept { return configFonts_; }

private:
    std::vector<std::string> configFonts_;
    std::vector<std::string> uiChoices_;
    std::vector<std::string> monoChoices_;
};

}
