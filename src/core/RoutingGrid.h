#ifndef CORE_ROUTING_GRID_H
#define CORE_ROUTING_GRID_H

// A uniform 3D routing grid (x, y, copper layer) over the board, holding the
// fixed obstacles that never move during routing. Storage is flat arrays
// indexed by Index(x, y, layer) so the same data can be copied to a GPU.
//
// A cell answers "may the CENTRELINE of a track of net N pass through here?".
// That depends on N's track width and clearance, so the grid keeps one
// obstacle map per *rule set* (distinct NetRules among the routed nets):
// obstacles are grown by (pair clearance + track_width / 2) for tracks, and a
// 2D map per rule set is grown by (pair clearance + via_diameter / 2) for
// vias. The pair clearance is the larger of the two nets' clearances.

#include "core/PcbData.h"
#include "core/RoutingTypes.h"
#include <cstdint>
#include <string>
#include <vector>

class RoutingGrid {
public:
    /** Owner value of a cell no net may use (outline, keepout, unconnected copper, conflicts). */
    static constexpr int32_t kBlocked = -1;
    /** Owner value of a free cell. */
    static constexpr int32_t kFree = 0;

    /**
     * Builds the grid and rasterises every copper item, the board outline and
     * keepouts of `board` once per rule set. Returns false (with `error`) if
     * the grid would be unreasonably large.
     */
    bool Build(const PcbData& board, const RoutingSettings& settings, const std::vector<NetRules>& ruleSets,
               std::string& error);

    int Width() const { return m_nx; }
    int Height() const { return m_ny; }
    int Layers() const { return m_nl; }
    double Pitch() const { return m_pitch; }
    size_t CellCount() const { return static_cast<size_t>(m_nx) * m_ny * m_nl; }
    size_t PlanarCount() const { return static_cast<size_t>(m_nx) * m_ny; }
    int RuleSetCount() const { return static_cast<int>(m_ruleSets.size()); }
    const NetRules& RuleSet(int index) const { return m_ruleSets[index]; }
    LayerMask AllowedLayers() const { return m_allowed; }
    bool IsLayerAllowed(int layer) const { return IsOnLayer(m_allowed, layer); }

    uint32_t Index(int x, int y, int layer) const
    {
        return static_cast<uint32_t>((static_cast<size_t>(layer) * m_ny + y) * m_nx + x);
    }
    int XOf(uint32_t idx) const { return static_cast<int>(idx % m_nx); }
    int YOf(uint32_t idx) const { return static_cast<int>((idx / m_nx) % m_ny); }
    int LayerOf(uint32_t idx) const { return static_cast<int>(idx / (static_cast<size_t>(m_nx) * m_ny)); }
    uint32_t PlanarIndex(int x, int y) const { return static_cast<uint32_t>(y) * m_nx + x; }

    Vec2 CellCenter(int x, int y) const { return {m_origin.x + x * m_pitch, m_origin.y + y * m_pitch}; }
    /** Nearest cell to a board position, clamped to the grid. */
    void NearestCell(Vec2 p, int& x, int& y) const;

    /** May a track centreline of `net` (routed with rule set `rs`) occupy cell `idx`? (fixed obstacles only) */
    bool TrackPassable(int rs, int net, uint32_t idx) const
    {
        const int32_t owner = m_trackOwner[rs][idx];
        return owner == kFree || owner == net || m_padNet[idx] == net;
    }

    /** May a through via of `net` (rule set `rs`) be centred at (x, y)? (fixed obstacles only) */
    bool ViaAllowed(int rs, int net, int x, int y) const
    {
        const int32_t owner = m_viaOwner[rs][PlanarIndex(x, y)];
        return owner == kFree || owner == net;
    }

    /**
     * Cells on allowed layers where a route can connect to `pad`: cell centres
     * inside the pad, or the cell nearest its centre for pads smaller than a cell.
     */
    std::vector<uint32_t> TerminalCells(const PcbPad& pad) const;

    // Raw arrays, for search back ends (CPU now, GPU later).
    const std::vector<int32_t>& TrackOwner(int rs) const { return m_trackOwner[rs]; }
    const std::vector<int32_t>& ViaOwner(int rs) const { return m_viaOwner[rs]; }
    const std::vector<int32_t>& PadNet() const { return m_padNet; }

private:
    template <typename Fn>
    void ForCellsIn(const BBox& box, Fn&& fn) const;
    void MarkTrack(int rs, int layer, int x, int y, int net);
    void MarkVia(int rs, int x, int y, int net);
    void RasterizeRuleSet(const PcbData& board, const RoutingSettings& settings, int rs);
    void RasterizePadInteriors(const PcbData& board);
    void RasterizeOutline(const PcbData& board, int rs);

    int m_nx = 0, m_ny = 0, m_nl = 0;
    double m_pitch = 0.1;
    Vec2 m_origin;
    LayerMask m_allowed = 0;
    std::vector<NetRules> m_ruleSets;

    std::vector<std::vector<int32_t>> m_trackOwner; // per rule set: nx*ny*nl
    std::vector<std::vector<int32_t>> m_viaOwner;   // per rule set: nx*ny
    std::vector<int32_t> m_padNet;                  // nx*ny*nl: net of the pad whose copper contains the cell
};

#endif // CORE_ROUTING_GRID_H
