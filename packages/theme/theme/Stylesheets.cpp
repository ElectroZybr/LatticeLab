#include "Stylesheets.hpp"

#include <algorithm>
#include <system_error>

namespace Theme {
namespace {
void stems(const std::filesystem::path& folder, std::vector<std::string>& out) {
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(folder, error))
        if (entry.is_regular_file(error) && entry.path().extension() == ".css")
            out.push_back(entry.path().stem().string());
}
}

Stylesheets::Stylesheets(std::vector<std::filesystem::path> themes) {
    themes_.push_back("default");
    std::vector<std::string> snippets;
    for (const auto& folder : themes) {
        stems(folder, themes_);
        stems(folder / "snippets", snippets);
    }
    for (auto* names : {&themes_, &snippets}) {
        std::ranges::sort(*names);
        const auto [first, last] = std::ranges::unique(*names);
        names->erase(first, last);
    }
    for (auto& name : snippets) snippets_.push_back({std::move(name)});
}

}
