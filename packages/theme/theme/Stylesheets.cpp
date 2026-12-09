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

Stylesheets::Stylesheets(const std::vector<std::filesystem::path>& folders,
                         std::vector<std::filesystem::path> fontFolders)
    : fonts_(std::move(fontFolders)) {
    std::vector<std::string> snippets;
    for (const auto& folder : folders) stems(folder, snippets);
    std::ranges::sort(snippets);
    const auto [first, last] = std::ranges::unique(snippets);
    snippets.erase(first, last);
    for (auto& name : snippets) snippets_.push_back({std::move(name)});
}

}
