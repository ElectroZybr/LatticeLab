#pragma once

#include "Fonts.hpp"
#include <cstdint>
#include <filesystem>
#include <utility>
#include <vector>

namespace Theme {

/// Font choices and UI scale for Wgui; CSS styles and snippets live on child FileVariants/FileSet nodes.
class Stylesheets {
public:
    explicit Stylesheets(std::vector<std::filesystem::path> fontFolders = {}) : fonts_(std::move(fontFolders)) {}

    Fonts& fonts() noexcept { return fonts_; }
    int64_t& scale() noexcept { return scale_; }
    int64_t scale() const noexcept { return scale_; }

private:
    Fonts fonts_;
    int64_t scale_ = 100;
};

}
