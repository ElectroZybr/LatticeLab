#pragma once

#include <deque>
#include <filesystem>
#include <string>
#include <vector>

namespace Theme {

/// Stylesheets of the graphical interface: a theme — `<name>.css` of the folders given, a later folder's first — and
/// snippets over it: small overrides from the `snippets/` subfolders of the same folders. Wgui finds their files by
/// the names in the same folders (README).
class Stylesheets {
public:
    struct Snippet {
        std::string name;
        bool enabled = false;
    };

    explicit Stylesheets(std::vector<std::filesystem::path> themes);

    /// The built-in standard theme and the themes found, sorted by name.
    const std::vector<std::string>& themes() const noexcept { return themes_; }
    /// The snippets found, sorted by name: a flag each.
    std::deque<Snippet>& snippets() noexcept { return snippets_; }

    std::string style = "standard";

private:
    std::vector<std::string> themes_;
    std::deque<Snippet> snippets_;
};

}
