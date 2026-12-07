#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>

namespace Wgui {

inline constexpr std::array<std::string_view, 4> GroupSides{"left", "top", "right", "bottom"};

inline int sideAxis(std::string_view side) {
    const auto found = std::ranges::find(GroupSides, side);
    return found == GroupSides.end() ? -1 : static_cast<int>(found - GroupSides.begin()) % 2;
}

inline std::pair<std::string_view, std::string_view> splitSide(std::string_view address) {
    const auto dot = address.rfind('.');
    if (dot == std::string_view::npos) return {};
    return {address.substr(0, dot), address.substr(dot + 1)};
}

struct GroupBounds {
    std::array<double, 4> sides;
    std::array<bool, 4> moves;
};

inline bool overlapsAcross(const GroupBounds& a, const GroupBounds& b, int axis) {
    const int across = 1 - axis;
    return std::min(a.sides[across + 2], b.sides[across + 2]) > std::max(a.sides[across], b.sides[across]);
}

// Coincident endpoints extend a line. An overlapping span joins only when the sides face each other.
inline bool sharesBoundary(const GroupBounds& a, int side, const GroupBounds& b, int target) {
    const auto across = 1 - side % 2;
    const auto start = std::max(a.sides[across], b.sides[across]);
    const auto end = std::min(a.sides[across + 2], b.sides[across + 2]);
    return start == end || (start < end && side != target);
}

inline void limitGroupSide(std::array<double, 2>& range, std::span<const GroupBounds> groups, const GroupBounds& group,
                           int side, double minimum) {
    const int axis = side % 2;
    const bool trailing = side >= 2;
    const int opposite = trailing ? axis : axis + 2;
    const auto fixed = group.sides[opposite];
    const auto width = group.sides[axis + 2] - group.sides[axis];
    const auto floor = std::min(minimum, width);
    const auto bound = trailing ? std::max(fixed + floor, std::nextafter(fixed, 1.0))
                                : std::min(fixed - floor, std::nextafter(fixed, 0.0));
    const auto current = group.sides[side];
    if (trailing)
        range[0] = std::max(range[0], std::min(current, bound));
    else
        range[1] = std::min(range[1], std::max(current, bound));

    for (const auto& neighbor : groups) {
        if (&neighbor == &group || neighbor.moves[opposite] || !overlapsAcross(group, neighbor, axis)) continue;
        const auto edge = neighbor.sides[opposite];
        if (trailing && edge >= current) range[1] = std::min(range[1], edge);
        if (!trailing && edge <= current) range[0] = std::max(range[0], edge);
    }
}

inline std::array<double, 2> groupSideRange(std::span<const GroupBounds> groups, int axis, double minimum) {
    std::array<double, 2> range{0.0, 1.0};
    for (const auto& group : groups)
        for (const auto side : {axis, axis + 2})
            if (group.moves[side]) limitGroupSide(range, groups, group, side, minimum);
    return range;
}
}
