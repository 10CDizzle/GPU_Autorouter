#include "core/BoardCheck.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <unordered_map>

namespace {

/** A copper item reduced to a capsule (track, via) or a polygon (pad). */
struct CopperItem {
    enum class Kind { Track, Via, Pad } kind;
    int net = kNoNet;
    LayerMask layers = 0;
    Vec2 a, b;          // capsule axis (a == b for a via)
    double radius = 0.0;
    const PcbPad* pad = nullptr;
    const PcbTrack* track = nullptr;
    const PcbVia* via = nullptr;
    std::vector<Vec2> polygon;
    BBox box;
    bool autorouted = false;
};

std::vector<CopperItem> CollectCopper(const PcbData& board, int onlyNet = -1)
{
    std::vector<CopperItem> items;
    for (const auto& t : board.GetTracks()) {
        if (onlyNet >= 0 && t.netCode != onlyNet) continue;
        CopperItem item{CopperItem::Kind::Track};
        item.net = t.netCode;
        item.layers = LayerBit(t.layer);
        item.a = t.start;
        item.b = t.end;
        item.radius = t.width * 0.5;
        item.autorouted = t.autorouted;
        item.track = &t;
        item.box.Expand(t.start, item.radius);
        item.box.Expand(t.end, item.radius);
        items.push_back(std::move(item));
    }
    for (const auto& v : board.GetVias()) {
        if (onlyNet >= 0 && v.netCode != onlyNet) continue;
        CopperItem item{CopperItem::Kind::Via};
        item.net = v.netCode;
        item.layers = v.Layers();
        item.a = item.b = v.pos;
        item.radius = v.diameter * 0.5;
        item.autorouted = v.autorouted;
        item.via = &v;
        item.box.Expand(v.pos, item.radius);
        items.push_back(std::move(item));
    }
    for (const auto& p : board.GetPads()) {
        if (onlyNet >= 0 && p.netCode != onlyNet) continue;
        CopperItem item{CopperItem::Kind::Pad};
        item.net = p.netCode;
        item.layers = p.layers;
        item.pad = &p;
        item.polygon = p.GetPolygon();
        item.box = p.GetBoundingBox();
        items.push_back(std::move(item));
    }
    return items;
}

/** Copper-to-copper gap between two items (negative or zero when they touch). */
double Gap(const CopperItem& x, const CopperItem& y)
{
    const bool xPad = x.kind == CopperItem::Kind::Pad;
    const bool yPad = y.kind == CopperItem::Kind::Pad;
    if (!xPad && !yPad) {
        return DistanceSegmentToSegment(x.a, x.b, y.a, y.b) - x.radius - y.radius;
    }
    if (xPad && yPad) {
        // Pads may overlap (stacked pads, or pads deliberately merged in the design).
        for (const Vec2& p : x.polygon) {
            if (PointInPolygon(p, y.polygon)) return 0.0;
        }
        for (const Vec2& p : y.polygon) {
            if (PointInPolygon(p, x.polygon)) return 0.0;
        }
        double best = std::numeric_limits<double>::infinity();
        for (size_t i = 0, j = x.polygon.size() - 1; i < x.polygon.size(); j = i++) {
            best = std::min(best, DistanceSegmentToPolygon(x.polygon[j], x.polygon[i], y.polygon));
        }
        return best;
    }
    const CopperItem& capsule = xPad ? y : x;
    const CopperItem& pad = xPad ? x : y;
    return DistanceSegmentToPolygon(capsule.a, capsule.b, pad.polygon) - capsule.radius;
}

/** Uniform-grid spatial hash over item bounding boxes. */
class SpatialHash {
public:
    SpatialHash(const std::vector<CopperItem>& items, double cell) : m_cell(cell), m_seen(items.size(), 0)
    {
        for (int i = 0; i < static_cast<int>(items.size()); ++i) {
            ForCells(items[i].box, [&](long long key) { m_buckets[key].push_back(i); });
        }
    }

    template <typename Fn>
    void Query(const BBox& box, Fn&& fn)
    {
        ++m_stamp;
        ForCells(box, [&](long long key) {
            auto it = m_buckets.find(key);
            if (it == m_buckets.end()) return;
            for (int id : it->second) {
                if (m_seen[id] == m_stamp) continue;
                m_seen[id] = m_stamp;
                fn(id);
            }
        });
    }

private:
    template <typename Fn>
    void ForCells(const BBox& box, Fn&& fn) const
    {
        const long long x0 = static_cast<long long>(std::floor(box.minX / m_cell));
        const long long x1 = static_cast<long long>(std::floor(box.maxX / m_cell));
        const long long y0 = static_cast<long long>(std::floor(box.minY / m_cell));
        const long long y1 = static_cast<long long>(std::floor(box.maxY / m_cell));
        for (long long x = x0; x <= x1; ++x)
            for (long long y = y0; y <= y1; ++y) fn((x << 32) ^ (y & 0xffffffffLL));
    }

    double m_cell;
    std::unordered_map<long long, std::vector<int>> m_buckets;
    std::vector<unsigned> m_seen;
    unsigned m_stamp = 0;
};

int FirstSharedLayer(LayerMask a, LayerMask b)
{
    const LayerMask shared = a & b;
    for (int l = 0; l < kMaxCopperLayers; ++l) {
        if (IsOnLayer(shared, l)) return l;
    }
    return -1;
}

} // namespace

std::vector<ClearanceViolation> CheckRoutedClearances(const PcbData& board, double clearance, double tolerance)
{
    return CheckRoutedClearances(board, [clearance](int) { return clearance; }, tolerance);
}

std::vector<ClearanceViolation> CheckRoutedClearances(const PcbData& board, const ClearanceOfNet& clearanceOf,
                                                      double tolerance)
{
    std::vector<ClearanceViolation> violations;
    const auto items = CollectCopper(board);
    SpatialHash hash(items, 1.0);
    double maxClearance = clearanceOf(kNoNet);
    for (const auto& net : board.GetNets()) maxClearance = std::max(maxClearance, clearanceOf(net.code));

    for (int i = 0; i < static_cast<int>(items.size()); ++i) {
        const CopperItem& routed = items[i];
        if (!routed.autorouted) continue;
        BBox search = routed.box;
        search.Inflate(maxClearance);
        hash.Query(search, [&](int j) {
            const CopperItem& other = items[j];
            if (j == i || other.net == routed.net) return;
            if (other.autorouted && j < i) return; // report each routed pair once
            const int layer = FirstSharedLayer(routed.layers, other.layers);
            if (layer < 0) return;
            const double gap = Gap(routed, other);
            const double clearance = std::max(clearanceOf(routed.net), clearanceOf(other.net));
            if (gap >= clearance - tolerance) return;

            ClearanceViolation v;
            v.location = (routed.a + routed.b) * 0.5;
            v.layer = layer;
            v.netA = routed.net;
            v.netB = other.net;
            v.gap = gap;
            v.required = clearance;
            if (routed.kind == CopperItem::Kind::Track && other.kind == CopperItem::Kind::Pad) {
                for (const auto& pad : board.GetPads()) {
                    if (pad.netCode == routed.net && (pad.layers & routed.layers) &&
                        (pad.Contains(routed.a) || pad.Contains(routed.b))) {
                        v.atPadEntry = true;
                        break;
                    }
                }
            }
            const char* kinds[] = {"track", "via", "pad"};
            v.description = std::string("routed ") + kinds[int(routed.kind)] + " of net " +
                            std::to_string(routed.net) + " is " + std::to_string(gap) + " mm from " +
                            kinds[int(other.kind)] + " of net " + std::to_string(other.net);
            violations.push_back(std::move(v));
        });
    }
    return violations;
}

// --- Refilled pours -------------------------------------------------------------

struct PourRefill::Impl {
    struct Island {
        int net = kNoNet, layer = 0;
        double x0 = 0, y0 = 0, res = 0.05;
        int w = 0, h = 0;
        std::vector<int32_t> label; // per pixel: piece within this island, or -1
        int pieces = 0;
        BBox box;
    };
    std::vector<Island> islands;
};

namespace {
/** Pixels (i, j) of a w x h raster whose centres lie inside the polygon (even-odd rule). */
template <typename Fn>
void ScanPolygon(const std::vector<Vec2>& poly, double x0, double y0, double res, int w, int h, Fn&& fn)
{
    std::vector<double> xs;
    for (int j = 0; j < h; ++j) {
        const double cy = y0 + j * res;
        xs.clear();
        for (size_t a = 0, b = poly.size() - 1; a < poly.size(); b = a++) {
            const Vec2 p = poly[a], q = poly[b];
            if ((p.y > cy) != (q.y > cy)) xs.push_back(p.x + (cy - p.y) * (q.x - p.x) / (q.y - p.y));
        }
        std::sort(xs.begin(), xs.end());
        for (size_t k = 0; k + 1 < xs.size(); k += 2) {
            const int i0 = std::max(0, static_cast<int>(std::ceil((xs[k] - x0) / res)));
            const int i1 = std::min(w - 1, static_cast<int>(std::ceil((xs[k + 1] - x0) / res)) - 1);
            for (int i = i0; i <= i1; ++i) fn(i, j);
        }
    }
}
} // namespace

PourRefill::PourRefill(const PcbData& board, const ClearanceOfNet& clearanceOf, double resolution)
    : m_impl(std::make_unique<Impl>())
{
    for (const PcbZone& zone : board.GetZones()) {
        if (zone.isKeepout || zone.isTeardrop || zone.netCode == kNoNet) continue;
        for (const ZoneFill& fill : zone.fills) {
            Impl::Island island;
            island.net = zone.netCode;
            island.layer = fill.layer;
            island.res = resolution;
            island.box = fill.box;
            island.x0 = fill.box.minX;
            island.y0 = fill.box.minY;
            island.w = static_cast<int>(std::ceil(fill.box.Width() / resolution)) + 1;
            island.h = static_cast<int>(std::ceil(fill.box.Height() / resolution)) + 1;
            std::vector<int8_t> alive(static_cast<size_t>(island.w) * island.h, 0);
            ScanPolygon(fill.polygon, island.x0, island.y0, resolution, island.w, island.h,
                        [&](int i, int j) { alive[static_cast<size_t>(j) * island.w + i] = 1; });

            // Cut out new copper of other nets, with clearance and half the minimum width.
            auto cut = [&](Vec2 a, Vec2 b, double radius, int net) {
                const double c = std::max({clearanceOf(zone.netCode), clearanceOf(net), zone.clearance});
                const double r = radius + c + zone.minThickness * 0.5;
                const int i0 = std::max(0, static_cast<int>(std::floor((std::min(a.x, b.x) - r - island.x0) / resolution)));
                const int i1 = std::min(island.w - 1, static_cast<int>(std::ceil((std::max(a.x, b.x) + r - island.x0) / resolution)));
                const int j0 = std::max(0, static_cast<int>(std::floor((std::min(a.y, b.y) - r - island.y0) / resolution)));
                const int j1 = std::min(island.h - 1, static_cast<int>(std::ceil((std::max(a.y, b.y) + r - island.y0) / resolution)));
                for (int j = j0; j <= j1; ++j) {
                    for (int i = i0; i <= i1; ++i) {
                        const Vec2 p{island.x0 + i * resolution, island.y0 + j * resolution};
                        if (DistancePointToSegment(p, a, b) < r) alive[static_cast<size_t>(j) * island.w + i] = 0;
                    }
                }
            };
            BBox reach = fill.box;
            reach.Inflate(2.0); // more than any clearance + width
            auto nearIsland = [&](Vec2 a, Vec2 b) {
                return std::max(a.x, b.x) >= reach.minX && std::min(a.x, b.x) <= reach.maxX &&
                       std::max(a.y, b.y) >= reach.minY && std::min(a.y, b.y) <= reach.maxY;
            };
            for (const PcbTrack& t : board.GetTracks()) {
                if (!t.autorouted || t.netCode == zone.netCode || t.layer != fill.layer) continue;
                if (!nearIsland(t.start, t.end)) continue;
                cut(t.start, t.end, t.width * 0.5, t.netCode);
            }
            for (const PcbVia& v : board.GetVias()) {
                if (!v.autorouted || v.netCode == zone.netCode || !IsOnLayer(v.Layers(), fill.layer)) continue;
                if (!reach.Contains(v.pos)) continue;
                cut(v.pos, v.pos, v.diameter * 0.5, v.netCode);
            }

            // Pieces: 4-connected components of what is left.
            island.label.assign(alive.size(), -1);
            std::vector<size_t> stack;
            for (size_t start = 0; start < alive.size(); ++start) {
                if (!alive[start] || island.label[start] >= 0) continue;
                const int id = island.pieces++;
                island.label[start] = id;
                stack.assign(1, start);
                while (!stack.empty()) {
                    const size_t p = stack.back();
                    stack.pop_back();
                    const int i = static_cast<int>(p % island.w), j = static_cast<int>(p / island.w);
                    const int ni[4] = {i - 1, i + 1, i, i}, nj[4] = {j, j, j - 1, j + 1};
                    for (int k = 0; k < 4; ++k) {
                        if (ni[k] < 0 || nj[k] < 0 || ni[k] >= island.w || nj[k] >= island.h) continue;
                        const size_t q = static_cast<size_t>(nj[k]) * island.w + ni[k];
                        if (alive[q] && island.label[q] < 0) {
                            island.label[q] = id;
                            stack.push_back(q);
                        }
                    }
                }
            }
            m_impl->islands.push_back(std::move(island));
        }
    }
}

PourRefill::~PourRefill() = default;

size_t PourRefill::PieceCount() const
{
    size_t n = 0;
    for (const auto& island : m_impl->islands) n += static_cast<size_t>(island.pieces);
    return n;
}

NetCopperPieces ConnectedCopper(const PcbData& board, int netCode)
{
    const auto items = CollectCopper(board, netCode);
    std::vector<int> parent(items.size());
    std::iota(parent.begin(), parent.end(), 0);
    auto find = [&](int i) {
        while (parent[i] != i) i = parent[i] = parent[parent[i]];
        return i;
    };
    SpatialHash hash(items, 1.0);
    for (int i = 0; i < static_cast<int>(items.size()); ++i) {
        hash.Query(items[i].box, [&](int j) {
            if (j <= i || !(items[i].layers & items[j].layers)) return;
            if (Gap(items[i], items[j]) <= 1e-6) parent[find(i)] = find(j);
        });
    }
    NetCopperPieces pieces;
    std::unordered_map<int, int> number; // root -> piece
    for (int i = 0; i < static_cast<int>(items.size()); ++i) {
        const int piece = number.emplace(find(i), static_cast<int>(number.size())).first->second;
        const CopperItem& item = items[i];
        if (item.pad) pieces.pads.emplace_back(item.pad, piece);
        if (item.track) pieces.tracks.emplace_back(item.track, piece);
        if (item.via) pieces.vias.emplace_back(item.via, piece);
    }
    pieces.count = static_cast<int>(number.size());
    return pieces;
}

bool IsNetConnected(const PcbData& board, int netCode, std::vector<const PcbPad*>* isolated, const PourRefill* pours)
{
    if (isolated) isolated->clear();
    const auto items = CollectCopper(board, netCode);
    int padCount = 0;
    for (const auto& item : items) padCount += item.kind == CopperItem::Kind::Pad;
    if (padCount < 2) return true;

    // Nodes: the net's items, then the pieces of its refilled pours.
    std::vector<size_t> pieceBase;
    size_t nodes = items.size();
    if (pours) {
        for (const auto& island : pours->Data().islands) {
            pieceBase.push_back(nodes);
            if (island.net == netCode) nodes += static_cast<size_t>(island.pieces);
        }
    }
    std::vector<int> parent(nodes);
    std::iota(parent.begin(), parent.end(), 0);
    auto find = [&](int i) {
        while (parent[i] != i) i = parent[i] = parent[parent[i]];
        return i;
    };

    SpatialHash hash(items, 1.0);
    for (int i = 0; i < static_cast<int>(items.size()); ++i) {
        hash.Query(items[i].box, [&](int j) {
            if (j <= i || !(items[i].layers & items[j].layers)) return;
            if (Gap(items[i], items[j]) <= 1e-6) parent[find(i)] = find(j);
        });
    }

    // An item touches a pour piece where piece pixels lie in its copper.
    if (pours) {
        const auto& islands = pours->Data().islands;
        for (size_t k = 0; k < islands.size(); ++k) {
            const auto& island = islands[k];
            if (island.net != netCode || island.pieces == 0) continue;
            for (int i = 0; i < static_cast<int>(items.size()); ++i) {
                const CopperItem& item = items[i];
                if (!IsOnLayer(item.layers, island.layer)) continue;
                const BBox& b = item.box;
                if (b.maxX < island.box.minX || island.box.maxX < b.minX || b.maxY < island.box.minY ||
                    island.box.maxY < b.minY) {
                    continue;
                }
                const double grow = island.res;
                const int i0 = std::max(0, static_cast<int>(std::floor((b.minX - grow - island.x0) / island.res)));
                const int i1 = std::min(island.w - 1, static_cast<int>(std::ceil((b.maxX + grow - island.x0) / island.res)));
                const int j0 = std::max(0, static_cast<int>(std::floor((b.minY - grow - island.y0) / island.res)));
                const int j1 = std::min(island.h - 1, static_cast<int>(std::ceil((b.maxY + grow - island.y0) / island.res)));
                for (int jj = j0; jj <= j1; ++jj) {
                    for (int ii = i0; ii <= i1; ++ii) {
                        const int piece = island.label[static_cast<size_t>(jj) * island.w + ii];
                        if (piece < 0) continue;
                        const Vec2 p{island.x0 + ii * island.res, island.y0 + jj * island.res};
                        const bool inside = item.kind == CopperItem::Kind::Pad
                                                ? item.pad->Contains(p, grow)
                                                : DistancePointToSegment(p, item.a, item.b) <= item.radius + grow;
                        if (inside) {
                            parent[find(i)] = find(static_cast<int>(pieceBase[k] + piece));
                        }
                    }
                }
            }
        }
    }

    // Pad count per group; the largest group is "the net".
    std::unordered_map<int, int> padsInGroup;
    for (int i = 0; i < static_cast<int>(items.size()); ++i) {
        if (items[i].kind == CopperItem::Kind::Pad) ++padsInGroup[find(i)];
    }
    if (padsInGroup.size() <= 1) return true;
    if (isolated) {
        int mainGroup = -1, best = -1;
        for (const auto& [group, count] : padsInGroup) {
            if (count > best) { best = count; mainGroup = group; }
        }
        for (int i = 0; i < static_cast<int>(items.size()); ++i) {
            if (items[i].kind == CopperItem::Kind::Pad && find(i) != mainGroup) isolated->push_back(items[i].pad);
        }
    }
    return false;
}

struct CopperIndex::Impl {
    explicit Impl(const PcbData& board) : items(CollectCopper(board)), hash(items, 1.0) {}
    std::vector<CopperItem> items;
    SpatialHash hash;
};

CopperIndex::CopperIndex(const PcbData& board) : m_impl(std::make_unique<Impl>(board)) {}
CopperIndex::~CopperIndex() = default;

double CopperIndex::GapToOtherNets(Vec2 a, Vec2 b, double radius, LayerMask layers, int net,
                                   double searchRadius) const
{
    CopperItem probe{CopperItem::Kind::Track};
    probe.a = a;
    probe.b = b;
    probe.radius = radius;
    BBox search;
    search.Expand(a, radius + searchRadius);
    search.Expand(b, radius + searchRadius);

    double best = std::numeric_limits<double>::infinity();
    m_impl->hash.Query(search, [&](int j) {
        const CopperItem& other = m_impl->items[j];
        if ((other.net == net && net != kNoNet) || !(other.layers & layers)) return;
        best = std::min(best, Gap(probe, other));
    });
    return best;
}
