#ifndef CORE_ROUTING_TYPES_H
#define CORE_ROUTING_TYPES_H

#include "core/PcbData.h"
#include <functional>
#include <string>
#include <vector>

/** The design rules one net is routed with. */
struct NetRules {
    double track_width = 0.2;
    double clearance = 0.15;
    double via_diameter = 0.6;
    double via_drill = 0.3;

    bool operator==(const NetRules& o) const
    {
        return track_width == o.track_width && clearance == o.clearance && via_diameter == o.via_diameter &&
               via_drill == o.via_drill;
    }
};

/** Which path search runs the routing searches. */
enum class SearchBackend {
    Cpu,  // A* on the CPU (reference)
    Cuda, // GPU wavefront search; falls back to the CPU if unavailable
    Auto, // the GPU if this build and machine have one, else the CPU
};

struct RoutingSettings {
    /** Rip-up-and-reroute iterations of the negotiated-congestion loop. */
    int routing_passes = 15;

    double grid_pitch = 0.1;

    // Rules for nets in the board's Default net class (millimetres).
    double track_width = 0.2;
    double clearance = 0.15;
    double via_diameter = 0.6;
    double via_drill = 0.3;

    /**
     * Nets in the board's other net classes use those classes' rules. When
     * false, every net uses the rules above.
     */
    bool use_net_classes = true;

    /**
     * Use the board's copper pours. Pours are refilled after routing, as in
     * KiCad: other nets route through them freely and the pour gives way. A
     * pour connects the pads of its net that end up on the same island, so
     * they need no tracks between them, and routes may end anywhere on it
     * (e.g. a via into a ground plane). After routing, the islands are
     * recomputed without everything new of other nets; pour nets they no
     * longer connect are rerouted. When false, pours are ignored entirely
     * (pour nets are joined with tracks; KiCad's refill still works).
     * Off by default: it saves 10-35% of the copper but, measured on the
     * sample boards, completes a few nets fewer on the dense ones.
     */
    bool use_copper_pours = false;

    /** Extra cost of a via, expressed as millimetres of track. */
    double via_cost = 1.0;

    /** Extra cost of each 45-degree change of direction (mm of track). Straightens routes. */
    double bend_cost = 0.2;

    /**
     * Give each layer a preferred direction (top horizontal, then alternating)
     * and make moves against it cost `wrong_way_factor` times as much.
     * Off by default: on the sample boards it added vias and lowered completion
     * (see tools/RouteBoard --no-directions experiments in the commit history).
     */
    bool preferred_directions = false;
    double wrong_way_factor = 1.5;

    /**
     * Back end for the path searches: the GPU when there is one. Results
     * differ between back ends (equal-cost ties); the CPU is deterministic.
     */
    SearchBackend search_backend = SearchBackend::Auto;

    /**
     * Experiments for back ends that run several searches at once (the GPU);
     * both are correct, neither was faster on the sample boards, so both are
     * off. Environment overrides: AUTOROUTER_CLUSTERS=N, AUTOROUTER_BATCH_VALIDATE=1.
     *
     * cluster_min_groups: nets with at least this many pads (pad groups)
     * grow in ~sqrt(n) clusters at once, which then merge (0 = off). 60%
     * fewer search steps on A64, but the removed steps were short ones, and
     * StickHub routed a net fewer.
     *
     * validate_batches: batches may hold nets that overlap; afterwards each
     * net's paths are checked against what routing one net after the other
     * would have given, and nets that fail are routed again. Batches grew
     * from 2.0 to 3.4 nets, but a step lasts as long as its longest search.
     */
    int cluster_min_groups = 0;
    bool validate_batches = false;

    /**
     * Target bounds (mm; 0 = off). Before a negotiated search, a small
     * backward search inside a box this far around the target pad finds the
     * cheapest way in from the box's edge; the search's estimate uses it, so
     * it no longer floods the board to prove that no detour avoids
     * congestion walling the pad in. Exact: the same cheapest paths. Only
     * pads whose last search was large get one.
     */
    double target_bound_mm = 2.0;

    /** Copper layers the router may use (bit i = layer i). */
    LayerMask allowed_layers = ~LayerMask(0);

    /**
     * Remove the existing tracks and vias of the nets being routed first, so
     * they are routed from scratch. When false they are kept as they are:
     * pads they already join count as connected, new routes may join them
     * anywhere, and other nets keep clear of them. Only the connections they
     * leave open are routed (RouteBoard --keep-routing).
     */
    bool remove_existing_routing = true;

    /** Optional progress reporting. */
    std::function<void(const std::string&)> progress_callback;

    /** Optional cancellation, polled between nets. */
    std::function<bool()> cancel_requested;
};

/** Where routing time and effort went (diagnostics for tuning and profiling). */
struct RoutingStats {
    double grid_ms = 0.0;        // building and rasterising the grid
    double prepare_ms = 0.0;     // terminals, escapes, ordering
    double negotiate_ms = 0.0;   // negotiated passes (searches + keep-out bookkeeping)
    double strict_ms = 0.0;      // final strict pass
    double emit_ms = 0.0;        // writing tracks and vias
    double search_ms = 0.0;      // inside PathSearch::FindPath (all passes)
    double halo_ms = 0.0;        // claiming and releasing keep-outs
    double bound_ms = 0.0;       // target bounds for the search heuristic (TargetBound)
    long long searches = 0;
    long long search_batches = 0; // PathSearch::FindPaths calls (searches / batches = average batch)
    long long net_batches = 0;      // batches of nets routed together (nets routed / batches = average batch)
    long long nets_routed = 0;      // nets routed in those batches, counting reroutes
    long long batch_rejections = 0; // nets sent back because a net of their batch reached their path
    long long failed_searches = 0;
    long long expansions = 0;        // node expansions in all searches
    long long critical_expansions = 0; // per search step, its largest search's expansions, summed (parallel time)
    long long failed_expansions = 0; // ...of which in searches that found no path
    double failed_search_ms = 0.0;
    long long strict_failed_searches = 0; // failed searches in the final strict pass
    double strict_failed_ms = 0.0;
    long long skipped_searches = 0;       // known-unreachable pads not searched again
    long long probe_rejections = 0;       // strict searches settled by the enclosure probe
};

struct RoutingResult {
    bool success = false;            // every requested net fully connected
    std::string message;             // human-readable summary or error
    double time_ms = 0.0;
    int nets_total = 0;              // nets requested
    int nets_routed = 0;             // nets fully connected
    double total_track_length = 0.0; // mm of new track
    int via_count = 0;               // new vias
    int passes_used = 0;
    std::vector<int> failed_nets;    // net codes that could not be completed
    RoutingStats stats;
};

/** Rules for a net: its net class's (if enabled and not Default), else the settings'. */
NetRules RulesForNet(const PcbData& board, const RoutingSettings& settings, int netCode);

#endif // CORE_ROUTING_TYPES_H
