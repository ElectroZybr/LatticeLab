#pragma once

#include "Fonts.hpp"
#include <cstdint>
#include <deque>
#include <filesystem>
#include <string>
#include <vector>

namespace Theme {

/// Flags for small stylesheets that can be enabled together over any Wgui style, plus font choices and UI scale.
class Stylesheets {
public:
    struct Snippet {
        std::string name;
        bool enabled = false;
    };

    explicit Stylesheets(const std::vector<std::filesystem::path>& folders,
                         std::vector<std::filesystem::path> fontFolders = {});

    /// The snippets found, sorted by name: a flag each.
    std::deque<Snippet>& snippets() noexcept { return snippets_; }
    Fonts& fonts() noexcept { return fonts_; }
    int64_t& scale() noexcept { return scale_; }
    int64_t scale() const noexcept { return scale_; }

private:
    std::deque<Snippet> snippets_;
    Fonts fonts_;
    int64_t scale_ = 100;
};

}
