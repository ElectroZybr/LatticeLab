#pragma once

#include <deque>
#include <filesystem>
#include <string>
#include <vector>

namespace Theme {

/// Flags for small stylesheets that can be enabled together over any Wgui style.
class Stylesheets {
public:
    struct Snippet {
        std::string name;
        bool enabled = false;
    };

    explicit Stylesheets(const std::vector<std::filesystem::path>& folders);

    /// The snippets found, sorted by name: a flag each.
    std::deque<Snippet>& snippets() noexcept { return snippets_; }

private:
    std::deque<Snippet> snippets_;
};

}
