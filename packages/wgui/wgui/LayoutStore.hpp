#pragma once

#include <filesystem>
#include <lattice-tools/Value.hpp>
#include <optional>

class IOSubsystem;

namespace Wgui {

// The user's workspace arrangement, in a file of the standard IO.
class LayoutStore final {
public:
    LayoutStore(IOSubsystem& io, std::filesystem::path file) : io_(io), file_(std::move(file)) {}

    std::optional<Lattice::Object> load() const;
    void save(const Lattice::Object& layout) const;
    void clear() const;

private:
    IOSubsystem& io_;
    std::filesystem::path file_;
};

}
