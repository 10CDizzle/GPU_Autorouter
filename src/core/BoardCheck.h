#ifndef CORE_BOARD_CHECK_H
#define CORE_BOARD_CHECK_H

// Geometric checks on routed boards, independent of the routing grid. Used by
// the tests to validate router output, and usable as a simple DRC.

#include "core/PcbData.h"
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct ClearanceViolation {
    Vec2 location;
    int layer = 0;
    int netA = kNoNet;   // the autorouted item's net
    int netB = kNoNet;   // the other item's net
    double gap = 0.0;    // copper-to-copper distance found
    double required = 0.0;
    /**
     * The routed track ends inside one of its own pads and the offender is a
     * neighbouring pad: the pad itself is too narrow for the track width.
     */
    bool atPadEntry = false;
    std::string description;
};

/** Clearance a net requires, e.g. from its net class. */
using ClearanceOfNet = std::function<double(int netCode)>;

/**
 * Checks every autorouted track and via against all copper of other nets
 * (pads, tracks, vias) on shared layers. A pair needs the larger of the two
 * nets' clearances; gaps smaller than that minus `tolerance` are reported.
 */
std::vector<ClearanceViolation> CheckRoutedClearances(const PcbData& board, const ClearanceOfNet& clearanceOf,
                                                      double tolerance = 0.005);

/** Same, with one clearance for every net. */
std::vector<ClearanceViolation> CheckRoutedClearances(const PcbData& board, double clearance,
                                                      double tolerance = 0.005);

/**
 * True if all pads of the net are joined into one piece by its tracks, vias
 * and overlapping pads. Copper zones are ignored. If `isolated` is given it
 * receives the pads outside the largest connected group.
 */
bool IsNetConnected(const PcbData& board, int netCode, std::vector<const PcbPad*>* isolated = nullptr);

/**
 * Spatial index over the copper of a board (pads, tracks, vias) for exact
 * clearance queries, e.g. by the router when it places off-grid pad escapes.
 */
class CopperIndex {
public:
    explicit CopperIndex(const PcbData& board);
    ~CopperIndex();

    /**
     * Smallest copper-to-copper gap between a capsule (segment a-b grown by
     * `radius`) on `layers` and copper of any net other than `net` (including
     * unconnected copper). Items further than `searchRadius` are ignored;
     * returns +infinity if none are near.
     */
    double GapToOtherNets(Vec2 a, Vec2 b, double radius, LayerMask layers, int net, double searchRadius) const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

#endif // CORE_BOARD_CHECK_H
