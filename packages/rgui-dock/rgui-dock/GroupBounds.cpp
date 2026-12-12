#include "GroupBounds.hpp"
#include <algorithm>
#include <cmath>
#include <tuple>

namespace RguiDock {
namespace {
constexpr double Eps = BoundaryEps;
bool hasSide(std::span<const SideRef> l, size_t g, int s) {
    return std::ranges::any_of(l, [&](SideRef r) { return r.first == g && r.second == s; });
}

void limitSide(std::array<double, 2>& r, std::span<const GroupBounds> gs, const GroupBounds& g, int side, double min) {
    const int ax = side % 2, opp = side >= 2 ? ax : ax + 2, ac = 1 - ax;
    const double cur = g.sides[side], fix = g.sides[opp], fl = std::min(min, g.sides[ax + 2] - g.sides[ax]);
    if (g.collapsedAxis == ax) return void(r = {std::max(r[0], cur), std::min(r[1], cur)});
    if (side >= 2)
        r[0] = std::max(r[0], std::min(cur, std::max(fix + fl, std::nextafter(fix, 1.0))));
    else
        r[1] = std::min(r[1], std::max(cur, std::min(fix - fl, std::nextafter(fix, 0.0))));
    for (const auto& nb : gs) {
        if (&nb == &g || nb.moves[opp] ||
            std::min(g.sides[ac + 2], nb.sides[ac + 2]) <= std::max(g.sides[ac], nb.sides[ac]) + Eps)
            continue;
        if (side >= 2 && nb.sides[opp] >= cur - Eps) r[1] = std::min(r[1], nb.sides[opp]);
        if (side < 2 && nb.sides[opp] <= cur + Eps) r[0] = std::max(r[0], nb.sides[opp]);
    }
}

Splitter tearGrab(std::span<const GroupBounds> gs, Splitter gr, double at) {
    double lo = 0.0, hi = 1.0;
    const int ac = 1 - gr.axis;
    for (const auto& g : gs)
        for (int s : {gr.axis, gr.axis + 2})
            if (std::abs(g.sides[s] - gr.pos) <= Eps) {
                if (g.sides[ac] <= at + Eps) lo = std::max(lo, g.sides[ac]);
                if (g.sides[ac + 2] >= at - Eps) hi = std::min(hi, g.sides[ac + 2]);
            }
    gr = {gr.axis, -1, gr.pos, lo, hi, false, {}, {0, 1}};
    for (size_t g = 0; g < gs.size(); ++g)
        for (int s : {gr.axis, gr.axis + 2})
            if (std::abs(gs[g].sides[s] - gr.pos) <= Eps && gs[g].sides[ac] <= lo + Eps &&
                gs[g].sides[ac + 2] >= hi - Eps)
                gr.edges.emplace_back(g, s);
    gr.part = gr.edges.size() == 2 && (gr.edges[0].second >= 2) != (gr.edges[1].second >= 2);
    return gr;
}
} // namespace

std::array<double, 2> groupSideRange(std::span<const GroupBounds> groups, int axis, double minimum) {
    std::array<double, 2> r{0.0, 1.0};
    for (const auto& g : groups)
        for (int s : {axis, axis + 2})
            if (g.moves[s]) limitSide(r, groups, g, s, minimum);
    return r;
}

std::vector<Splitter> collectSplitters(std::span<const GroupBounds> gs, DragMode mode, int axisFilter) {
    struct Edge {
        double pos, s, e;
        int ln;
        size_t g;
        int sd;
    };
    auto shares = [](const Edge& a, const Edge& b) {
        const double lo = std::max(a.s, b.s), hi = std::min(a.e, b.e);
        return std::abs(lo - hi) <= Eps || (hi > lo + Eps && (a.sd >= 2) != (b.sd >= 2));
    };
    std::vector<Splitter> out;
    for (int ax : {0, 1}) {
        if (axisFilter >= 0 && ax != axisFilter) continue;
        std::vector<Edge> it;
        for (size_t g = 0; g < gs.size(); ++g)
            for (int s : {ax, ax + 2})
                if (gs[g].sides[s] > Eps && gs[g].sides[s] < 1.0 - Eps)
                    it.push_back({gs[g].sides[s], gs[g].sides[1 - ax], gs[g].sides[3 - ax], gs[g].linkGroup[s], g, s});
        std::ranges::sort(it, {}, [](const Edge& a) { return std::pair{a.pos, a.s}; });
        for (size_t b = 0; b < it.size();) {
            size_t e = b + 1;
            while (e < it.size() && std::abs(it[e].pos - it[b].pos) <= Eps) ++e;
            const size_t n = e - b;
            std::vector<size_t> par(n);
            for (size_t i = 0; i < n; ++i) par[i] = i;
            auto find = [&](auto&& self, size_t x) -> size_t {
                return par[x] == x ? x : (par[x] = self(self, par[x]));
            };
            for (size_t i = 0; i < n; ++i)
                for (size_t j = i + 1; j < n; ++j) {
                    const auto &a = it[b + i], &c = it[b + j];
                    bool conn = false;
                    if (mode == DragMode::Through)
                        conn = shares(a, c);
                    else if (a.ln >= 0 && c.ln >= 0)
                        conn = (a.ln == c.ln);
                    else if (a.ln < 0 && c.ln < 0)
                        conn = shares(a, c);
                    else
                        conn = (a.sd >= 2) != (c.sd >= 2) && std::min(a.e, c.e) > std::max(a.s, c.s) + Eps;
                    if (conn) par[find(find, i)] = find(find, j);
                }
            std::vector<size_t> groupIdx(n, size_t(-1));
            for (size_t i = 0; i < n; ++i) {
                const size_t r = find(find, i);
                const auto& ed = it[b + i];
                if (groupIdx[r] == size_t(-1)) {
                    groupIdx[r] = out.size();
                    out.push_back({ax,
                                   mode == DragMode::Line ? ed.ln : -1,
                                   it[b].pos,
                                   ed.s,
                                   ed.e,
                                   false,
                                   {{ed.g, ed.sd}},
                                   {0, 1}});
                } else {
                    auto& sp = out[groupIdx[r]];
                    sp.edges.emplace_back(ed.g, ed.sd);
                    sp.start = std::min(sp.start, ed.s);
                    sp.end = std::max(sp.end, ed.e);
                    if (mode == DragMode::Line && sp.link < 0 && ed.ln >= 0) sp.link = ed.ln;
                }
            }
            b = e;
        }
    }
    return out;
}

std::vector<Corner> collectCorners(std::span<const Splitter> sp) {
    std::vector<Corner> out;
    for (size_t i = 0; i < sp.size(); ++i)
        for (size_t j = 0; sp[i].axis == 0 && j < sp.size(); ++j)
            if (sp[j].axis == 1 && sp[j].pos >= sp[i].start - Eps && sp[j].pos <= sp[i].end + Eps &&
                sp[i].pos >= sp[j].start - Eps && sp[i].pos <= sp[j].end + Eps)
                out.push_back({i, j, sp[i].pos, sp[j].pos});
    return out;
}

Splitter buildGrab(std::span<const GroupBounds> gs, std::span<const Splitter> sp, size_t idx, double at, DragMode mode,
                   double min) {
    Splitter gr = sp[idx];
    if (mode == DragMode::Tear) gr = tearGrab(gs, gr, at);
    if (mode == DragMode::Through)
        for (const auto& s : collectSplitters(gs, DragMode::Through, gr.axis))
            if (std::abs(s.pos - gr.pos) <= Eps && at >= s.start - Eps && at <= s.end + Eps) gr = s;
    auto rng = [&](bool tr) {
        std::vector<GroupBounds> cp(gs.begin(), gs.end());
        for (auto [g, s] : gr.edges)
            if (!gr.part || (s >= 2) == tr) cp[g].moves[s] = true;
        return groupSideRange(cp, gr.axis, min);
    };
    gr.range = gr.part ? std::array{rng(true)[0], rng(false)[1]} : rng(false);
    return gr;
}

DragResult applyDrag(std::span<const GroupBounds> gs, const Splitter& grab, double targetPos, DragMode mode) {
    DragResult r{std::clamp(targetPos, grab.range[0], grab.range[1]), {}, {}};
    for (auto e : grab.edges)
        ((grab.part && (e.second >= 2) != (r.appliedPos < grab.pos)) ? r.detached : r.moved).push_back(e);
    if (mode == DragMode::Tear)
        for (size_t g = 0; g < gs.size(); ++g)
            for (int s = 0; s < 4; ++s)
                if (int k = gs[g].linkGroup[s];
                    k >= 0 && !hasSide(r.moved, g, s) && !hasSide(r.detached, g, s) &&
                    std::ranges::any_of(r.moved, [&](auto m) { return gs[m.first].linkGroup[m.second] == k; }))
                    r.detached.emplace_back(g, s);
    return r;
}

double snapPosition(std::span<const GroupBounds> gs, const Splitter& grab, double pos, double reach, DragMode mode,
                    double orig) {
    double best = pos, bestDist = reach;
    auto check = [&](double c) {
        if (c < grab.range[0] - Eps || c > grab.range[1] + Eps || (mode == DragMode::Tear && std::abs(c - orig) <= Eps))
            return;
        if (double d = std::abs(c - pos); d <= bestDist)
            bestDist = d, best = std::clamp(c, grab.range[0], grab.range[1]);
    };
    for (double c : {0.0, 1.0}) check(c);
    for (size_t g = 0; g < gs.size(); ++g)
        for (int s : {grab.axis, grab.axis + 2})
            if (!hasSide(grab.edges, g, s) && std::min(gs[g].sides[3 - grab.axis], grab.end) >=
                                                  std::max(gs[g].sides[1 - grab.axis], grab.start) - Eps)
                check(gs[g].sides[s]);
    return best;
}

Rgui::UnderlayRegion computeUnderlayRegion(std::span<const GroupBounds> gs, glm::uvec2 full, bool opaque) {
    if (!opaque) return {full, {0, 0}, full, false};
    std::vector<double> ys{0.0, 1.0};
    for (const auto& g : gs) ys.insert(ys.end(), {std::clamp(g.sides[1], 0.0, 1.0), std::clamp(g.sides[3], 0.0, 1.0)});
    std::ranges::sort(ys);
    std::array<double, 4> b{1, 1, 0, 0};
    for (size_t i = 0; i + 1 < ys.size(); ++i) {
        if (ys[i + 1] - ys[i] <= Eps) continue;
        std::vector<std::array<double, 2>> xs{{1.0, 1.0}};
        for (const auto& g : gs)
            if (g.sides[1] <= ys[i] + Eps && g.sides[3] >= ys[i + 1] - Eps) xs.push_back({g.sides[0], g.sides[2]});
        std::ranges::sort(xs, {}, [](auto& v) { return v[0]; });
        double cur = 0.0;
        for (auto& iv : xs) {
            if (iv[0] > cur + Eps)
                b = {std::min(b[0], cur), std::min(b[1], ys[i]), std::max(b[2], iv[0]), std::max(b[3], ys[i + 1])};
            cur = std::max(cur, iv[1]);
        }
    }
    if (b[2] <= b[0] + Eps) return {full, {0, 0}, {0, 0}, true};
    auto p = [](double v, uint32_t m, bool hi) {
        return uint32_t(hi ? std::min<double>(m, std::ceil(v * m)) : std::floor(v * m));
    };
    uint32_t px = p(b[0], full.x, false), py = p(b[1], full.y, false);
    return {full, {px, py}, {p(b[2], full.x, true) - px, p(b[3], full.y, true) - py}, true};
}
} // namespace RguiDock
