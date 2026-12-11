#pragma once

#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <Lattice/kernel/Consts.hpp>
#include <lattice-tools/Document.hpp>
#include <lattice-tools/Value.hpp>

namespace Serialization {

/**
 * Sections of the project configuration and the files that define them. A section is the outermost table of a file
 * that holds values of its own (`[Theme.palette]`, `[ClassicMD]`) or matches the file's directory relative to its
 * configuration root. A section defined by several files has variants,
 * one of them chosen. Files come from roots in order: the packages' own folders (their variant is chosen
 * when nothing else is), the project, the user; a later root replaces a variant of the same name. Configuration
 * documents are parsed to index their sections. File resources are indexed separately by their directory and extension.
 */
class Variants {
public:
    struct Root {
        std::filesystem::path folder;
        bool package = false;
    };

    struct Source {
        std::string name;           // the file's stem: a package names its variant by naming its file
        std::filesystem::path file; // absolute: read later, whatever the current folder is then
        std::string shown;          // as found, for messages
        bool package = false;
        size_t root = 0;
    };

    struct FileSection {
        std::vector<std::string> keys;
        std::vector<std::string> extensions;
        Lattice::NodeId receiver;
        bool multi = false;
    };
    using FileSections = std::map<std::filesystem::path, FileSection>;

    struct Section {
        std::vector<std::string> keys;
        std::vector<Source> sources; // sorted by name
        std::string packageDefault;  // the name survives replacement by a later configuration root
        std::string chosen;
    };

    struct Resource {
        std::vector<std::string> keys;
        std::vector<Source> sources; // sorted by name
        std::string packageDefault;  // the name survives replacement by a later configuration root
        bool multi = false;
    };

    /// Reads which file defines which sections and file resources. `branch` tells whether a top key names a branch of
    /// the runtime.
    void index(const std::vector<Root>& roots, Lattice::DocumentIO& io,
               const std::function<bool(std::string_view)>& branch, const FileSections& files,
               std::vector<std::string>& warnings);

    Section* find(const std::string& path);
    const Section* find(const std::string& path) const;
    Resource* findResource(const std::string& path);
    const Resource* findResource(const std::string& path) const;
    /// Names of the variants of a section.
    std::vector<std::string> options(const std::string& path) const;
    const std::map<std::string, Section>& sections() const noexcept { return sections_; }
    const std::map<std::string, Resource>& resources() const noexcept { return resources_; }
    static std::string folder(std::string path);

    /// The project layer: the chosen source of every section, an inner section over an outer one.
    void compose(Lattice::DocumentIO& io, Lattice::Object& tree, std::unordered_map<std::string, std::string>& origins,
                 std::vector<std::string>& warnings) const;
    /// What applying `next` instead of `previous` writes: the package's default under the next variant; a key of the
    /// previous one that neither has goes to `kept`.
    std::optional<Lattice::Object> change(Lattice::DocumentIO& io, const Section& section, const Source& previous,
                                          const Source& next, std::vector<std::string>& kept) const;

private:
    std::map<std::string, Section> sections_;   // by dotted path
    std::map<std::string, Resource> resources_; // by dotted path
};

}
