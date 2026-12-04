#ifndef CORE_PATH_SEARCH_H
#define CORE_PATH_SEARCH_H

// Shortest-path search over a RoutingGrid. PathSearch is the interface the
// negotiated-congestion router talks to; AStarSearch is the CPU back end.
// A CUDA wavefront back end can implement the same interface later.

#include "core/RoutingGrid.h"
#include <array>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

/** Per-cell congestion state shared by all searches of one routing run. */
struct SearchCosts {
    const uint16_t* usage = nullptr;    // per cell: nets whose track keep-out covers it
    const uint16_t* viaUsage = nullptr; // per planar (x, y): nets that forbid a via centred there
    const float* history = nullptr;     // accumulated congestion history
    float presentFactor = 0.5f;      // weight of current congestion
    bool strict = false;             // if true, covered cells are impassable
    int ruleSet = 0;                 // which of the grid's rule sets the net is routed with
    // Search window in cells (inclusive); the default covers the whole grid.
    int windowX0 = 0, windowY0 = 0;
    int windowX1 = std::numeric_limits<int>::max(), windowY1 = std::numeric_limits<int>::max();
};

class PathSearch {
public:
    virtual ~PathSearch() = default;

    /**
     * Finds a cheapest route for `net` from any source cell to any target cell.
     * @param path receives the cells from a source to a target (inclusive).
     *        Consecutive cells differing only in layer form a via.
     */
    virtual bool FindPath(int net, const std::vector<uint32_t>& sources,
                          const std::vector<uint32_t>& targets, const SearchCosts& costs,
                          std::vector<uint32_t>& path) = 0;
};

/**
 * Extra keep-out (as a fraction of the grid pitch) added around routed copper
 * so that straight segments between cell centres, not just the centres
 * themselves, keep the clearance.
 */
constexpr double kDynamicMarginPitches = 0.5;

/** Offsets (dx, dy) of all cells whose centres lie strictly within `radius` mm. */
std::vector<std::pair<int, int>> DiskOffsets(double radius, double pitch);

class AStarSearch : public PathSearch {
public:
    AStarSearch(const RoutingGrid& grid, const RoutingSettings& settings);

    bool FindPath(int net, const std::vector<uint32_t>& sources, const std::vector<uint32_t>& targets,
                  const SearchCosts& costs, std::vector<uint32_t>& path) override;

    /** Total node expansions since construction (for diagnostics). */
    uint64_t Expansions() const { return m_expansions; }

    /** Strict searches rejected by the enclosure probe without a full search. */
    uint64_t ProbeRejections() const { return m_probeRejections; }

private:
    void NextGeneration();
    /**
     * Strict mode only: a bounded flood from `start` through cells the net may
     * use. Returns true if it proved `goal` unreachable (start is walled in);
     * false if it touched the goal or ran out of its cell budget.
     */
    bool RegionEnclosed(int net, const std::vector<uint32_t>& start, const std::vector<uint32_t>& goal,
                        const SearchCosts& costs);

    const RoutingGrid& m_grid;
    float m_viaCost;
    float m_bendCost;
    std::vector<std::array<float, 8>> m_directionFactor; // per layer, per step direction

    // Search scratch space, reset lazily with generation stamps.
    std::vector<float> m_g;
    std::vector<uint32_t> m_parent;
    std::vector<uint32_t> m_state;     // (generation << 1) | closed
    std::vector<uint32_t> m_goalStamp; // generation in which the cell is a goal
    uint32_t m_generation = 0;
    std::vector<std::pair<float, uint32_t>> m_heap;
    uint64_t m_expansions = 0;
    uint64_t m_probeRejections = 0;
    std::vector<uint32_t> m_probeQueue;
};

#endif // CORE_PATH_SEARCH_H
