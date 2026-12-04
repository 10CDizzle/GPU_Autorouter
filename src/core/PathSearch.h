#ifndef CORE_PATH_SEARCH_H
#define CORE_PATH_SEARCH_H

// Shortest-path search over a RoutingGrid. PathSearch is the interface the
// negotiated-congestion router talks to; AStarSearch is the CPU back end and
// CudaSearch (core/CudaSearch.h, CUDA builds only) the GPU one.

#include "core/RoutingGrid.h"
#include <array>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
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

/** One search of a batch (see PathSearch::FindPaths). */
struct SearchRequest {
    int net = 0;
    const std::vector<uint32_t>* sources = nullptr;
    const std::vector<uint32_t>* targets = nullptr;
    SearchCosts costs;
    // Results.
    bool found = false;
    std::vector<uint32_t> path;
    uint64_t expansions = 0;
};

class PathSearch {
public:
    virtual ~PathSearch() = default;

    /** Short name of the back end for reports ("cpu", "cuda"). */
    virtual const char* Name() const = 0;

    /**
     * Finds a cheapest route for `net` from any source cell to any target cell.
     * @param path receives the cells from a source to a target (inclusive).
     *        Consecutive cells differing only in layer form a via.
     */
    virtual bool FindPath(int net, const std::vector<uint32_t>& sources,
                          const std::vector<uint32_t>& targets, const SearchCosts& costs,
                          std::vector<uint32_t>& path) = 0;

    /**
     * Runs independent searches against the same congestion state (the maps
     * are not changed in between). The GPU runs them concurrently; the default
     * runs them one after another.
     */
    virtual void FindPaths(std::vector<SearchRequest>& requests)
    {
        for (SearchRequest& r : requests) {
            const uint64_t before = Expansions();
            r.found = FindPath(r.net, *r.sources, *r.targets, r.costs, r.path);
            r.expansions = Expansions() - before;
        }
    }

    /** How many searches FindPaths runs at once; 1 if batching gains nothing. */
    virtual int BatchSize() const { return 1; }

    /**
     * The router changed the usage counts of these cells (3D) and via sites
     * (2D) of rule set `ruleSet`. Back ends that keep their own copy of the
     * maps (the GPU) re-read those entries before the next search.
     */
    virtual void CongestionChanged(int /*ruleSet*/, const std::vector<uint32_t>& /*cells*/,
                                   const std::vector<uint32_t>& /*viaCells*/)
    {
    }

    /** The router changed the history costs (anywhere). */
    virtual void HistoryChanged() {}

    /** Total node expansions since construction (for diagnostics). */
    virtual uint64_t Expansions() const { return 0; }

    /** Strict searches rejected by the enclosure probe without a full search. */
    virtual uint64_t ProbeRejections() const { return 0; }
};

/**
 * Extra keep-out (as a fraction of the grid pitch) added around routed copper
 * so that straight segments between cell centres, not just the centres
 * themselves, keep the clearance.
 */
constexpr double kDynamicMarginPitches = 0.5;

/**
 * Cost multiplier per copper layer and step direction for the
 * preferred-direction option (all 1 when it is off). Step directions are in
 * circular order: +x, +x+y, +y, -x+y, -x, -x-y, -y, +x-y (grid y points down).
 */
std::vector<std::array<float, 8>> DirectionFactors(const RoutingGrid& grid, const RoutingSettings& settings);

/** Offsets (dx, dy) of all cells whose centres lie strictly within `radius` mm. */
std::vector<std::pair<int, int>> DiskOffsets(double radius, double pitch);

class AStarSearch : public PathSearch {
public:
    AStarSearch(const RoutingGrid& grid, const RoutingSettings& settings);

    const char* Name() const override { return "cpu"; }
    bool FindPath(int net, const std::vector<uint32_t>& sources, const std::vector<uint32_t>& targets,
                  const SearchCosts& costs, std::vector<uint32_t>& path) override;
    uint64_t Expansions() const override { return m_expansions; }
    uint64_t ProbeRejections() const override { return m_probeRejections; }

    /**
     * Strict mode only: cheap bounded floods from both ends. True if they prove
     * that no strict path exists (one end is walled in); counted as a probe
     * rejection. False means "unknown" - run the search.
     */
    bool ProvenUnreachable(int net, const std::vector<uint32_t>& sources, const std::vector<uint32_t>& targets,
                           const SearchCosts& costs);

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

/**
 * The search back end for `settings.search_backend`. Falls back to the CPU
 * (and says why in `note`) if the GPU back end was requested but this build
 * has no CUDA support or no usable device.
 */
std::unique_ptr<PathSearch> CreatePathSearch(const RoutingGrid& grid, const RoutingSettings& settings,
                                             std::string* note = nullptr);

/** True if this build includes the CUDA back end and a CUDA device is usable; `description` names it. */
bool CudaSearchAvailable(std::string* description = nullptr);

#endif // CORE_PATH_SEARCH_H
