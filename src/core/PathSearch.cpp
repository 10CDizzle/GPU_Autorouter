#include "core/PathSearch.h"
#ifdef AUTOROUTER_HAS_CUDA
#include "core/CudaSearch.h"
#endif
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

std::vector<std::array<float, 8>> DirectionFactors(const RoutingGrid& grid, const RoutingSettings& settings)
{
    std::vector<std::array<float, 8>> factors;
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
        factors.push_back(factor);
    }
    return factors;
}

AStarSearch::AStarSearch(const RoutingGrid& grid, const RoutingSettings& settings)
    : m_grid(grid),
      m_viaCost(static_cast<float>(settings.via_cost)),
      m_bendCost(static_cast<float>(std::max(0.0, settings.bend_cost)))
{
    m_directionFactor = DirectionFactors(grid, settings);

    const size_t n = grid.CellCount();
    m_g.resize(n);
    m_parent.resize(n);
    m_state.assign(n, 0);
    m_goalStamp.assign(n, 0);
}

void AStarSearch::NextGeneration()
{
    // m_state holds (generation << 1) | closed; generations wrap at 2^31.
    if (++m_generation >= (1u << 31)) {
        std::fill(m_state.begin(), m_state.end(), 0);
        std::fill(m_goalStamp.begin(), m_goalStamp.end(), 0);
        m_generation = 1;
    }
}

bool AStarSearch::RegionEnclosed(int net, const std::vector<uint32_t>& start, const std::vector<uint32_t>& goal,
                                 const SearchCosts& costs)
{
    // Big enough for a pad and its surroundings; a region still growing past
    // this is very likely connected, so the full search is worth running.
    constexpr size_t kProbeCells = 20000;

    NextGeneration();
    const uint32_t gen = m_generation, seen = gen << 1;
    for (uint32_t g : goal) m_goalStamp[g] = gen;
    m_probeQueue.clear();
    for (uint32_t c : start) {
        if (m_goalStamp[c] == gen) return false; // start and goal already touch
        if (m_state[c] == seen) continue;
        m_state[c] = seen;
        m_probeQueue.push_back(c);
    }
    if (m_probeQueue.size() > kProbeCells) return false;

    // The moves allowed here are a superset of strict A*'s in either
    // direction, so "enclosed" is never claimed for a reachable goal.
    const int nx = m_grid.Width(), ny = m_grid.Height(), nl = m_grid.Layers();
    const int rs = costs.ruleSet;
    const int32_t* owner = m_grid.TrackOwner(rs).data();
    const int32_t* padNet = m_grid.PadNet().data();
    auto passable = [&](uint32_t n) { return owner[n] == 0 || owner[n] == net || padNet[n] == net; };
    for (size_t head = 0; head < m_probeQueue.size(); ++head) {
        if (m_probeQueue.size() > kProbeCells) return false;
        const uint32_t idx = m_probeQueue[head];
        const int x = m_grid.XOf(idx), y = m_grid.YOf(idx), l = m_grid.LayerOf(idx);
        for (const Step& s : kSteps) {
            const int x2 = x + s.dx, y2 = y + s.dy;
            if (x2 < 0 || y2 < 0 || x2 >= nx || y2 >= ny) continue;
            const uint32_t n = m_grid.Index(x2, y2, l);
            if (m_goalStamp[n] == gen) return false; // goal cells count even if congested
            if (m_state[n] == seen || !passable(n) || costs.usage[n] > 0) continue;
            m_state[n] = seen;
            m_probeQueue.push_back(n);
        }
        if (nl > 1 && m_grid.ViaAllowed(rs, net, x, y) && costs.viaUsage[m_grid.PlanarIndex(x, y)] == 0) {
            for (int l2 = 0; l2 < nl; ++l2) {
                if (l2 == l || !m_grid.IsLayerAllowed(l2)) continue;
                const uint32_t n = m_grid.Index(x, y, l2);
                if (m_goalStamp[n] == gen) return false;
                if (m_state[n] == seen || !passable(n)) continue;
                m_state[n] = seen;
                m_probeQueue.push_back(n);
            }
        }
    }
    return true; // flood exhausted without touching the goal
}

bool AStarSearch::ProvenUnreachable(int net, const std::vector<uint32_t>& sources,
                                    const std::vector<uint32_t>& targets, const SearchCosts& costs)
{
    // Strict searches that fail would flood everything reachable. Usually one
    // side is walled in by other nets: a small bounded probe from each side
    // proves that cheaply.
    if (!costs.strict) return false;
    if (RegionEnclosed(net, targets, sources, costs) || RegionEnclosed(net, sources, targets, costs)) {
        ++m_probeRejections;
        return true;
    }
    return false;
}

bool AStarSearch::FindPath(int net, const std::vector<uint32_t>& sources, const std::vector<uint32_t>& targets,
                           const SearchCosts& costs, std::vector<uint32_t>& path)
{
    path.clear();
    if (sources.empty() || targets.empty()) return false;
    if (costs.strict && ProvenUnreachable(net, sources, targets, costs)) return false;
    NextGeneration();
    const uint32_t gen = m_generation, open = gen << 1, closed = (gen << 1) | 1u;
    const float pitch = static_cast<float>(m_grid.Pitch());

    // Targets, and their bounding box for an admissible octile heuristic.
    int tx0 = m_grid.Width(), ty0 = m_grid.Height(), tx1 = -1, ty1 = -1;
    for (uint32_t t : targets) {
        m_goalStamp[t] = gen;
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

    // Raw views of the arrays touched per neighbour.
    const int rs = costs.ruleSet;
    const int32_t* owner = m_grid.TrackOwner(rs).data();
    const int32_t* padNet = m_grid.PadNet().data();
    const uint16_t* usage = costs.usage;
    const float* history = costs.history;
    uint32_t* state = m_state.data();
    float* gScore = m_g.data();
    uint32_t* parent = m_parent.data();

    m_heap.clear();
    auto push = [&](float f, uint32_t idx) {
        m_heap.emplace_back(f, idx);
        std::push_heap(m_heap.begin(), m_heap.end(), std::greater<>());
    };
    auto relax = [&](uint32_t from, uint32_t to, float g, int x, int y) {
        if (state[to] == open && g >= gScore[to]) return;
        state[to] = open;
        gScore[to] = g;
        parent[to] = from;
        push(g + heuristic(x, y), to);
    };

    const int wx0 = std::max(0, costs.windowX0), wy0 = std::max(0, costs.windowY0);
    const int wx1 = std::min(m_grid.Width() - 1, costs.windowX1), wy1 = std::min(m_grid.Height() - 1, costs.windowY1);
    for (uint32_t s : sources) {
        if (!m_grid.IsLayerAllowed(m_grid.LayerOf(s)) || (state[s] >> 1) == gen) continue;
        const int sx = m_grid.XOf(s), sy = m_grid.YOf(s);
        if (sx < wx0 || sx > wx1 || sy < wy0 || sy > wy1) continue;
        state[s] = open;
        gScore[s] = 0.0f;
        parent[s] = kNoParent;
        push(heuristic(m_grid.XOf(s), m_grid.YOf(s)), s);
    }

    const int nx = m_grid.Width(), ny = m_grid.Height(), nl = m_grid.Layers();
    const size_t layerStride = static_cast<size_t>(nx) * ny;
    while (!m_heap.empty()) {
        std::pop_heap(m_heap.begin(), m_heap.end(), std::greater<>());
        const uint32_t idx = m_heap.back().second;
        m_heap.pop_back();
        if (state[idx] == closed) continue;
        state[idx] = closed;
        ++m_expansions;

        if (m_goalStamp[idx] == gen) {
            for (uint32_t c = idx; c != kNoParent; c = parent[c]) path.push_back(c);
            std::reverse(path.begin(), path.end());
            return true;
        }

        const int l = static_cast<int>(idx / layerStride);
        const uint32_t planar = static_cast<uint32_t>(idx - l * layerStride);
        const int x = static_cast<int>(planar % nx), y = static_cast<int>(planar / nx);
        const float g = gScore[idx];

        // Direction we arrived in (within this layer), for the bend cost.
        int incoming = -1;
        if (const uint32_t p = parent[idx]; p != kNoParent && p / layerStride == static_cast<size_t>(l)) {
            const uint32_t pp = static_cast<uint32_t>(p - l * layerStride);
            incoming = StepIndex(x - static_cast<int>(pp % nx), y - static_cast<int>(pp / nx));
        }

        // Moves within the layer.
        const float* dirFactor = m_directionFactor[l].data();
        for (int i = 0; i < 8; ++i) {
            const Step& s = kSteps[i];
            const int x2 = x + s.dx, y2 = y + s.dy;
            if (x2 < wx0 || y2 < wy0 || x2 > wx1 || y2 > wy1) continue;
            const uint32_t n = static_cast<uint32_t>(idx + s.dy * nx + s.dx);
            if (state[n] == closed) continue;
            const int32_t o = owner[n];
            if (o != 0 && o != net && padNet[n] != net) continue;
            const uint16_t u = usage[n];
            if (costs.strict && u > 0) continue;
            float cost = pitch * s.length * dirFactor[i] * (1.0f + history[n]) *
                         (1.0f + costs.presentFactor * static_cast<float>(u));
            if (incoming >= 0 && incoming != i) {
                const int turn = std::abs(incoming - i);
                cost += m_bendCost * static_cast<float>(std::min(turn, 8 - turn));
            }
            relax(idx, n, g + cost, x2, y2);
        }

        // Through via to every other allowed layer.
        if (nl > 1 && m_grid.ViaAllowed(rs, net, x, y)) {
            const uint16_t congestion = costs.viaUsage[planar];
            if (costs.strict && congestion > 0) continue;
            const float cost = m_viaCost * (1.0f + costs.presentFactor * static_cast<float>(congestion));
            for (int l2 = 0; l2 < nl; ++l2) {
                if (l2 == l || !m_grid.IsLayerAllowed(l2)) continue;
                const uint32_t n = static_cast<uint32_t>(planar + l2 * layerStride);
                if (state[n] == closed) continue;
                const int32_t o = owner[n];
                if (o != 0 && o != net && padNet[n] != net) continue;
                relax(idx, n, g + cost, x, y);
            }
        }
    }
    return false;
}

std::unique_ptr<PathSearch> CreatePathSearch(const RoutingGrid& grid, const RoutingSettings& settings, std::string* note)
{
    if (note) note->clear();
    if (settings.search_backend != SearchBackend::Cpu) {
#ifdef AUTOROUTER_HAS_CUDA
        std::string error;
        if (auto gpu = CreateCudaSearch(grid, settings, error)) return gpu;
        if (note) *note = "GPU search unavailable (" + error + "); using the CPU.";
#else
        if (note && settings.search_backend == SearchBackend::Cuda) {
            *note = "This build has no CUDA support; using the CPU.";
        }
#endif
    }
    return std::make_unique<AStarSearch>(grid, settings);
}

bool CudaSearchAvailable(std::string* description)
{
#ifdef AUTOROUTER_HAS_CUDA
    std::string text;
    const bool ok = QueryCudaDevice(text);
    if (description) *description = text;
    return ok;
#else
    if (description) *description = "built without CUDA";
    return false;
#endif
}
