#pragma once

#include <cstdint>
#include <string_view>
#include <tuple>

/// Fields of particles: the columns of a field are written together (Data::Field).
struct Pos {
    // clang-format off
    struct X { using type = float; static constexpr std::string_view name = "x"; };
    struct Y { using type = float; static constexpr std::string_view name = "y"; };
    struct Z { using type = float; static constexpr std::string_view name = "z"; };
    // clang-format on
    using Columns = std::tuple<X, Y, Z>;
};

struct Vel {
    // clang-format off
    struct X { using type = float; static constexpr std::string_view name = "vx"; };
    struct Y { using type = float; static constexpr std::string_view name = "vy"; };
    struct Z { using type = float; static constexpr std::string_view name = "vz"; };
    // clang-format on
    using Columns = std::tuple<X, Y, Z>;
};

struct Force {
    // clang-format off
    struct X { using type = float; static constexpr std::string_view name = "fx"; };
    struct Y { using type = float; static constexpr std::string_view name = "fy"; };
    struct Z { using type = float; static constexpr std::string_view name = "fz"; };
    // clang-format on
    using Columns = std::tuple<X, Y, Z>;
};

struct InvMass { using type = float; };

struct DataId {
    using type = uint32_t;
    static constexpr std::string_view name = "DataId";
};

/// Справочные поля типов частиц (1-частные таблицы параметров элементов).
struct ElementMass {
    using type = float;
    static constexpr std::string_view name = "Mass";
};

struct ElementLj {
    // clang-format off
    struct Sigma   { using type = float; static constexpr std::string_view name = "ljA0"; };
    struct Epsilon { using type = float; static constexpr std::string_view name = "ljEps"; };
    // clang-format on
    using Columns = std::tuple<Sigma, Epsilon>;
};
