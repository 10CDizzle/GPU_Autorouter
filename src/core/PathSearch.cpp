#include "core/PathSearch.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>

namespace {
constexpr uint32_t kNoParent = std::numeric_limits<uint32_t>::max();
constexpr float kSqrt2 = 1.41421356f;

struct Step {
    int dx, dy;
    float length; // in cells
};
// In circular order, so the turn between steps i and j is min(|i-j|, 8-|i-j|) x 45 degrees.
constexpr Step kSteps[8] = {
    {1, 0, 1.0f}, {1, 1, kSqrt2}, {0, 1, 1.0f}, {-1, 1, kSqrt2},
    {-1, 0, 1.0f}, {-1, -1, kSqrt2}, {0, -1, 1.0f}, {1, -1, kSqrt2},
};

/** Index into kSteps of a unit move, or -1. */
int StepIndex(int dx, int dy)
{
    for (int i = 0; i < 8; ++i) {
        if (kSteps[i].dx == dx && kSteps[i].dy == dy) return i;
    }
    return -1;
}
} // namespace

std::vector<std::pair<int, int>> DiskOffsets(double radius, double pitch)
{
    std::vector<std::pair<int, int>> offsets;
    const int r = static_cast<int>(std::ceil(radius / pitch));
    for (int dy = -r; dy <= r; ++dy) {
        for (int dx = -r; dx <= r; ++dx) {
            const double d2 = (double(dx) * dx + double(dy) * dy) * pitch * pitch;
            if (d2 < radius * radius - 1e-12 || (dx == 0 && dy == 0)) offsets.emplace_back(dx, dy);
        }
    }
    return offsets;
}

AStarSearch::AStarSearch(const RoutingGrid& grid, const RoutingSettings& settings)
    : m_grid(grid),
      m_viaCost(static_cast<float>(settings.via_cost)),
      m_bendCost(static_cast<float>(std::max(0.0, settings.bend_cost)))
{
    // Preferred directions only make sense with more than one usable layer.
    int usable = 0;
    for (int l = 0; l < grid.Layers(); ++l) usable += grid.IsLayerAllowed(l) ? 1 : 0;
    const float wrongWay = std::max(1.0f, static_cast<float>(settings.wrong_way_factor));
    for (int l = 0; l < grid.Layers(); ++l) {
        std::array<float, 8> factor;
        factor.fill(1.0f);
        if (settings.preferred_directions && usable > 1) {
            const bool horizontal = (l % 2) == 0; // F.Cu horizontal, then alternating
            for (int i = 0; i < 8; ++i) {
                const bool diagonal = kSteps[i].dx != 0 && kSteps[i].dy != 0;
                const bool along = horizontal ? kSteps[i].dy == 0 : kSteps[i].dx == 0;
                factor[i] = diagonal ? 0.5f * (1.0f + wrongWay) : (along ? 1.0f : wrongWay);
            }
        }
        m_directionFactor.push_back(factor);
    }

    const size_t n = grid.CellCount();
    m_g.resize(n);
    m_parent.resize(n);
    m_openStamp.assign(n, 0);
    m_closedStamp.assign(n, 0);
    m_targetStamp.assign(n, 0);
}

void AStarSearch::NextGeneration()
{
    if (++m_generation == 0) { // wrapped: clear the stamps once
        std::fill(m_openStamp.begin(), m_openStamp.end(), 0);
        std::fill(m_closedStamp.begin(), m_closedStamp.end(), 0);
        std::fill(m_targetStamp.begin(), m_targetStamp.end(), 0);
        m_generation = 1;
    }
}

bool AStarSearch::FindPath(int net, const std::vector<uint32_t>& sources, const std::vector<uint32_t>& targets,
                           const SearchCosts& costs, std::vector<uint32_t>& path)
{
    path.clear();
    if (sources.empty() || targets.empty()) return false;
    NextGeneration();
    const uint32_t gen = m_generation;
    const float pitch = static_cast<float>(m_grid.Pitch());

    // Targets, and their bounding box for an admissible octile heuristic.
    int tx0 = m_grid.Width(), ty0 = m_grid.Height(), tx1 = -1, ty1 = -1;
    for (uint32_t t : targets) {
        m_targetStamp[t] = gen;
        const int x = m_grid.XOf(t), y = m_grid.YOf(t);
        tx0 = std::min(tx0, x); tx1 = std::max(tx1, x);
        ty0 = std::min(ty0, y); ty1 = std::max(ty1, y);
    }
    auto heuristic = [&](int x, int y) {
        const int dx = std::max({0, tx0 - x, x - tx1});
        const int dy = std::max({0, ty0 - y, y - ty1});
        const int lo = std::min(dx, dy), hi = std::max(dx, dy);
        return pitch * (static_cast<float>(hi - lo) + kSqrt2 * static_cast<float>(lo));
    };

    m_heap.clear();
    auto push = [&](float f, uint32_t idx) {
        m_heap.emplace_back(f, idx);
        std::push_heap(m_heap.begin(), m_heap.end(), std::greater<>());
    };
    auto relax = [&](uint32_t from, uint32_t to, float g, int x, int y) {
        if (m_openStamp[to] == gen && g >= m_g[to]) return;
        m_openStamp[to] = gen;
        m_g[to] = g;
        m_parent[to] = from;
        push(g + heuristic(x, y), to);
    };

    for (uint32_t s : sources) {
        if (!m_grid.IsLayerAllowed(m_grid.LayerOf(s)) || m_openStamp[s] == gen) continue;
        m_openStamp[s] = gen;
        m_g[s] = 0.0f;
        m_parent[s] = kNoParent;
        push(heuristic(m_grid.XOf(s), m_grid.YOf(s)), s);
    }

    const int nx = m_grid.Width(), ny = m_grid.Height(), nl = m_grid.Layers();
    const int rs = costs.ruleSet;
    while (!m_heap.empty()) {
        std::pop_heap(m_heap.begin(), m_heap.end(), std::greater<>());
        const uint32_t idx = m_heap.back().second;
        m_heap.pop_back();
        if (m_closedStamp[idx] == gen) continue;
        m_closedStamp[idx] = gen;
        ++m_expansions;

        if (m_targetStamp[idx] == gen) {
            for (uint32_t c = idx; c != kNoParent; c = m_parent[c]) path.push_back(c);
            std::reverse(path.begin(), path.end());
            return true;
        }

        const int x = m_grid.XOf(idx), y = m_grid.YOf(idx), l = m_grid.LayerOf(idx);
        const float g = m_g[idx];

        // Direction we arrived in (within this layer), for the bend cost.
        int incoming = -1;
        if (const uint32_t p = m_parent[idx]; p != kNoParent && m_grid.LayerOf(p) == l) {
            incoming = StepIndex(x - m_grid.XOf(p), y - m_grid.YOf(p));
        }

        // Moves within the layer.
        for (int i = 0; i < 8; ++i) {
            const Step& s = kSteps[i];
            const int x2 = x + s.dx, y2 = y + s.dy;
            if (x2 < 0 || y2 < 0 || x2 >= nx || y2 >= ny) continue;
            const uint32_t n = m_grid.Index(x2, y2, l);
            if (m_closedStamp[n] == gen || !m_grid.TrackPassable(rs, net, n)) continue;
            const uint16_t usage = costs.usage[n];
            if (costs.strict && usage > 0) continue;
            float cost = pitch * s.length * m_directionFactor[l][i] * (1.0f + costs.history[n]) *
                         (1.0f + costs.presentFactor * static_cast<float>(usage));
            if (incoming >= 0 && incoming != i) {
                const int turn = std::abs(incoming - i);
                cost += m_bendCost * static_cast<float>(std::min(turn, 8 - turn));
            }
            relax(idx, n, g + cost, x2, y2);
        }

        // Through via to every other allowed layer.
        if (nl > 1 && m_grid.ViaAllowed(rs, net, x, y)) {
            const uint16_t congestion = costs.viaUsage[m_grid.PlanarIndex(x, y)];
            if (costs.strict && congestion > 0) continue;
            const float cost = m_viaCost * (1.0f + costs.presentFactor * static_cast<float>(congestion));
            for (int l2 = 0; l2 < nl; ++l2) {
                if (l2 == l || !m_grid.IsLayerAllowed(l2)) continue;
                const uint32_t n = m_grid.Index(x, y, l2);
                if (m_closedStamp[n] == gen || !m_grid.TrackPassable(rs, net, n)) continue;
                relax(idx, n, g + cost, x, y);
            }
        }
    }
    return false;
}
