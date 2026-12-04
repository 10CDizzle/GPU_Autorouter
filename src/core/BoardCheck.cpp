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

bool IsNetConnected(const PcbData& board, int netCode, std::vector<const PcbPad*>* isolated)
{
    if (isolated) isolated->clear();
    const auto items = CollectCopper(board, netCode);
    int padCount = 0;
    for (const auto& item : items) padCount += item.kind == CopperItem::Kind::Pad;
    if (padCount < 2) return true;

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
