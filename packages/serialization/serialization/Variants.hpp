#pragma once

#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <Lattice/kernel/Consts.hpp>
#include <lattice-tools/Value.hpp>
#include <stdio/IOSubsystem.hpp>

namespace Serialization {

/**
 * Sections of the project configuration and the files that define them. A section is the outermost table of a file
 * that holds values of its own (`[Theme.palette]`, `[ClassicMD]`); a section defined by several files has variants,
 * one of them chosen. Files come from roots in order: the packages' own folders (their variant is chosen
 * when nothing else is), the project, the user; a later root replaces a variant of the same name. Configuration
 * documents are parsed to index their sections. File resources are indexed by their directory and extension alone.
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
    };
    using FileSections = std::map<std::filesystem::path, FileSection>;

    struct Section {
        std::vector<std::string> keys;
        std::vector<Source> sources; // sorted by name
        std::string packageDefault;  // the name survives replacement by a later configuration root
        std::string chosen;
        bool resource = false;
    };

    /// Reads which file defines which sections. `branch` tells whether a top key names a branch of the runtime.
    void index(const std::vector<Root>& roots, IOSubsystem& io, const std::function<bool(std::string_view)>& branch,
               const FileSections& files, std::vector<std::string>& warnings);

    Section* find(const std::string& path);
    const Section* find(const std::string& path) const;
    /// Names of the variants of a section.
    std::vector<std::string> options(const std::string& path) const;
    const std::map<std::string, Section>& sections() const noexcept { return sections_; }

    /// The project layer: the chosen source of every section, an inner section over an outer one.
    void compose(IOSubsystem& io, Lattice::Object& tree, std::unordered_map<std::string, std::string>& origins,
                 std::vector<std::string>& warnings) const;
    /// What applying `next` instead of `previous` writes: the package's default under the next variant; a key of the
    /// previous one that neither has goes to `kept`.
    Lattice::Object change(IOSubsystem& io, const Section& section, const Source& previous, const Source& next,
                           std::vector<std::string>& kept) const;
    /// The section's table in a source; empty when the file no longer has it.
    Lattice::Object read(IOSubsystem& io, const Section& section, const Source& source) const;

private:
    std::map<std::string, Section> sections_; // by dotted path
};

}
