#pragma once

#include <vector>

#include <data/Parts.hpp>
#include <lattice-tools/Exception.hpp>

namespace ParticleDynamics {

/// Частицы по частям: поля частей и подвижные строки каждой части. Подвижные идут первыми;
/// неподвижные стадии не двигают, но переписывают в новую версию поля как есть.
class Particles {
public:
    explicit Particles(Data::Parts::Shape shape) : parts_(shape), mobile_(shape.parts) {}

    Data::Parts& parts() noexcept { return parts_; }
    const Data::Parts& parts() const noexcept { return parts_; }
    size_t rows(size_t part) const { return parts_.rows(part); }
    size_t mobile(size_t part) const { return mobile_.at(part); }
    void setRows(size_t part, size_t rows, size_t mobile) {
        if (mobile > rows) throw Lattice::Exception<Particles>("part {}: {} mobile of {} rows", part, mobile, rows);
        parts_.setRows(part, rows);
        mobile_.at(part) = mobile;
    }

private:
    Data::Parts parts_;
    std::vector<size_t> mobile_;
};

}
