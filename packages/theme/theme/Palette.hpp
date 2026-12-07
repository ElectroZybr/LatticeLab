#pragma once

#include <lattice-tools/TextTheme.hpp>

namespace Theme {

/// The palette of the process (`TextTheme::system()`) as a node of its own: its colors are params of it, and a
/// variant of the configuration (`[Theme.palette]`) holds exactly them.
class Palette {
public:
    explicit Palette(Lattice::TextTheme& theme) : theme_(theme) {}

    Lattice::TextTheme& theme() noexcept { return theme_; }

private:
    Lattice::TextTheme& theme_;
};

}
