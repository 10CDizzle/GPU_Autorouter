#ifndef CORE_GRID_ROUTER_H
#define CORE_GRID_ROUTER_H

// Negotiated-congestion ("PathFinder") router on a RoutingGrid.
//
// Each net is routed as a tree: starting from one pad, repeatedly search from
// everything connected so far to the nearest unconnected pad. Every routed
// net claims a keep-out area around its tracks and vias ("halo"). In the
// negotiated passes other nets may still enter a halo at a price that grows
// each pass, plus a history cost on cells that were contested before; nets
// whose paths sit in another net's halo are ripped up and rerouted. Nets still
// in conflict after the last pass are rerouted once more treating all halos as
// hard obstacles, so the emitted copper never violates the clearance.

#include "core/PathSearch.h"
#include "core/RoutingGrid.h"
#include "core/RoutingTypes.h"
#include <memory>
#include <unordered_map>
#include <vector>

class CopperIndex;
class PcbData;

class GridRouter {
public:
    GridRouter(PcbData& board, const RoutingSettings& settings);

    /**
     * Routes the given nets and adds the resulting tracks and vias to the
     * board (flagged `autorouted`). Existing copper is treated as fixed.
     */
    RoutingResult Run(const std::vector<int>& netCodes);

private:
    /**
     * Off-grid connection from a hemmed-in pad to a free grid cell: pad centre,
     * then straight out along a pad axis, then to the cell centre.
     */
    struct EscapeStub {
        std::vector<Vec2> points;
        int layer = 0;
        uint32_t terminal = 0;       // the grid cell the router connects to
        std::vector<uint32_t> cells; // cells under the stub, for keep-outs
    };

    struct NetJob {
        int code = 0;
        std::unordered_map<uint32_t, EscapeStub> escapes; // terminal cell -> stub
        std::vector<EscapeStub> usedStubs;
        std::vector<std::vector<uint32_t>> terminals; // per pad: cells to connect to
        std::vector<Vec2> padCenters;
        std::vector<char> unreachable;                // per pad: proven unreachable from the root (fixed obstacles)
        double span = 0.0;                            // half-perimeter of pad bounding box
        BBox terminalBox;                             // bounding box of all terminal cell centres
        std::vector<std::vector<uint32_t>> paths;     // routed connections
        int ruleSet = 0;                              // index into m_grid's rule sets
        NetRules rules;
        std::vector<std::vector<uint32_t>> halo;      // per rule set: cells counted in m_usage[k]
        std::vector<std::vector<uint32_t>> viaHalo;   // per rule set: cells counted in m_viaUsage[k]
        bool complete = false;
    };

    void PrepareJobs(const std::vector<int>& netCodes);
    /** True if the pad's own cells cannot reach open space (fixed obstacles only). */
    bool IsHemmedIn(int rs, int net, const std::vector<uint32_t>& cells) const;
    void AddEscapes(const PcbPad& pad, const CopperIndex& copper, NetJob& job, std::vector<uint32_t>& terminals);
    void UseStubAt(NetJob& job, uint32_t cell);
    /** A net being connected pad by pad, one or more pads per step. */
    struct NetSearch {
        NetJob* job = nullptr;
        bool strict = false;
        std::vector<char> connected, failed;
        std::vector<uint32_t> tree;            // cells of everything connected so far
        size_t root = 0;                       // first pad
        SearchCosts costs;                     // the net's costs (no window)
        std::vector<size_t> targets;           // pads searched for in this step, nearest first
        std::vector<SearchCosts> targetCosts;  // their costs (strict: with a window)
    };
    /** Starts routing a net (dropping its old paths). False if there is nothing to search. */
    bool BeginNet(NetSearch& state, NetJob& job, bool strict);
    /**
     * Picks up to `width` pads to search for next (nearest to the connected
     * ones first) and sets up their searches. False when the net is finished.
     */
    bool NextTargets(NetSearch& state, size_t width);
    /** Applies the results of a step's searches (one request per target). */
    void FinishSearches(NetSearch& state, SearchRequest* requests, double searchMs);
    /** Length of a path along its cell centres (mm). */
    double PathLength(const std::vector<uint32_t>& path) const;
    /**
     * Routes the nets together: each step searches for one or more pads of
     * every unfinished net, all in one PathSearch::FindPaths batch.
     */
    void RouteNets(const std::vector<NetJob*>& jobs, bool strict);
    /**
     * Takes up to the back end's batch size of nets from the front of
     * `pending` whose areas do not overlap (strict: whose search windows plus
     * keep-outs cannot touch, so they cannot affect each other at all).
     */
    std::vector<NetJob*> TakeBatch(std::vector<NetJob*>& pending, bool strict) const;
    BBox BatchArea(const NetJob& job, bool strict) const;
    void RipUp(NetJob& job);
    void ClaimHalo(NetJob& job);
    /** Cells where the net's paths sit inside another net's halo. */
    std::vector<uint32_t> ConflictCells(const NetJob& job) const;
    bool IsViaCell(const std::vector<uint32_t>& path, size_t i) const;
    void Emit(const NetJob& job, RoutingResult& result);
    void Report(const std::string& message) const;
    bool Cancelled() const;

    PcbData& m_board;
    RoutingSettings m_settings;
    RoutingStats m_stats;
    RoutingGrid m_grid;
    std::unique_ptr<PathSearch> m_search;
    std::vector<NetJob> m_jobs;

    // Per rule set k: where routed nets forbid track centrelines (3D) and via
    // centres (2D) of nets routed with rule set k.
    std::vector<std::vector<uint16_t>> m_usage;
    std::vector<std::vector<uint16_t>> m_viaUsage;
    std::vector<float> m_history;
    float m_presentFactor = 0.5f;

    std::vector<uint32_t> m_haloStamp;   // 3D dedupe while claiming
    std::vector<uint32_t> m_planarStamp; // 2D dedupe while claiming
    uint32_t m_haloGeneration = 0;
    // Keep-out disks in cells, indexed [own rule set][other rule set]. Radii are
    // centre-to-centre distances using the larger of the two clearances.
    using Disk = std::vector<std::pair<int, int>>;
    std::vector<std::vector<Disk>> m_trackHalo;     // track -> other track centrelines
    std::vector<std::vector<Disk>> m_viaHalo;       // via -> other track centrelines (all layers)
    std::vector<std::vector<Disk>> m_trackViaBlock; // track -> other via centres
    std::vector<std::vector<Disk>> m_viaViaBlock;   // via -> other via centres
    double m_maxClearance = 0.0;                    // largest clearance of any net (for escape checks)
    double m_maxHaloRadius = 0.0;                   // largest keep-out disk radius (mm)
};

#endif // CORE_GRID_ROUTER_H
