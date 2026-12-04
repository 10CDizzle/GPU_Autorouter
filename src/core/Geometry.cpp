#include "core/Geometry.h"

double DistancePointToSegment(Vec2 p, Vec2 a, Vec2 b)
{
    const Vec2 ab = b - a;
    const double len2 = Dot(ab, ab);
    if (len2 <= 0.0) {
        return Distance(p, a);
    }
    const double t = std::clamp(Dot(p - a, ab) / len2, 0.0, 1.0);
    return Distance(p, a + ab * t);
}

bool SegmentsIntersect(Vec2 a, Vec2 b, Vec2 c, Vec2 d)
{
    const double d1 = Cross(b - a, c - a);
    const double d2 = Cross(b - a, d - a);
    const double d3 = Cross(d - c, a - c);
    const double d4 = Cross(d - c, b - c);
    if (((d1 > 0 && d2 < 0) || (d1 < 0 && d2 > 0)) && ((d3 > 0 && d4 < 0) || (d3 < 0 && d4 > 0))) {
        return true;
    }
    // Collinear or touching cases.
    const double eps = 1e-12;
    return DistancePointToSegment(c, a, b) <= eps || DistancePointToSegment(d, a, b) <= eps ||
           DistancePointToSegment(a, c, d) <= eps || DistancePointToSegment(b, c, d) <= eps;
}

double DistanceSegmentToSegment(Vec2 a, Vec2 b, Vec2 c, Vec2 d)
{
    if (SegmentsIntersect(a, b, c, d)) return 0.0;
    return std::min({DistancePointToSegment(a, c, d), DistancePointToSegment(b, c, d),
                     DistancePointToSegment(c, a, b), DistancePointToSegment(d, a, b)});
}

double DistanceSegmentToPolygon(Vec2 a, Vec2 b, const std::vector<Vec2>& polygon)
{
    if (polygon.empty()) return std::numeric_limits<double>::infinity();
    if (PointInPolygon(a, polygon) || PointInPolygon(b, polygon)) return 0.0;
    double best = std::numeric_limits<double>::infinity();
    for (size_t i = 0, j = polygon.size() - 1; i < polygon.size(); j = i++) {
        best = std::min(best, DistanceSegmentToSegment(a, b, polygon[j], polygon[i]));
        if (best == 0.0) break;
    }
    return best;
}

bool PointInPolygon(Vec2 p, const std::vector<Vec2>& polygon)
{
    bool inside = false;
    const size_t n = polygon.size();
    for (size_t i = 0, j = n - 1; i < n; j = i++) {
        const Vec2& a = polygon[i];
        const Vec2& b = polygon[j];
        if ((a.y > p.y) != (b.y > p.y)) {
            const double xCross = a.x + (p.y - a.y) * (b.x - a.x) / (b.y - a.y);
            if (p.x < xCross) {
                inside = !inside;
            }
        }
    }
    return inside;
}

namespace {
// Raw-coordinate polar helpers. Angles are measured with atan2 on the stored
// (Y-down) coordinates; only consistency matters here.
std::vector<Vec2> SweepPoints(Vec2 center, double radius, double startRad, double sweepRad)
{
    const double step = DegToRad(kArcStepDegrees);
    const int segments = std::max(1, static_cast<int>(std::ceil(std::abs(sweepRad) / step)));
    std::vector<Vec2> pts;
    pts.reserve(segments + 1);
    for (int i = 0; i <= segments; ++i) {
        const double a = startRad + sweepRad * (static_cast<double>(i) / segments);
        pts.push_back({center.x + radius * std::cos(a), center.y + radius * std::sin(a)});
    }
    return pts;
}
} // namespace

std::vector<Vec2> TessellateArc(Vec2 center, Vec2 start, double sweepDegrees)
{
    const double radius = Distance(center, start);
    if (radius <= 0.0) {
        return {start};
    }
    const double startRad = std::atan2(start.y - center.y, start.x - center.x);
    // KiCad 4/5 compute the arc end as RotatePoint(start, center, -angle); in
    // raw coordinates that is a positive math-angle sweep.
    auto pts = SweepPoints(center, radius, startRad, DegToRad(sweepDegrees));
    pts.front() = start; // exact end point, no rounding drift
    return pts;
}

std::vector<Vec2> TessellateArc3(Vec2 start, Vec2 mid, Vec2 end)
{
    // Circumcentre of the three points.
    const double d = 2.0 * (start.x * (mid.y - end.y) + mid.x * (end.y - start.y) + end.x * (start.y - mid.y));
    if (std::abs(d) < 1e-12) {
        return {start, end};
    }
    const double s2 = Dot(start, start), m2 = Dot(mid, mid), e2 = Dot(end, end);
    const Vec2 center{
        (s2 * (mid.y - end.y) + m2 * (end.y - start.y) + e2 * (start.y - mid.y)) / d,
        (s2 * (end.x - mid.x) + m2 * (start.x - end.x) + e2 * (mid.x - start.x)) / d};
    const double radius = Distance(center, start);

    auto angleOf = [&](Vec2 p) { return std::atan2(p.y - center.y, p.x - center.x); };
    auto normalize = [](double a) { // into [0, 2pi)
        a = std::fmod(a, 2.0 * kPi);
        return a < 0.0 ? a + 2.0 * kPi : a;
    };
    const double a0 = angleOf(start);
    const double toEnd = normalize(angleOf(end) - a0);
    const double toMid = normalize(angleOf(mid) - a0);
    // Go the positive way if the mid point lies on that side, otherwise the negative way.
    const double sweep = (toMid < toEnd) ? toEnd : toEnd - 2.0 * kPi;

    auto pts = SweepPoints(center, radius, a0, sweep);
    pts.front() = start;
    pts.back() = end;
    return pts;
}

std::vector<Vec2> TessellateCircle(Vec2 center, double radius)
{
    auto pts = SweepPoints(center, radius, 0.0, 2.0 * kPi);
    pts.pop_back(); // closed implicitly
    return pts;
}

std::vector<std::pair<Vec2, Vec2>> SpanningTreeEdges(const std::vector<Vec2>& pts)
{
    std::vector<std::pair<Vec2, Vec2>> edges;
    const size_t n = pts.size();
    if (n < 2) return edges;
    std::vector<char> in(n, 0);
    std::vector<double> best(n, std::numeric_limits<double>::infinity());
    std::vector<size_t> from(n, 0);
    in[0] = 1;
    for (size_t i = 1; i < n; ++i) { best[i] = Distance(pts[0], pts[i]); from[i] = 0; }
    for (size_t k = 1; k < n; ++k) {
        size_t next = n;
        for (size_t i = 0; i < n; ++i) {
            if (!in[i] && (next == n || best[i] < best[next])) next = i;
        }
        in[next] = 1;
        edges.emplace_back(pts[from[next]], pts[next]);
        for (size_t i = 0; i < n; ++i) {
            const double d = Distance(pts[next], pts[i]);
            if (!in[i] && d < best[i]) { best[i] = d; from[i] = next; }
        }
    }
    return edges;
}
