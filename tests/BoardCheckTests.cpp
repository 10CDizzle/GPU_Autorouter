// Tests for the independent board checks used to validate router output.

#include "catch2/catch.hpp"
#include "core/BoardCheck.h"

namespace {
PcbPad MakePad(const char* ref, Vec2 pos, Vec2 size, int net)
{
    PcbPad pad;
    pad.footprintRef = ref;
    pad.number = "1";
    pad.pos = pos;
    pad.size = size;
    pad.shape = PadShape::Rect;
    pad.layers = LayerBit(0);
    pad.netCode = net;
    return pad;
}

PcbTrack MakeTrack(Vec2 a, Vec2 b, int net, bool autorouted = true)
{
    PcbTrack t;
    t.start = a;
    t.end = b;
    t.width = 0.2;
    t.layer = 0;
    t.netCode = net;
    t.autorouted = autorouted;
    return t;
}
} // namespace

TEST_CASE("BoardCheck: connectivity", "[core][check]")
{
    PcbData board;
    board.AddNet(1, "A");
    board.AddNet(2, "B");

    SECTION("separate pads are not connected")
    {
        board.AddPad(MakePad("P1", {0, 0}, {1, 1}, 1));
        board.AddPad(MakePad("P2", {5, 0}, {1, 1}, 1));
        std::vector<const PcbPad*> isolated;
        CHECK_FALSE(IsNetConnected(board, 1, &isolated));
        CHECK(isolated.size() == 1);
    }
    SECTION("a track joins them")
    {
        board.AddPad(MakePad("P1", {0, 0}, {1, 1}, 1));
        board.AddPad(MakePad("P2", {5, 0}, {1, 1}, 1));
        board.AddTrack(MakeTrack({0, 0}, {5, 0}, 1));
        CHECK(IsNetConnected(board, 1));
    }
    SECTION("partially overlapping pads touch even if neither contains the other's centre")
    {
        // As on the A64 board, where FET2.3 and R66.2 overlap.
        board.AddPad(MakePad("P1", {0, 0}, {2, 1}, 1));
        board.AddPad(MakePad("P2", {1.8, 0}, {2, 1}, 1));
        CHECK(IsNetConnected(board, 1));
    }
    SECTION("another net's copper does not join them")
    {
        board.AddPad(MakePad("P1", {0, 0}, {1, 1}, 1));
        board.AddPad(MakePad("P2", {5, 0}, {1, 1}, 1));
        board.AddTrack(MakeTrack({0, 0}, {5, 0}, 2));
        CHECK_FALSE(IsNetConnected(board, 1));
    }
}

TEST_CASE("BoardCheck: clearance of routed copper", "[core][check]")
{
    PcbData board;
    board.AddNet(1, "A");
    board.AddNet(2, "B");
    board.AddPad(MakePad("P", {0, 0}, {1, 1}, 2)); // pad edge at x = 0.5

    SECTION("track 0.1 mm from another net's pad violates 0.15 mm")
    {
        // Track edge at x = 0.6 (centre 0.7, half-width 0.1).
        board.AddTrack(MakeTrack({0.7, -2}, {0.7, 2}, 1));
        const auto violations = CheckRoutedClearances(board, 0.15);
        REQUIRE(violations.size() == 1);
        CHECK(violations[0].gap == Approx(0.1));
        CHECK(violations[0].netB == 2);
    }
    SECTION("track 0.2 mm away is fine")
    {
        board.AddTrack(MakeTrack({0.8, -2}, {0.8, 2}, 1));
        CHECK(CheckRoutedClearances(board, 0.15).empty());
    }
    SECTION("copper that was not autorouted is not checked")
    {
        board.AddTrack(MakeTrack({0.7, -2}, {0.7, 2}, 1, /*autorouted=*/false));
        CHECK(CheckRoutedClearances(board, 0.15).empty());
    }
}

TEST_CASE("BoardCheck: copper index gap query", "[core][check]")
{
    PcbData board;
    board.AddNet(1, "A");
    board.AddNet(2, "B");
    board.AddPad(MakePad("P", {0, 0}, {1, 1}, 2));
    const CopperIndex index(board);
    // Capsule centreline 0.8 mm from the pad edge, radius 0.1: a 0.7 mm gap.
    CHECK(index.GapToOtherNets({1.3, -1}, {1.3, 1}, 0.1, LayerBit(0), 1, 2.0) == Approx(0.7));
    // Own net is ignored; other layers are ignored; distant copper is ignored.
    CHECK(index.GapToOtherNets({1.3, -1}, {1.3, 1}, 0.1, LayerBit(0), 2, 2.0) == std::numeric_limits<double>::infinity());
    CHECK(index.GapToOtherNets({1.3, -1}, {1.3, 1}, 0.1, LayerBit(1), 1, 2.0) == std::numeric_limits<double>::infinity());
    CHECK(index.GapToOtherNets({9, -1}, {9, 1}, 0.1, LayerBit(0), 1, 1.0) == std::numeric_limits<double>::infinity());
}
