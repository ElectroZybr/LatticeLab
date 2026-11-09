#include "LayoutStore.hpp"

#include <stdio/Document.hpp>
#include <stdio/IOSubsystem.hpp>
#include <system_error>

namespace Wgui {

std::optional<Lattice::Object> LayoutStore::load() const {
    if (!std::filesystem::is_regular_file(file_)) return std::nullopt;
    return io_.read(file_).root();
}

void LayoutStore::save(const Lattice::Object& layout) const {
    if (file_.has_parent_path()) std::filesystem::create_directories(file_.parent_path());
    io_.write(file_, Document(layout));
}

void LayoutStore::clear() const {
    std::error_code ignored;
    std::filesystem::remove(file_, ignored);
}

}
