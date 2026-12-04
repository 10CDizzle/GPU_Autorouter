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
        // Terminal groups: a pad, or pads already joined by the net's kept
        // tracks and vias (RoutingSettings::remove_existing_routing off) or by
        // its pour islands (copper pours on). Connecting the groups connects the net.
        std::vector<std::vector<uint32_t>> terminals; // per group: cells to connect to (pads, kept copper, islands)
        std::vector<Vec2> padCenters;                 // per group: its first pad
        std::vector<std::vector<Vec2>> groupPads;     // per group: all its pads' centres
        std::vector<std::vector<uint32_t>> sourceCells; // pour nets, per group: its pads' cells (searches start there)
        bool hasPours = false;                        // some group includes pour islands
        std::vector<const ZoneFill*> pourFills;       // this net's pour islands as filled in the file
        std::vector<std::vector<uint32_t>> padTerminals; // per pad: its cells (incl. escape cells)
        std::vector<std::vector<uint32_t>> keptCopper; // per piece of kept tracks / vias that joins pads: its cells
        std::vector<std::vector<size_t>> keptPads;     // ... and its pads (indices into padTerminals)
        std::vector<Vec2> padPositions;               // per pad
        std::vector<char> unreachable;                // per group: proven unreachable from the root (fixed obstacles)
        std::vector<uint32_t> lastExpansions;         // per group: expansions of its last search (target bounds)
        double span = 0.0;                            // half-perimeter of pad bounding box
        BBox terminalBox;                             // bounding box of all terminal cell centres
        std::vector<std::vector<uint32_t>> paths;     // routed connections
        // Pour nets: where the pour itself joins pads to the rest of the net.
        // Claimed like tracks (others must negotiate to cut them), never emitted.
        std::vector<std::vector<uint32_t>> corridors;
        int ruleSet = 0;                              // index into m_grid's rule sets
        NetRules rules;
        std::vector<std::vector<uint32_t>> halo;      // per rule set: cells counted in m_usage[k]
        std::vector<std::vector<uint32_t>> viaHalo;   // per rule set: cells counted in m_viaUsage[k]
        bool complete = false;
        // Batch selection: coarse tiles around its route (or its pads' spanning tree).
        std::vector<uint32_t> footprint;
        bool footprintStale = true;
        bool solo = false; // route alone next: it was first in a batch and still sent back
        int windowGrowth = 0; // negotiated windows are 2^windowGrowth times wider (a path reached the edge)
    };
    /** A net's routing before a batch rips it up, to restore if the batch sends it back. */
    struct SavedRoute {
        std::vector<std::vector<uint32_t>> paths, corridors, halo, viaHalo;
        std::vector<EscapeStub> usedStubs;
        bool complete = false;
    };

    void PrepareJobs(const std::vector<int>& netCodes);
    /** Fills job.terminals etc.: one group per pad, merged where pads share kept copper or a pour island. */
    void BuildTerminalGroups(NetJob& job, const std::vector<const PcbPad*>& pads,
                             std::vector<std::vector<uint32_t>>& padTerminals);
    /** True if the pad's own cells cannot reach open space (fixed obstacles only). */
    bool IsHemmedIn(int rs, int net, const std::vector<uint32_t>& cells) const;
    void AddEscapes(const PcbPad& pad, const CopperIndex& copper, NetJob& job, std::vector<uint32_t>& terminals);
    void UseStubAt(NetJob& job, uint32_t cell);
    /** A net being connected pad by pad, one or more pads per step. */
    struct NetSearch {
        NetJob* job = nullptr;
        bool strict = false;
        std::vector<char> connected, failed;
        std::vector<char> unwindowed;          // negotiated: a windowed search for this pad failed, search everywhere
        bool windowGrown = false;              // job.windowGrowth already raised in this route
        std::vector<uint32_t> tree;            // cells of everything connected so far
        size_t root = 0;                       // first pad
        SearchCosts costs;                     // the net's costs (no window)
        std::vector<size_t> targets;           // pads searched for in this step, nearest first
        std::vector<SearchCosts> targetCosts;  // their costs (strict: with a window)
        std::vector<const std::vector<uint32_t>*> targetFrom, targetTo; // their search sources and goals
        // Big nets with spare search slots: the pads are split into clusters
        // that grow trees of their own at the same time (one search each per
        // step), then the clusters are joined to the root's one by one.
        // In between, clusters may merge in rounds (each with its nearest).
        enum class Phase { Tree, Clusters, Merge, Join } phase = Phase::Tree;
        std::vector<int> unitOf;                     // per group: its cluster / unit (-1: in `tree`)
        std::vector<std::vector<uint32_t>> unitTree; // per cluster / unit: its copper and pads
        std::vector<std::vector<size_t>> unitGroups; // per cluster / unit: its groups
        std::vector<char> unitDone;                  // Clusters: grown; Merge: stuck; Join: joined or failed
        std::vector<int> unitParent;                 // Merge: union-find over clusters
        std::vector<int> targetUnit;                 // per target: its cluster / unit
        std::vector<int> targetPeer;                 // Merge: per target, the cluster searched for
    };
    int FindUnit(NetSearch& state, int c) const;
    /**
     * Starts routing a net (dropping its old paths). `slots`: searches the net
     * may run per step. False if there is nothing to search.
     */
    bool BeginNet(NetSearch& state, NetJob& job, bool strict, size_t slots);
    /** Splits a big net's groups into clusters (k-means on their pads). */
    void BeginClusters(NetSearch& state, size_t clusters);
    /** Clusters grown: from here on, join them (and pads they could not reach) to the root's tree. */
    void BeginJoin(NetSearch& state);
    /** A target's search costs: strict searches get a window around `next` and the nearest of `from`. */
    SearchCosts TargetCosts(const NetSearch& state, size_t next, const std::vector<size_t>& from) const;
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
     * Pours give way to new copper when refilled. Recomputes each pour net's
     * islands without everything other nets added and reroutes (strictly) the
     * pour nets they no longer connect, until nothing changes.
     */
    void RepairPours();
    /** Traces the corridors through a pour net's surviving islands that join its pads. */
    void BuildPourCorridors(NetJob& job);
    /** After routing a net: its corridors (pour nets), then its keep-outs. */
    void Settle(NetJob& job)
    {
        BuildPourCorridors(job);
        ClaimHalo(job);
    }
    /** Regroups a pour net's pads by the islands that survive the other nets' routing. */
    void RegroupByLivePours(NetJob& job);
    /** True if the net's pads are not all connected through its paths and surviving islands. */
    bool PourNetSplit(const NetJob& job) const;
    /**
     * Cells of the net's pour islands that survive a refill around the other
     * nets' routing (their keep-out halos), as a per-cell mask.
     */
    std::vector<uint8_t> LivePourCells(const NetJob& job) const;
    /**
     * Groups the net's pads by what connects them on the grid: live pour
     * cells, and (if `withPaths`) the net's routed paths and stubs. Returns
     * the group of each pad (pads without cells get their own).
     */
    std::vector<size_t> ConnectedPadGroups(const NetJob& job, const std::vector<uint8_t>& live, bool withPaths,
                                           std::vector<int32_t>* cellGroup = nullptr) const;
    /** Shortest distance between the pads of two terminal groups. */
    static double GroupDistance(const NetJob& job, size_t a, size_t b);

    /**
     * Routes the nets together: each step searches for one or more pads of
     * every unfinished net, all in one PathSearch::FindPaths batch.
     */
    void RouteNets(const std::vector<NetJob*>& jobs, bool strict);
    /**
     * Takes up to the back end's batch size of nets from the front of
     * `pending` whose areas do not overlap (strict: whose search windows plus
     * keep-outs cannot touch). Experiment (AUTOROUTER_BATCH_VALIDATE=1):
     * validated batches, of nets whose footprints (coarse tiles around their
     * current route, or their pads' spanning tree) do not touch; SettleBatch
     * then checks them exactly. Measured no faster, so off.
     */
    std::vector<NetJob*> TakeBatch(std::vector<NetJob*>& pending, bool strict);
    BBox BatchArea(const NetJob& job, bool strict) const;
    void UpdateFootprint(NetJob& job, bool strict);
    /** Rips up the batch's nets (and regroups pour nets), returning their old routing. */
    std::vector<SavedRoute> RipUpBatch(const std::vector<NetJob*>& batch, bool regroup);
    /**
     * Claims the keep-outs of a routed batch in order. With validated batches
     * each net's paths are checked against what it would have seen routed
     * alone at its turn: the new keep-outs of the nets accepted before it and
     * the old ones of the rest. Where those reach a cell its paths use, the net
     * gets its old routing back and is returned, to be routed again. The others
     * are exactly as if routed one after the other.
     */
    std::vector<NetJob*> SettleBatch(const std::vector<NetJob*>& batch, std::vector<SavedRoute>& saved);
    /** The congestion a net's searches read along its paths (usage per cell, via usage per via). */
    std::vector<uint16_t> PathCongestion(const NetJob& job) const;
    /** Adds (+1) or removes (-1) a saved route's keep-out counts. */
    void CountHalo(const SavedRoute& route, int delta);
    bool ValidateBatches() const;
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
    // Diagnostics (AUTOROUTER_PASS_STATS=1): per decade of search size, searches
    // and expansions (found / failed), and the critical path, for the current pass.
    struct SizeBucket { long long found = 0, failed = 0, foundExp = 0, failedExp = 0, critical = 0; };
    std::array<SizeBucket, 8> m_passBuckets{};
    // Per request of a step: its target bound's box map (TargetBound).
    std::vector<std::vector<float>> m_boundMaps;
    void ReportPassStats(const std::string& label);
    void LogSearch(const SearchRequest& request) const;

    std::vector<uint32_t> m_haloStamp;   // 3D dedupe while claiming
    std::vector<uint32_t> m_planarStamp; // 2D dedupe while claiming
    uint32_t m_haloGeneration = 0;
    // Batch footprints: square tiles of m_tileCells cells.
    int m_tileCells = 0, m_tilesX = 0, m_tilesY = 0;
    std::vector<uint32_t> m_tileStamp;
    uint32_t m_tileGeneration = 0;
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
