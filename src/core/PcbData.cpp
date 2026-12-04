#include "core/PcbData.h"
#include <algorithm>
#include <utility>

// --- PcbVia ---------------------------------------------------------------

LayerMask PcbVia::Layers() const
{
    LayerMask mask = 0;
    for (int l = startLayer; l <= endLayer && l < kMaxCopperLayers; ++l) {
        mask |= LayerBit(l);
    }
    return mask;
}

// --- PcbPad ---------------------------------------------------------------

double PcbPad::CornerRadius() const
{
    const double minSide = std::min(size.x, size.y);
    switch (shape) {
        case PadShape::Circle:
            return size.x * 0.5; // KiCad sizes circles by size.x alone
        case PadShape::Oval:
            return minSide * 0.5;
        case PadShape::RoundRect:
            return std::clamp(roundRectRatio, 0.0, 0.5) * minSide;
        default:
            return 0.0;
    }
}

std::vector<Vec2> PcbPad::GetPolygon(double inflate) const
{
    // Circles use size.x for both axes (KiCad ignores size.y for them).
    const Vec2 sz = (shape == PadShape::Circle) ? Vec2{size.x, size.x} : size;
    const double r = CornerRadius() + inflate;
    // Half extents of the inner rectangle whose corners carry the rounding.
    const double ix = std::max(0.0, sz.x * 0.5 - CornerRadius());
    const double iy = std::max(0.0, sz.y * 0.5 - CornerRadius());

    std::vector<Vec2> local;
    if (r <= 0.0) {
        local = {{-ix, -iy}, {ix, -iy}, {ix, iy}, {-ix, iy}};
    } else {
        // Quarter circles around each inner corner, walking around the pad.
        const Vec2 corners[4] = {{ix, iy}, {-ix, iy}, {-ix, -iy}, {ix, -iy}};
        const int stepsPerQuarter = std::max(1, static_cast<int>(std::ceil(90.0 / kArcStepDegrees)));
        for (int c = 0; c < 4; ++c) {
            for (int s = 0; s <= stepsPerQuarter; ++s) {
                const double a = DegToRad(90.0 * c + 90.0 * s / stepsPerQuarter);
                local.push_back(corners[c] + Vec2{r * std::cos(a), r * std::sin(a)});
            }
        }
    }

    std::vector<Vec2> poly;
    poly.reserve(local.size());
    for (const Vec2& p : local) {
        poly.push_back(pos + RotateKicad(p, rotation));
    }
    return poly;
}

bool PcbPad::Contains(Vec2 p, double inflate) const
{
    const Vec2 sz = (shape == PadShape::Circle) ? Vec2{size.x, size.x} : size;
    const double radius = CornerRadius();
    // Bring p into the pad's local, unrotated frame.
    const Vec2 local = RotateKicad(p - pos, -rotation);
    const double ix = std::max(0.0, sz.x * 0.5 - radius);
    const double iy = std::max(0.0, sz.y * 0.5 - radius);
    // Distance outside the inner rectangle, compared to the rounding radius.
    const double dx = std::max(0.0, std::abs(local.x) - ix);
    const double dy = std::max(0.0, std::abs(local.y) - iy);
    if (radius + inflate <= 0.0) {
        return dx <= 0.0 && dy <= 0.0;
    }
    return std::hypot(dx, dy) <= radius + inflate;
}

BBox PcbPad::GetBoundingBox() const
{
    BBox box;
    for (const Vec2& p : GetPolygon()) {
        box.Expand(p);
    }
    return box;
}

// --- PcbData --------------------------------------------------------------

PcbData::PcbData()
{
    Clear();
}

void PcbData::Clear()
{
    m_copperLayers = {"F.Cu", "B.Cu"};
    m_netClasses = {NetClass{"Default", DesignRules{}}};
    m_netClassOfNet.clear();
    m_nets.clear();
    m_netIndexByCode.clear();
    m_tracks.clear();
    m_reroutedNets.clear();
    m_vias.clear();
    m_pads.clear();
    m_zones.clear();
    m_outline.clear();
    m_outlineBox = BBox{};
    m_itemBox = BBox{};
}

int PcbData::AddNetClass(const NetClass& netClass)
{
    const int existing = FindNetClass(netClass.name);
    if (existing >= 0) {
        m_netClasses[existing].rules = netClass.rules;
        return existing;
    }
    m_netClasses.push_back(netClass);
    return static_cast<int>(m_netClasses.size()) - 1;
}

int PcbData::FindNetClass(const std::string& name) const
{
    for (size_t i = 0; i < m_netClasses.size(); ++i) {
        if (m_netClasses[i].name == name) return static_cast<int>(i);
    }
    return -1;
}

void PcbData::AssignNetClass(int netCode, int classIndex)
{
    if (classIndex <= 0 || classIndex >= static_cast<int>(m_netClasses.size())) {
        m_netClassOfNet.erase(netCode);
    } else {
        m_netClassOfNet[netCode] = classIndex;
    }
}

int PcbData::GetNetClassIndex(int netCode) const
{
    auto it = m_netClassOfNet.find(netCode);
    return it == m_netClassOfNet.end() ? 0 : it->second;
}

void PcbData::SetCopperLayers(std::vector<std::string> names)
{
    if (names.size() > static_cast<size_t>(kMaxCopperLayers)) {
        names.resize(kMaxCopperLayers);
    }
    m_copperLayers = std::move(names);
}

int PcbData::FindCopperLayer(const std::string& name) const
{
    auto it = std::find(m_copperLayers.begin(), m_copperLayers.end(), name);
    return it == m_copperLayers.end() ? -1 : static_cast<int>(it - m_copperLayers.begin());
}

LayerMask PcbData::GetAllCopperLayers() const
{
    const int n = GetCopperLayerCount();
    return n >= 32 ? ~LayerMask(0) : (LayerBit(n) - 1);
}

void PcbData::AddNet(int code, const std::string& name)
{
    auto it = m_netIndexByCode.find(code);
    if (it != m_netIndexByCode.end()) {
        m_nets[it->second].name = name;
        return;
    }
    m_netIndexByCode[code] = m_nets.size();
    m_nets.push_back({code, name});
}

const PcbNet* PcbData::FindNet(int code) const
{
    auto it = m_netIndexByCode.find(code);
    return it == m_netIndexByCode.end() ? nullptr : &m_nets[it->second];
}

int PcbData::FindNetCode(const std::string& name) const
{
    for (const auto& net : m_nets) {
        if (net.name == name) {
            return net.code;
        }
    }
    return -1;
}

std::string PcbData::GetNetName(int code) const
{
    const PcbNet* net = FindNet(code);
    return net ? net->name : std::string();
}

std::vector<int> PcbData::GetRoutableNetCodes() const
{
    std::unordered_map<int, int> padCount;
    for (const auto& pad : m_pads) {
        if (pad.netCode != kNoNet) {
            ++padCount[pad.netCode];
        }
    }
    std::vector<int> codes;
    for (const auto& net : m_nets) {
        auto it = padCount.find(net.code);
        if (net.code != kNoNet && it != padCount.end() && it->second >= 2) {
            codes.push_back(net.code);
        }
    }
    return codes;
}

void PcbData::AddTrack(const PcbTrack& track)
{
    m_tracks.push_back(track);
    m_itemBox.Expand(track.start, track.width * 0.5);
    m_itemBox.Expand(track.end, track.width * 0.5);
}

void PcbData::AddVia(const PcbVia& via)
{
    m_vias.push_back(via);
    m_itemBox.Expand(via.pos, via.diameter * 0.5);
}

void PcbData::AddPad(const PcbPad& pad)
{
    m_pads.push_back(pad);
    m_itemBox.Expand(pad.GetBoundingBox());
}

bool PadTouchesFill(const PcbPad& pad, const ZoneFill& fill)
{
    if (!IsOnLayer(pad.layers, fill.layer)) return false;
    const BBox padBox = pad.GetBoundingBox();
    if (padBox.maxX < fill.box.minX || fill.box.maxX < padBox.minX || padBox.maxY < fill.box.minY ||
        fill.box.maxY < padBox.minY) {
        return false;
    }
    const std::vector<Vec2> poly = pad.GetPolygon();
    for (const Vec2& p : poly) {
        if (PointInPolygon(p, fill.polygon)) return true;
    }
    constexpr double kTouch = 1e-3; // mm
    for (size_t i = 0, j = fill.polygon.size() - 1; i < fill.polygon.size(); j = i++) {
        const Vec2 a = fill.polygon[j], b = fill.polygon[i];
        if (std::max(a.x, b.x) < padBox.minX - kTouch || std::min(a.x, b.x) > padBox.maxX + kTouch ||
            std::max(a.y, b.y) < padBox.minY - kTouch || std::min(a.y, b.y) > padBox.maxY + kTouch) {
            continue;
        }
        if (DistanceSegmentToPolygon(a, b, poly) <= kTouch) return true;
    }
    return false;
}

void PcbData::AddZone(const PcbZone& zone)
{
    m_zones.push_back(zone);
    for (const Vec2& p : zone.outline) {
        m_itemBox.Expand(p);
    }
}

void PcbData::AddOutlineEdge(const PcbOutlineEdge& edge)
{
    m_outline.push_back(edge);
    m_outlineBox.Expand(edge.start);
    m_outlineBox.Expand(edge.end);
}

void PcbData::RemoveRouting(const std::vector<int>& netCodes)
{
    auto inSet = [&](int code) {
        return std::find(netCodes.begin(), netCodes.end(), code) != netCodes.end();
    };
    m_reroutedNets.insert(m_reroutedNets.end(), netCodes.begin(), netCodes.end());
    std::sort(m_reroutedNets.begin(), m_reroutedNets.end());
    m_reroutedNets.erase(std::unique(m_reroutedNets.begin(), m_reroutedNets.end()), m_reroutedNets.end());
    m_tracks.erase(std::remove_if(m_tracks.begin(), m_tracks.end(),
                                  [&](const PcbTrack& t) { return inSet(t.netCode); }),
                   m_tracks.end());
    m_vias.erase(std::remove_if(m_vias.begin(), m_vias.end(),
                                [&](const PcbVia& v) { return inSet(v.netCode); }),
                 m_vias.end());

    // Recompute the item bounds from what remains.
    m_itemBox = BBox{};
    for (const auto& t : m_tracks) {
        m_itemBox.Expand(t.start, t.width * 0.5);
        m_itemBox.Expand(t.end, t.width * 0.5);
    }
    for (const auto& v : m_vias) m_itemBox.Expand(v.pos, v.diameter * 0.5);
    for (const auto& p : m_pads) m_itemBox.Expand(p.GetBoundingBox());
    for (const auto& z : m_zones) {
        for (const Vec2& p : z.outline) m_itemBox.Expand(p);
    }
}

BBox PcbData::GetBoundingBox() const
{
    BBox box = m_itemBox;
    box.Expand(m_outlineBox);
    return box;
}
