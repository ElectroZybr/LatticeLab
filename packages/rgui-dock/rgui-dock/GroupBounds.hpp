#pragma once
#include <array>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>
#include <glm/vec2.hpp>
#include <rgui/ViewAPI.hpp>

namespace RguiDock {
inline constexpr double BoundaryEps = 1e-4;
enum class DragMode : uint8_t { Line, Through, Tear };

struct GroupBounds {
    std::array<double, 4> sides{0, 0, 1, 1};
    std::array<bool, 4> moves{};
    std::array<int, 4> linkGroup{-1, -1, -1, -1};
    int collapsedAxis = -1;
};
using SideRef = std::pair<size_t, int>;
struct Splitter {
    int axis = 0, link = -1;
    double pos = 0, start = 0, end = 1;
    bool part = false;
    std::vector<SideRef> edges;
    std::array<double, 2> range{0, 1};
};
struct Corner {
    size_t xIndex = 0, yIndex = 0;
    double x = 0, y = 0;
};
struct DragResult {
    double appliedPos = 0;
    std::vector<SideRef> moved, detached;
};

std::array<double, 2> groupSideRange(std::span<const GroupBounds> groups, int axis, double minimum);
std::vector<Splitter> collectSplitters(std::span<const GroupBounds> groups, DragMode mode = DragMode::Line,
                                       int axisFilter = -1);
std::vector<Corner> collectCorners(std::span<const Splitter> splitters);
Splitter buildGrab(std::span<const GroupBounds> groups, std::span<const Splitter> splitters, size_t idx, double at,
                   DragMode mode, double minimum);
DragResult applyDrag(std::span<const GroupBounds> groups, const Splitter& grab, double targetPos, DragMode mode);
double snapPosition(std::span<const GroupBounds> groups, const Splitter& grab, double pos, double reachNorm,
                    DragMode mode, double tearOrigin);
Rgui::UnderlayRegion computeUnderlayRegion(std::span<const GroupBounds> groups, glm::uvec2 full, bool opaque);
} // namespace RguiDock
