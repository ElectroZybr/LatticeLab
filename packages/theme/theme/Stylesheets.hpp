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

    /// Names of the themes found, sorted; `default` — none over style.css — among them.
    const std::vector<std::string>& themes() const noexcept { return themes_; }
    /// The snippets found, sorted by name: a flag each.
    std::deque<Snippet>& snippets() noexcept { return snippets_; }

    std::string style = "default";

private:
    std::vector<std::string> themes_;
    std::deque<Snippet> snippets_;
};

}
