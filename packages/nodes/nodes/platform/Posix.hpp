#pragma once

#include <stdexcept>
#include <string>

#include <unistd.h>

namespace Nodes::Platform {

/// The name of this machine, as the OS knows it.
inline std::string hostname() {
    char name[256]{};
    if (gethostname(name, sizeof name - 1) != 0) throw std::runtime_error("the name of this machine is unknown");
    return name;
}

}
