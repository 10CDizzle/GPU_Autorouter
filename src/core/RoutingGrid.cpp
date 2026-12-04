#include "core/RoutingGrid.h"
#include <algorithm>
#include <cmath>

namespace {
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

void RoutingGrid::MarkTrack(int layer, int x, int y, int net)
{
    int32_t& cell = m_trackOwner[Index(x, y, layer)];
    if (net == kBlocked || (cell != kFree && cell != net)) {
        cell = kBlocked;
    } else {
        cell = net;
    }
}

void RoutingGrid::MarkVia(int x, int y, int net)
{
    int32_t& cell = m_viaOwner[PlanarIndex(x, y)];
    if (net == kBlocked || (cell != kFree && cell != net)) {
        cell = kBlocked;
    } else {
        cell = net;
    }
}

void RoutingGrid::NearestCell(Vec2 p, int& x, int& y) const
{
    x = std::clamp(static_cast<int>(std::lround((p.x - m_origin.x) / m_pitch)), 0, m_nx - 1);
    y = std::clamp(static_cast<int>(std::lround((p.y - m_origin.y) / m_pitch)), 0, m_ny - 1);
}

bool RoutingGrid::Build(const PcbData& board, const RoutingSettings& settings, std::string& error)
{
    if (settings.grid_pitch <= 0.0 || settings.track_width <= 0.0 || settings.clearance < 0.0 ||
        settings.via_diameter <= 0.0) {
        error = "Invalid routing settings (pitch, track width and via size must be positive).";
        return false;
    }
    m_pitch = settings.grid_pitch;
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
    if (CellCount() > kMaxCells) {
        error = "Routing grid would have " + std::to_string(CellCount()) +
                " cells; increase the grid pitch.";
        return false;
    }

    m_trackOwner.assign(CellCount(), kFree);
    m_padNet.assign(CellCount(), kFree);
    m_viaOwner.assign(static_cast<size_t>(m_nx) * m_ny, kFree);

    // A straight step between two legal cell centres can pass a corner up to
    // ~pitch^2 / (4 * grow) closer than either centre; a fifth of a pitch covers it.
    const double trackGrow = settings.clearance + settings.track_width * 0.5 + kFixedMarginPitches * m_pitch;
    const double viaGrow = settings.clearance + settings.via_diameter * 0.5;
    const double maxGrow = std::max(trackGrow, viaGrow);

    RasterizeOutline(board, settings);

    // Pads: copper grown for tracks and vias, plus the pad interior for its own net.
    for (const PcbPad& pad : board.GetPads()) {
        const int net = pad.netCode != kNoNet ? pad.netCode : kBlocked;
        BBox box = pad.GetBoundingBox();
        box.Inflate(maxGrow);
        std::vector<bool> interiorFound(m_nl, false);
        ForCellsIn(box, [&](int x, int y, Vec2 c) {
            const bool nearTrack = pad.Contains(c, trackGrow);
            if (pad.Contains(c, viaGrow)) MarkVia(x, y, net);
            if (!nearTrack) return;
            const bool inside = pad.Contains(c, 0.0);
            for (int l = 0; l < m_nl; ++l) {
                if (!IsOnLayer(pad.layers, l)) continue;
                MarkTrack(l, x, y, net);
                if (inside && pad.netCode != kNoNet) {
                    m_padNet[Index(x, y, l)] = pad.netCode;
                    interiorFound[l] = true;
                }
            }
        });
        // Pads smaller than a cell still need one reachable cell.
        if (pad.netCode != kNoNet) {
            int x = 0, y = 0;
            NearestCell(pad.pos, x, y);
            for (int l = 0; l < m_nl; ++l) {
                if (IsOnLayer(pad.layers, l) && !interiorFound[l]) m_padNet[Index(x, y, l)] = pad.netCode;
            }
        }
    }

    // Existing tracks (of nets not being re-routed).
    for (const PcbTrack& t : board.GetTracks()) {
        const int net = t.netCode != kNoNet ? t.netCode : kBlocked;
        const double half = t.width * 0.5;
        BBox box;
        box.Expand(t.start);
        box.Expand(t.end);
        box.Inflate(half + maxGrow);
        ForCellsIn(box, [&](int x, int y, Vec2 c) {
            const double d = DistancePointToSegment(c, t.start, t.end);
            if (d <= half + trackGrow) MarkTrack(t.layer, x, y, net);
            if (d <= half + viaGrow) MarkVia(x, y, net);
        });
    }

    // Existing vias.
    for (const PcbVia& v : board.GetVias()) {
        const int net = v.netCode != kNoNet ? v.netCode : kBlocked;
        const double r = v.diameter * 0.5;
        const LayerMask layers = v.Layers();
        BBox box;
        box.Expand(v.pos, r + maxGrow);
        ForCellsIn(box, [&](int x, int y, Vec2 c) {
            const double d = Distance(c, v.pos);
            if (d <= r + viaGrow) MarkVia(x, y, net);
            if (d > r + trackGrow) return;
            for (int l = 0; l < m_nl; ++l) {
                if (IsOnLayer(layers, l)) MarkTrack(l, x, y, net);
            }
        });
    }

    // Keepout areas. Ordinary copper pours are ignored: they are refilled
    // around tracks, and the router connects pads with tracks only.
    for (const PcbZone& zone : board.GetZones()) {
        if (!zone.isKeepout || zone.outline.size() < 3) continue;
        BBox box;
        for (const Vec2& p : zone.outline) box.Expand(p);
        box.Inflate(settings.via_diameter);
        ForCellsIn(box, [&](int x, int y, Vec2 c) {
            const bool inside = PointInPolygon(c, zone.outline);
            const double edge = inside ? 0.0 : DistanceToPolygonEdges(c, zone.outline);
            if (zone.keepoutTracks && edge <= settings.track_width * 0.5) {
                for (int l = 0; l < m_nl; ++l) {
                    if (IsOnLayer(zone.layers, l)) MarkTrack(l, x, y, kBlocked);
                }
            }
            if (zone.keepoutVias && edge <= settings.via_diameter * 0.5) MarkVia(x, y, kBlocked);
        });
    }
    return true;
}

void RoutingGrid::RasterizeOutline(const PcbData& board, const RoutingSettings& settings)
{
    const auto& edges = board.GetOutline();
    if (edges.empty()) return; // no outline: the whole grid is usable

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
                for (int l = 0; l < m_nl; ++l) MarkTrack(l, x, y, kBlocked);
                MarkVia(x, y, kBlocked);
            }
        }
    }

    // Keep copper a clearance away from the board edge.
    const double trackGrow = settings.clearance + settings.track_width * 0.5;
    const double viaGrow = settings.clearance + settings.via_diameter * 0.5;
    for (const auto& e : edges) {
        BBox box;
        box.Expand(e.start);
        box.Expand(e.end);
        box.Inflate(std::max(trackGrow, viaGrow));
        ForCellsIn(box, [&](int x, int y, Vec2 c) {
            const double d = DistancePointToSegment(c, e.start, e.end);
            if (d <= trackGrow) {
                for (int l = 0; l < m_nl; ++l) MarkTrack(l, x, y, kBlocked);
            }
            if (d <= viaGrow) MarkVia(x, y, kBlocked);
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
