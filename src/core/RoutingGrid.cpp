#include "core/RoutingGrid.h"
#include <algorithm>
#include <cmath>

namespace {
// A straight step between two legal cell centres can pass a corner up to
// ~pitch^2 / (4 * grow) closer than either centre; a fifth of a pitch covers it.
constexpr double kFixedMarginPitches = 0.2;
// Refuse grids above this many cells (about 1.5 GB of routing state).
constexpr size_t kMaxCells = 50'000'000;

double DistanceToPolygonEdges(Vec2 p, const std::vector<Vec2>& poly)
{
    double best = std::numeric_limits<double>::infinity();
    for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
        best = std::min(best, DistancePointToSegment(p, poly[j], poly[i]));
    }
    return best;
}
} // namespace

template <typename Fn>
void RoutingGrid::ForCellsIn(const BBox& box, Fn&& fn) const
{
    if (!box.IsValid()) return;
    const int x0 = std::max(0, static_cast<int>(std::ceil((box.minX - m_origin.x) / m_pitch)));
    const int y0 = std::max(0, static_cast<int>(std::ceil((box.minY - m_origin.y) / m_pitch)));
    const int x1 = std::min(m_nx - 1, static_cast<int>(std::floor((box.maxX - m_origin.x) / m_pitch)));
    const int y1 = std::min(m_ny - 1, static_cast<int>(std::floor((box.maxY - m_origin.y) / m_pitch)));
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            fn(x, y, CellCenter(x, y));
        }
    }
}

void RoutingGrid::MarkTrack(int rs, int layer, int x, int y, int net)
{
    int32_t& cell = m_trackOwner[rs][Index(x, y, layer)];
    cell = (net == kBlocked || (cell != kFree && cell != net)) ? kBlocked : net;
}

void RoutingGrid::ClosePadCell(int rs, uint32_t idx, int net)
{
    int32_t& pad = m_padNet[rs][idx];
    if (pad != net) pad = kFree;
}

void RoutingGrid::MarkVia(int rs, int x, int y, int net)
{
    int32_t& cell = m_viaOwner[rs][PlanarIndex(x, y)];
    cell = (net == kBlocked || (cell != kFree && cell != net)) ? kBlocked : net;
}

void RoutingGrid::NearestCell(Vec2 p, int& x, int& y) const
{
    x = std::clamp(static_cast<int>(std::lround((p.x - m_origin.x) / m_pitch)), 0, m_nx - 1);
    y = std::clamp(static_cast<int>(std::lround((p.y - m_origin.y) / m_pitch)), 0, m_ny - 1);
}

bool RoutingGrid::Build(const PcbData& board, const RoutingSettings& settings, const std::vector<NetRules>& ruleSets,
                        std::string& error)
{
    if (settings.grid_pitch <= 0.0) {
        error = "Invalid routing settings: the grid pitch must be positive.";
        return false;
    }
    if (ruleSets.empty()) {
        error = "No routing rules given.";
        return false;
    }
    for (const NetRules& r : ruleSets) {
        if (r.track_width <= 0.0 || r.clearance < 0.0 || r.via_diameter <= 0.0) {
            error = "Invalid routing rules (track width and via size must be positive).";
            return false;
        }
    }
    m_pitch = settings.grid_pitch;
    m_ruleSets = ruleSets;
    m_nl = board.GetCopperLayerCount();
    m_allowed = settings.allowed_layers & board.GetAllCopperLayers();
    if (m_allowed == 0) {
        error = "No copper layers are enabled for routing.";
        return false;
    }

    BBox area = board.GetOutlineBoundingBox();
    if (!area.IsValid()) area = board.GetBoundingBox();
    if (!area.IsValid()) {
        error = "The board is empty.";
        return false;
    }
    area.Inflate(2.0 * m_pitch);
    m_origin = {area.minX, area.minY};
    m_nx = static_cast<int>(std::ceil(area.Width() / m_pitch)) + 1;
    m_ny = static_cast<int>(std::ceil(area.Height() / m_pitch)) + 1;
    if (CellCount() * ruleSets.size() > kMaxCells) {
        error = "Routing grid would have " + std::to_string(CellCount()) + " cells x " +
                std::to_string(ruleSets.size()) + " rule sets; increase the grid pitch.";
        return false;
    }

    m_trackOwner.assign(ruleSets.size(), std::vector<int32_t>(CellCount(), kFree));
    m_viaOwner.assign(ruleSets.size(), std::vector<int32_t>(PlanarCount(), kFree));
    m_padNet.assign(1, std::vector<int32_t>(CellCount(), kFree));
    RasterizePadInteriors(board);
    m_padNet.resize(ruleSets.size(), m_padNet.front());
    for (int rs = 0; rs < RuleSetCount(); ++rs) RasterizeRuleSet(board, settings, rs);
    return true;
}

void RoutingGrid::RasterizePadInteriors(const PcbData& board)
{
    for (const PcbPad& pad : board.GetPads()) {
        if (pad.netCode == kNoNet) continue;
        std::vector<bool> found(m_nl, false);
        ForCellsIn(pad.GetBoundingBox(), [&](int x, int y, Vec2 c) {
            if (!pad.Contains(c, 0.0)) return;
            for (int l = 0; l < m_nl; ++l) {
                if (!IsOnLayer(pad.layers, l)) continue;
                m_padNet[0][Index(x, y, l)] = pad.netCode;
                found[l] = true;
            }
        });
        // Pads smaller than a cell still need one reachable cell.
        int x = 0, y = 0;
        NearestCell(pad.pos, x, y);
        for (int l = 0; l < m_nl; ++l) {
            if (IsOnLayer(pad.layers, l) && !found[l]) m_padNet[0][Index(x, y, l)] = pad.netCode;
        }
    }
}

void RoutingGrid::RasterizeRuleSet(const PcbData& board, const RoutingSettings& settings, int rs)
{
    const NetRules& rules = m_ruleSets[rs];
    const double margin = kFixedMarginPitches * m_pitch;
    // Distances from an obstacle of net `net` that a centreline / via centre must keep.
    auto pairClearance = [&](int net) {
        return net == kNoNet ? rules.clearance : std::max(rules.clearance, RulesForNet(board, settings, net).clearance);
    };
    auto trackGrow = [&](int net) { return pairClearance(net) + rules.track_width * 0.5 + margin; };
    auto viaGrow = [&](int net) { return pairClearance(net) + rules.via_diameter * 0.5; };

    RasterizeOutline(board, rs);

    for (const PcbPad& pad : board.GetPads()) {
        const int owner = pad.netCode != kNoNet ? pad.netCode : kBlocked;
        const double tGrow = trackGrow(pad.netCode), vGrow = viaGrow(pad.netCode);
        BBox box = pad.GetBoundingBox();
        box.Inflate(std::max(tGrow, vGrow));
        ForCellsIn(box, [&](int x, int y, Vec2 c) {
            if (pad.Contains(c, vGrow)) MarkVia(rs, x, y, owner);
            if (!pad.Contains(c, tGrow)) return;
            for (int l = 0; l < m_nl; ++l) {
                if (IsOnLayer(pad.layers, l)) MarkTrack(rs, l, x, y, owner);
            }
        });
    }

    // Existing tracks (of nets not being re-routed).
    for (const PcbTrack& t : board.GetTracks()) {
        const int owner = t.netCode != kNoNet ? t.netCode : kBlocked;
        const double half = t.width * 0.5, tGrow = trackGrow(t.netCode), vGrow = viaGrow(t.netCode);
        BBox box;
        box.Expand(t.start);
        box.Expand(t.end);
        box.Inflate(half + std::max(tGrow, vGrow));
        ForCellsIn(box, [&](int x, int y, Vec2 c) {
            const double d = DistancePointToSegment(c, t.start, t.end);
            if (d <= half + tGrow) {
                MarkTrack(rs, t.layer, x, y, owner);
                ClosePadCell(rs, Index(x, y, t.layer), owner);
            }
            if (d <= half + vGrow) MarkVia(rs, x, y, owner);
        });
    }

    // Existing vias.
    for (const PcbVia& v : board.GetVias()) {
        const int owner = v.netCode != kNoNet ? v.netCode : kBlocked;
        const double r = v.diameter * 0.5, tGrow = trackGrow(v.netCode), vGrow = viaGrow(v.netCode);
        const LayerMask layers = v.Layers();
        BBox box;
        box.Expand(v.pos, r + std::max(tGrow, vGrow));
        ForCellsIn(box, [&](int x, int y, Vec2 c) {
            const double d = Distance(c, v.pos);
            if (d <= r + vGrow) MarkVia(rs, x, y, owner);
            if (d > r + tGrow) return;
            for (int l = 0; l < m_nl; ++l) {
                if (!IsOnLayer(layers, l)) continue;
                MarkTrack(rs, l, x, y, owner);
                ClosePadCell(rs, Index(x, y, l), owner);
            }
        });
    }

    // Keepout areas. Copper pours are not obstacles: they are refilled around
    // new copper (GridRouter checks they still connect what they should).
    for (const PcbZone& zone : board.GetZones()) {
        if (!zone.isKeepout || zone.outline.size() < 3) continue;
        BBox box;
        for (const Vec2& p : zone.outline) box.Expand(p);
        box.Inflate(rules.via_diameter);
        ForCellsIn(box, [&](int x, int y, Vec2 c) {
            const bool inside = PointInPolygon(c, zone.outline);
            const double edge = inside ? 0.0 : DistanceToPolygonEdges(c, zone.outline);
            if (zone.keepoutTracks && edge <= rules.track_width * 0.5) {
                for (int l = 0; l < m_nl; ++l) {
                    if (IsOnLayer(zone.layers, l)) MarkTrack(rs, l, x, y, kBlocked);
                }
            }
            if (zone.keepoutVias && edge <= rules.via_diameter * 0.5) MarkVia(rs, x, y, kBlocked);
        });
    }
}

std::vector<uint32_t> RoutingGrid::FillCells(const ZoneFill& fill, int rs, int net, int stride) const
{
    std::vector<uint32_t> cells;
    const int layer = fill.layer;
    if (layer < 0 || layer >= m_nl || !IsLayerAllowed(layer)) return cells;
    stride = std::max(1, stride);
    // Inside cells, as a mask over the island's box, so edge cells can be found.
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    NearestCell({fill.box.minX, fill.box.minY}, x0, y0);
    NearestCell({fill.box.maxX, fill.box.maxY}, x1, y1);
    const int w = x1 - x0 + 3, h = y1 - y0 + 3; // one-cell border
    std::vector<char> inside(static_cast<size_t>(w) * h, 0);
    ForCellsInPolygon(fill.polygon, fill.box, [&](int x, int y) {
        if (x >= x0 - 1 && x <= x1 + 1 && y >= y0 - 1 && y <= y1 + 1) inside[(y - y0 + 1) * w + (x - x0 + 1)] = 1;
    });
    for (int y = y0 - 1; y <= y1 + 1; ++y) {
        for (int x = x0 - 1; x <= x1 + 1; ++x) {
            if (x < 0 || y < 0 || x >= m_nx || y >= m_ny || !inside[(y - y0 + 1) * w + (x - x0 + 1)]) continue;
            bool keep = (x % stride == 0 && y % stride == 0);
            if (!keep) { // edge cell: a 4-neighbour is outside the island
                const int mx = x - x0 + 1, my = y - y0 + 1;
                keep = !inside[my * w + mx - 1] || !inside[my * w + mx + 1] || !inside[(my - 1) * w + mx] ||
                       !inside[(my + 1) * w + mx];
            }
            const uint32_t cell = Index(x, y, layer);
            if (keep && TrackPassable(rs, net, cell)) cells.push_back(cell);
        }
    }
    return cells;
}

void RoutingGrid::RasterizeOutline(const PcbData& board, int rs)
{
    const auto& edges = board.GetOutline();
    if (edges.empty()) return; // no outline: the whole grid is usable
    const NetRules& rules = m_ruleSets[rs];

    // Cells outside the outline (even-odd rule per row) are blocked.
    std::vector<double> crossings;
    for (int y = 0; y < m_ny; ++y) {
        const double cy = m_origin.y + y * m_pitch;
        crossings.clear();
        for (const auto& e : edges) {
            if ((e.start.y > cy) != (e.end.y > cy)) {
                crossings.push_back(e.start.x + (cy - e.start.y) * (e.end.x - e.start.x) / (e.end.y - e.start.y));
            }
        }
        if (crossings.size() % 2 != 0) continue; // open outline: don't guess
        std::sort(crossings.begin(), crossings.end());
        size_t k = 0;
        bool inside = false;
        for (int x = 0; x < m_nx; ++x) {
            const double cx = m_origin.x + x * m_pitch;
            while (k < crossings.size() && crossings[k] <= cx) {
                inside = !inside;
                ++k;
            }
            if (!inside) {
                for (int l = 0; l < m_nl; ++l) MarkTrack(rs, l, x, y, kBlocked);
                MarkVia(rs, x, y, kBlocked);
            }
        }
    }

    // Keep copper a clearance away from the board edge.
    const double trackGrow = rules.clearance + rules.track_width * 0.5 + kFixedMarginPitches * m_pitch;
    const double viaGrow = rules.clearance + rules.via_diameter * 0.5;
    for (const auto& e : edges) {
        BBox box;
        box.Expand(e.start);
        box.Expand(e.end);
        box.Inflate(std::max(trackGrow, viaGrow));
        ForCellsIn(box, [&](int x, int y, Vec2 c) {
            const double d = DistancePointToSegment(c, e.start, e.end);
            if (d <= trackGrow) {
                for (int l = 0; l < m_nl; ++l) MarkTrack(rs, l, x, y, kBlocked);
            }
            if (d <= viaGrow) MarkVia(rs, x, y, kBlocked);
        });
    }
}

std::vector<uint32_t> RoutingGrid::TerminalCells(const PcbPad& pad) const
{
    std::vector<uint32_t> cells;
    if (pad.netCode == kNoNet) return cells;
    for (int l = 0; l < m_nl; ++l) {
        if (!IsOnLayer(pad.layers, l) || !IsLayerAllowed(l)) continue;
        const size_t before = cells.size();
        ForCellsIn(pad.GetBoundingBox(), [&](int x, int y, Vec2 c) {
            if (pad.Contains(c, 0.0)) cells.push_back(Index(x, y, l));
        });
        if (cells.size() == before) {
            int x = 0, y = 0;
            NearestCell(pad.pos, x, y);
            cells.push_back(Index(x, y, l));
        }
    }
    return cells;
}
