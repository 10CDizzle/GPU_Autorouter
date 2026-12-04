#include "catch2/catch.hpp"
#include "core/Geometry.h"
#include "core/PcbData.h"


namespace {
void CheckPoint(Vec2 actual, Vec2 expected, double eps = 1e-9)
{
    INFO("actual (" << actual.x << ", " << actual.y << ") expected (" << expected.x << ", " << expected.y << ")");
    CHECK(actual.x == Approx(expected.x).margin(eps));
    CHECK(actual.y == Approx(expected.y).margin(eps));
}
} // namespace

TEST_CASE("Geometry: KiCad rotation is counter-clockwise on a Y-down screen", "[core][geometry]")
{
    // +X rotated by +90 points up the screen, which is -Y.
    CheckPoint(RotateKicad({1, 0}, 90), {0, -1});
    CheckPoint(RotateKicad({1, 0}, -90), {0, 1});
    CheckPoint(RotateKicad({1, 2}, 180), {-1, -2});
    CheckPoint(RotateKicad({3, 4}, 0), {3, 4});
}

TEST_CASE("Geometry: bounding box starts empty instead of at the origin", "[core][geometry]")
{
    BBox box;
    CHECK_FALSE(box.IsValid());
    box.Expand(Vec2{100, 50});
    box.Expand(Vec2{110, 70});
    REQUIRE(box.IsValid());
    CHECK(box.minX == 100);
    CHECK(box.minY == 50);
    CHECK(box.Width() == 10);
    CHECK(box.Height() == 20);
    CheckPoint(box.Center(), {105, 60});
}

TEST_CASE("Geometry: three-point arcs pass through all three points", "[core][geometry]")
{
    const double s = std::sqrt(0.5);
    SECTION("positive direction")
    {
        const auto pts = TessellateArc3({1, 0}, {s, s}, {0, 1});
        REQUIRE(pts.size() >= 3);
        CheckPoint(pts.front(), {1, 0});
        CheckPoint(pts.back(), {0, 1});
        for (const Vec2& p : pts) CHECK(Length(p) == Approx(1.0));
    }
    SECTION("negative direction, the long way round")
    {
        // From (1,0) via (0,-1) to (0,1): three quarters of a turn, passing (-1,0).
        const auto pts = TessellateArc3({1, 0}, {0, -1}, {0, 1});
        CheckPoint(pts.front(), {1, 0});
        CheckPoint(pts.back(), {0, 1});
        bool passedLeft = false;
        for (const Vec2& p : pts) {
            CHECK(Length(p) == Approx(1.0));
            if (p.x < -0.99) passedLeft = true;
        }
        CHECK(passedLeft);
    }
    SECTION("collinear points degrade to a line")
    {
        const auto pts = TessellateArc3({0, 0}, {1, 0}, {2, 0});
        REQUIRE(pts.size() == 2);
        CheckPoint(pts.back(), {2, 0});
    }
}

TEST_CASE("Geometry: legacy centre/start/angle arcs end where KiCad puts them", "[core][geometry]")
{
    // KiCad 4/5: end = RotatePoint(start, centre, -angle).
    const Vec2 center{5, 5};
    const Vec2 start{8, 5};
    for (double angle : {90.0, -90.0, 37.0, 180.0}) {
        const auto pts = TessellateArc(center, start, angle);
        CheckPoint(pts.front(), start);
        CheckPoint(pts.back(), center + RotateKicad(start - center, -angle), 1e-9);
    }
}

TEST_CASE("Geometry: point in polygon and point to segment", "[core][geometry]")
{
    const std::vector<Vec2> square{{0, 0}, {10, 0}, {10, 10}, {0, 10}};
    CHECK(PointInPolygon({5, 5}, square));
    CHECK_FALSE(PointInPolygon({15, 5}, square));
    CHECK(DistancePointToSegment({5, 3}, {0, 0}, {10, 0}) == Approx(3));
    CHECK(DistancePointToSegment({-4, 3}, {0, 0}, {10, 0}) == Approx(5));
}

TEST_CASE("Pad: shape, rotation and inflation", "[core][geometry][pad]")
{
    PcbPad pad;
    pad.pos = {10, 10};
    pad.size = {2.0, 1.0};
    pad.shape = PadShape::Rect;

    SECTION("unrotated rectangle")
    {
        CHECK(pad.Contains({10.9, 10.4}));
        CHECK_FALSE(pad.Contains({10.4, 10.9}));
        CHECK(pad.Contains({11.2, 10.0}, 0.25)); // within inflation
    }
    SECTION("rotated 90 degrees swaps the extents")
    {
        pad.rotation = 90;
        CHECK(pad.Contains({10.4, 10.9}));
        CHECK_FALSE(pad.Contains({10.9, 10.4}));
        const BBox box = pad.GetBoundingBox();
        CHECK(box.Width() == Approx(1.0));
        CHECK(box.Height() == Approx(2.0));
    }
    SECTION("round rectangle excludes its corners")
    {
        pad.shape = PadShape::RoundRect;
        pad.roundRectRatio = 0.5; // fully rounded ends
        CHECK(pad.Contains({10.0, 10.49}));
        CHECK_FALSE(pad.Contains({10.98, 10.48}));
    }
    SECTION("circle uses size.x")
    {
        pad.shape = PadShape::Circle;
        CHECK(pad.Contains({10.99, 10}));
        CHECK_FALSE(pad.Contains({10.8, 10.8}));
    }
    SECTION("polygon matches containment")
    {
        pad.shape = PadShape::Oval;
        pad.rotation = 30;
        for (const Vec2& p : pad.GetPolygon(0.1)) {
            CHECK(pad.Contains(p, 0.1 + 1e-9));
            CHECK_FALSE(pad.Contains(p, 0.05));
        }
    }
}

TEST_CASE("Geometry: spanning tree edges join every point with the shortest total", "[core][geometry]")
{
    CHECK(SpanningTreeEdges({}).empty());
    CHECK(SpanningTreeEdges({{1, 1}}).empty());
    // Four corners of a 2 x 1 rectangle: the tree uses both short sides and one long side.
    const auto edges = SpanningTreeEdges({{0, 0}, {2, 0}, {0, 1}, {2, 1}});
    REQUIRE(edges.size() == 3);
    double total = 0.0;
    for (const auto& [a, b] : edges) total += Distance(a, b);
    CHECK(total == Approx(4.0));
}
