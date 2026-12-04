#ifndef CORE_ROUTING_TYPES_H
#define CORE_ROUTING_TYPES_H

#include "core/PcbData.h"
#include <functional>
#include <string>
#include <vector>

struct RoutingSettings {
    /** Rip-up-and-reroute iterations of the negotiated-congestion loop. */
    int routing_passes = 10;

    // Design rules (millimetres). Applied uniformly to every routed net.
    double grid_pitch = 0.1;
    double track_width = 0.2;
    double clearance = 0.15;
    double via_diameter = 0.6;
    double via_drill = 0.3;

    /** Extra cost of a via, expressed as millimetres of track. */
    double via_cost = 1.0;

    /** Copper layers the router may use (bit i = layer i). */
    LayerMask allowed_layers = ~LayerMask(0);

    /**
     * Remove the existing tracks and vias of the nets being routed first, so
     * they are routed from scratch. (Routing around kept pre-routes is not
     * supported yet.)
     */
    bool remove_existing_routing = true;

    /** Optional progress reporting. */
    std::function<void(const std::string&)> progress_callback;

    /** Optional cancellation, polled between nets. */
    std::function<bool()> cancel_requested;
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
};

#endif // CORE_ROUTING_TYPES_H
