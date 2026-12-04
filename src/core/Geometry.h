#ifndef CORE_GEOMETRY_H
#define CORE_GEOMETRY_H

// Plain geometry types for the core library. Deliberately free of wxWidgets
// (and of anything nvcc dislikes) so the same data can feed CPU and GPU code.
//
// Coordinates are millimetres in KiCad's board frame: X grows right, Y grows DOWN.

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>
#include <vector>

constexpr double kPi = 3.14159265358979323846;

inline double DegToRad(double deg) { return deg * kPi / 180.0; }

struct Vec2 {
    double x = 0.0;
    double y = 0.0;

    constexpr Vec2() = default;
    constexpr Vec2(double x_, double y_) : x(x_), y(y_) {}

    constexpr Vec2 operator+(Vec2 o) const { return {x + o.x, y + o.y}; }
    constexpr Vec2 operator-(Vec2 o) const { return {x - o.x, y - o.y}; }
    constexpr Vec2 operator*(double s) const { return {x * s, y * s}; }
    constexpr Vec2 operator/(double s) const { return {x / s, y / s}; }
    constexpr Vec2 operator-() const { return {-x, -y}; }
    Vec2& operator+=(Vec2 o) { x += o.x; y += o.y; return *this; }
    Vec2& operator-=(Vec2 o) { x -= o.x; y -= o.y; return *this; }
    constexpr bool operator==(Vec2 o) const { return x == o.x && y == o.y; }
    constexpr bool operator!=(Vec2 o) const { return !(*this == o); }
};

inline double Dot(Vec2 a, Vec2 b) { return a.x * b.x + a.y * b.y; }
inline double Cross(Vec2 a, Vec2 b) { return a.x * b.y - a.y * b.x; }
inline double Length(Vec2 v) { return std::hypot(v.x, v.y); }
inline double Distance(Vec2 a, Vec2 b) { return Length(b - a); }

/**
 * Rotates a point about the origin using KiCad's angle convention: a positive
 * angle turns counter-clockwise *as seen on screen* (with Y pointing down).
 * This is how footprint and pad orientations in .kicad_pcb files are applied.
 */
inline Vec2 RotateKicad(Vec2 p, double degrees)
{
    if (degrees == 0.0) return p;
    const double r = DegToRad(degrees);
    const double c = std::cos(r);
    const double s = std::sin(r);
    return {p.x * c + p.y * s, -p.x * s + p.y * c};
}

/** Axis-aligned bounding box. Starts empty (invalid) rather than at the origin. */
struct BBox {
    double minX = std::numeric_limits<double>::infinity();
    double minY = std::numeric_limits<double>::infinity();
    double maxX = -std::numeric_limits<double>::infinity();
    double maxY = -std::numeric_limits<double>::infinity();

    bool IsValid() const { return minX <= maxX && minY <= maxY; }

    void Expand(Vec2 p)
    {
        minX = std::min(minX, p.x); minY = std::min(minY, p.y);
        maxX = std::max(maxX, p.x); maxY = std::max(maxY, p.y);
    }
    void Expand(Vec2 p, double radius)
    {
        Expand(Vec2{p.x - radius, p.y - radius});
        Expand(Vec2{p.x + radius, p.y + radius});
    }
    void Expand(const BBox& o)
    {
        if (!o.IsValid()) return;
        Expand(Vec2{o.minX, o.minY});
        Expand(Vec2{o.maxX, o.maxY});
    }
    void Inflate(double d) { minX -= d; minY -= d; maxX += d; maxY += d; }

    double Width() const { return IsValid() ? maxX - minX : 0.0; }
    double Height() const { return IsValid() ? maxY - minY : 0.0; }
    Vec2 Center() const { return {(minX + maxX) * 0.5, (minY + maxY) * 0.5}; }
    bool Contains(Vec2 p) const { return p.x >= minX && p.x <= maxX && p.y >= minY && p.y <= maxY; }
};

double DistancePointToSegment(Vec2 p, Vec2 a, Vec2 b);

/** True if segments ab and cd touch or cross. */
bool SegmentsIntersect(Vec2 a, Vec2 b, Vec2 c, Vec2 d);

/** Shortest distance between segments ab and cd (0 if they intersect). */
double DistanceSegmentToSegment(Vec2 a, Vec2 b, Vec2 c, Vec2 d);

/** Shortest distance from segment ab to a closed polygon (0 if they overlap). */
double DistanceSegmentToPolygon(Vec2 a, Vec2 b, const std::vector<Vec2>& polygon);

/** Even-odd point-in-polygon test. The polygon is implicitly closed. */
bool PointInPolygon(Vec2 p, const std::vector<Vec2>& polygon);

/** Maximum angle (degrees) between consecutive points when tessellating arcs. */
constexpr double kArcStepDegrees = 10.0;

/**
 * Points along a circular arc from `start`, turning `sweepDegrees` about `center`.
 * The sweep uses the same sense as KiCad 4/5 (start center)(end)(angle) arcs.
 * The result includes both end points.
 */
std::vector<Vec2> TessellateArc(Vec2 center, Vec2 start, double sweepDegrees);

/**
 * Points along the circular arc that starts at `start`, passes through `mid`
 * and ends at `end` (KiCad 6+ arc format). Collinear input gives a straight line.
 */
std::vector<Vec2> TessellateArc3(Vec2 start, Vec2 mid, Vec2 end);

/** Closed polygon approximating a full circle (first point not repeated). */
std::vector<Vec2> TessellateCircle(Vec2 center, double radius);

/**
 * Edges of a minimum spanning tree over the points (Prim, O(n^2)): how a
 * ratsnest joins the pads of an unrouted net.
 */
std::vector<std::pair<Vec2, Vec2>> SpanningTreeEdges(const std::vector<Vec2>& points);

#endif // CORE_GEOMETRY_H
