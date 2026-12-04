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
 * The board's copper pours as a refill would leave them after routing: each
 * fill island stored in the file, minus everything autorouted of other nets
 * grown by the pair clearance (or the zone's, if larger) and half the zone's
 * minimum copper width, split into the pieces that remain connected.
 * Rasterised at `resolution` mm with its own geometry - independent of the
 * router's grid. (Copper that was already there is cut out of the stored fill.)
 */
class PourRefill {
public:
    PourRefill(const PcbData& board, const ClearanceOfNet& clearanceOf, double resolution = 0.05);
    ~PourRefill();
    PourRefill(const PourRefill&) = delete;
    PourRefill& operator=(const PourRefill&) = delete;

    /** Number of separate pour pieces after the refill (for reports and tests). */
    size_t PieceCount() const;

    struct Impl;
    const Impl& Data() const { return *m_impl; }

private:
    std::unique_ptr<Impl> m_impl;
};

/**
 * True if all pads of the net are joined into one piece by its tracks, vias
 * and overlapping pads, and - if `pours` is given - by the pieces of its
 * refilled pours. Without `pours`, copper zones are ignored. If `isolated`
 * is given it receives the pads outside the largest connected group.
 */
bool IsNetConnected(const PcbData& board, int netCode, std::vector<const PcbPad*>* isolated = nullptr,
                    const PourRefill* pours = nullptr);

/**
 * The connected pieces of a net's copper: its pads, tracks and vias that
 * touch (as IsNetConnected judges it; zones are ignored). Each item of the
 * net gets the number of its piece (0, 1, ...), so items with equal numbers
 * are already joined. Used by the router to keep pre-routed copper.
 */
struct NetCopperPieces {
    std::vector<std::pair<const PcbPad*, int>> pads;
    std::vector<std::pair<const PcbTrack*, int>> tracks;
    std::vector<std::pair<const PcbVia*, int>> vias;
    int count = 0;
};
NetCopperPieces ConnectedCopper(const PcbData& board, int netCode);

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
