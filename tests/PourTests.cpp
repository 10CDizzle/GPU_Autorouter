// Copper pours: parsing their fill, how pads touch them, the independent
// refill check, and routing that relies on them.

#include "catch2/catch.hpp"
#include "core/AutorouterCore.h"
#include "core/BoardCheck.h"
#include "core/PcbParser.h"

#include <sstream>

namespace {

// A 40 x 30 mm two-layer board (KiCad 6+ syntax); `body` adds items.
std::shared_ptr<PcbData> Board(const std::string& body)
{
    const std::string text = R"SX((kicad_pcb (version 20221018) (generator test)
  (layers (0 "F.Cu" signal) (31 "B.Cu" signal) (44 "Edge.Cuts" user))
  (net 0 "") (net 1 "GND") (net 2 "A")
  (gr_rect (start 0 0) (end 40 30) (stroke (width 0.1) (type default)) (layer "Edge.Cuts"))
)SX" + body + "\n)";
    PcbParser parser;
    auto board = parser.parseString(text);
    INFO("Parser error: " << parser.GetLastError());
    REQUIRE(board != nullptr);
    return board;
}

std::string ThPad(const std::string& ref, double x, double y, int net)
{
    std::ostringstream s;
    s << "(footprint \"P\" (layer \"F.Cu\") (at " << x << " " << y << ") (property \"Reference\" \"" << ref
      << "\") (pad \"1\" thru_hole circle (at 0 0) (size 1.6 1.6) (drill 0.8) (layers \"*.Cu\") (net " << net
      << ")))\n";
    return s.str();
}

/** A GND pour on B.Cu over a rectangle, filled to the same rectangle. */
std::string GndPour(double x0, double y0, double x1, double y1)
{
    std::ostringstream s;
    s << "(zone (net 1) (net_name \"GND\") (layer \"B.Cu\") (connect_pads (clearance 0.3)) (min_thickness 0.25)\n"
      << "  (polygon (pts (xy " << x0 << " " << y0 << ") (xy " << x1 << " " << y0 << ") (xy " << x1 << " " << y1
      << ") (xy " << x0 << " " << y1 << ")))\n"
      << "  (filled_polygon (layer \"B.Cu\") (pts (xy " << x0 << " " << y0 << ") (xy " << x1 << " " << y0
      << ") (xy " << x1 << " " << y1 << ") (xy " << x0 << " " << y1 << "))))\n";
    return s.str();
}

int CountTracks(const PcbData& board, int net)
{
    int n = 0;
    for (const auto& t : board.GetTracks()) n += (t.netCode == net && t.autorouted) ? 1 : 0;
    return n;
}

} // namespace

TEST_CASE("Pours: fills are read in KiCad 5 and 6+ syntax; teardrops are not pours", "[core][parser][pours]")
{
    SECTION("KiCad 6+: one filled_polygon per island, each with its layer")
    {
        auto board = Board(GndPour(5, 13, 35, 17));
        REQUIRE(board->GetZones().size() == 1);
        const PcbZone& zone = board->GetZones()[0];
        CHECK(zone.netCode == 1);
        CHECK(zone.clearance == Approx(0.3));
        CHECK(zone.minThickness == Approx(0.25));
        REQUIRE(zone.fills.size() == 1);
        CHECK(zone.fills[0].layer == 1); // B.Cu
        CHECK(zone.fills[0].box.Width() == Approx(30));
    }
    SECTION("KiCad 5: filled_polygon without a layer takes the zone's")
    {
        const std::string text = R"SX((kicad_pcb (version 20171130) (host pcbnew 5.1)
  (layers (0 F.Cu signal) (31 B.Cu signal) (44 Edge.Cuts user))
  (net 0 "") (net 1 GND)
  (zone (net 1) (net_name GND) (layer B.Cu) (tstamp 0) (hatch edge 0.508)
    (connect_pads (clearance 0.508)) (min_thickness 0.254)
    (fill yes (arc_segments 32) (thermal_gap 0.508) (thermal_bridge_width 0.508))
    (polygon (pts (xy 0 0) (xy 10 0) (xy 10 10) (xy 0 10)))
    (filled_polygon (pts (xy 1 1) (xy 9 1) (xy 9 9) (xy 1 9)))
    (filled_polygon (pts (xy 20 1) (xy 25 1) (xy 25 5))))))SX";
        PcbParser parser;
        auto board = parser.parseString(text);
        INFO("Parser error: " << parser.GetLastError());
        REQUIRE(board != nullptr);
        REQUIRE(board->GetZones().size() == 1);
        const PcbZone& zone = board->GetZones()[0];
        REQUIRE(zone.fills.size() == 2);
        CHECK(zone.fills[0].layer == 1);
        CHECK(zone.fills[1].layer == 1);
        CHECK(zone.clearance == Approx(0.508));
    }
    SECTION("teardrops (KiCad 7+) are zones, but not pours")
    {
        auto board = Board(R"SX((zone (net 2) (net_name "A") (layer "F.Cu") (name "$teardrop_padvia$")
  (attr (teardrop (type padvia)))
  (polygon (pts (xy 1 1) (xy 2 1) (xy 2 2)))
  (filled_polygon (layer "F.Cu") (pts (xy 1 1) (xy 2 1) (xy 2 2)))))SX");
        REQUIRE(board->GetZones().size() == 1);
        CHECK(board->GetZones()[0].isTeardrop);
        CHECK(board->GetZones()[0].fills.empty());
    }
}

TEST_CASE("Pours: pads touch a fill directly or through spokes, not across a gap", "[core][pours]")
{
    auto board = Board(ThPad("P1", 10, 15, 1) + ThPad("P2", 30, 15, 1) + ThPad("P3", 20, 25, 1));
    ZoneFill fill;
    fill.layer = 1;
    // Covers P1, ends 0.1 mm short of P2's edge (a gap), and reaches P3 with a thin spoke.
    fill.polygon = {{5, 13}, {29.1, 13}, {29.1, 17}, {20.1, 17}, {20.1, 24.5}, {19.9, 24.5}, {19.9, 17}, {5, 17}};
    for (const Vec2& p : fill.polygon) fill.box.Expand(p);
    const auto& pads = board->GetPads();
    CHECK(PadTouchesFill(pads[0], fill));
    CHECK_FALSE(PadTouchesFill(pads[1], fill)); // P2's copper starts at x = 29.2
    CHECK(PadTouchesFill(pads[2], fill));       // the spoke reaches P3's edge at y = 24.2
    fill.layer = 0;
    CHECK(PadTouchesFill(pads[0], fill)); // through-hole pads are on every layer
}

TEST_CASE("Pours: the refill check cuts pours where other nets' new copper runs", "[core][check][pours]")
{
    auto board = Board(ThPad("P1", 10, 15, 1) + ThPad("P2", 30, 15, 1) + GndPour(5, 13, 35, 17));
    auto clearance = [](int) { return 0.2; };
    {
        PourRefill pours(*board, clearance);
        CHECK(pours.PieceCount() == 1);
        CHECK(IsNetConnected(*board, 1, nullptr, &pours));
        CHECK_FALSE(IsNetConnected(*board, 1)); // without pours: no copper joins P1 and P2
    }
    // A new track of net A across the strip splits the pour in two.
    PcbTrack cut;
    cut.start = {20, 5};
    cut.end = {20, 25};
    cut.width = 0.25;
    cut.layer = 1;
    cut.netCode = 2;
    cut.autorouted = true;
    board->AddTrack(cut);
    PourRefill pours(*board, clearance);
    CHECK(pours.PieceCount() == 2);
    std::vector<const PcbPad*> isolated;
    CHECK_FALSE(IsNetConnected(*board, 1, &isolated, &pours));
    CHECK(isolated.size() == 1);
}

TEST_CASE("Pours: a pour connects its pads; a net that cuts it makes the router reconnect", "[core][routing][pours]")
{
    SECTION("pads on one pour need no tracks")
    {
        AutorouterCore core;
        core.setPcbData(Board(ThPad("P1", 10, 15, 1) + ThPad("P2", 30, 15, 1) + GndPour(5, 13, 35, 17)));
        RoutingSettings settings;
        settings.search_backend = SearchBackend::Cpu;
        settings.use_copper_pours = true;
        const RoutingResult result = core.Route(settings, {1});
        CHECK(result.success);
        CHECK(CountTracks(*core.getPcbData(), 1) == 0);

        settings.use_copper_pours = false; // without pours the pads need a track
        const RoutingResult plain = core.Route(settings, {1});
        CHECK(plain.success);
        CHECK(CountTracks(*core.getPcbData(), 1) > 0);
    }
    SECTION("a crossing net cuts the pour; ground is reconnected and the check agrees")
    {
        // Net A must cross the GND strip; only B.Cu may be used, so it cuts the pour.
        AutorouterCore core;
        core.setPcbData(Board(ThPad("P1", 10, 15, 1) + ThPad("P2", 30, 15, 1) + ThPad("A1", 20, 5, 2) +
                              ThPad("A2", 20, 25, 2) + GndPour(5, 13, 35, 17)));
        RoutingSettings settings;
        settings.search_backend = SearchBackend::Cpu;
        settings.use_copper_pours = true;
        settings.allowed_layers = LayerBit(1);
        const RoutingResult result = core.Route(settings, {1, 2});
        INFO(result.message);
        CHECK(result.success);
        const PcbData& board = *core.getPcbData();
        auto clearanceOf = [&](int net) { return RulesForNet(board, settings, net).clearance; };
        CHECK(CheckRoutedClearances(board, clearanceOf).empty());
        PourRefill pours(board, clearanceOf);
        CHECK(IsNetConnected(board, 1, nullptr, &pours));
        CHECK(IsNetConnected(board, 2, nullptr, &pours));
    }
}
