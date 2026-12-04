// Parser tests on small inline boards, one per KiCad syntax generation.

#include "catch2/catch.hpp"
#include "core/PcbData.h"
#include "core/PcbParser.h"


namespace {

std::shared_ptr<PcbData> Parse(const std::string& text)
{
    PcbParser parser;
    auto board = parser.parseString(text);
    INFO("Parser error: " << parser.GetLastError());
    REQUIRE(board != nullptr);
    return board;
}

const PcbPad& FindPad(const PcbData& board, const std::string& ref, const std::string& number)
{
    for (const auto& pad : board.GetPads()) {
        if (pad.footprintRef == ref && pad.number == number) return pad;
    }
    FAIL("Pad " << ref << "." << number << " not found");
    throw std::logic_error("unreachable");
}

void CheckPos(Vec2 actual, Vec2 expected)
{
    INFO("actual (" << actual.x << ", " << actual.y << ") expected (" << expected.x << ", " << expected.y << ")");
    CHECK(actual.x == Approx(expected.x).margin(1e-9));
    CHECK(actual.y == Approx(expected.y).margin(1e-9));
}

// KiCad 6/7 syntax: quoted strings, (footprint ...), (stroke (width ..)), 3-point arcs.
const char* kModernBoard = R"SX((kicad_pcb (version 20221018) (generator pcbnew)
  (layers (0 "F.Cu" signal) (31 "B.Cu" signal) (44 "Edge.Cuts" user))
  (net 0 "")
  (net 1 "GND")
  (net 2 "Net \"quoted\"")
  (footprint "Resistor_SMD:R_0603" (layer "F.Cu") (at 10 20 90)
    (fp_text reference "R1" (at 0 0 90) (layer "F.SilkS"))
    (pad "1" smd rect (at -1 0 90) (size 1 0.5) (layers "F.Cu" "F.Paste" "F.Mask") (net 1 "GND"))
    (pad "2" smd roundrect (at 1 0 90) (size 1 0.5) (layers "F.Cu" "F.Mask") (roundrect_rratio 0.2) (net 2 "Net \"quoted\""))
    (pad "" np_thru_hole circle (at 0 2 90) (size 1.1 1.1) (drill 1.1) (layers "*.Cu" "*.Mask"))
    (pad "3" smd rect (at 0 -2 90) (size 1 1) (layers "F.Cu"))
    (pad "" smd rect (at 0 0) (size 0.5 0.5) (layers "F.Paste"))
  )
  (footprint "Connector:Pin" (layer "B.Cu") (at 30 20)
    (property "Reference" "J2" (at 0 0 0) (layer "B.SilkS"))
    (pad "1" thru_hole oval (at 0 0) (size 1.7 2.0) (drill oval 1.0 1.2) (layers "*.Cu" "*.Mask") (net 1 "GND"))
  )
  (gr_line (start 0 0) (end 40 0) (stroke (width 0.1) (type default)) (layer "Edge.Cuts"))
  (gr_line (start 40 0) (end 40 30) (stroke (width 0.1) (type default)) (layer "Edge.Cuts"))
  (gr_arc (start 40 30) (mid 20 40) (end 0 30) (stroke (width 0.1) (type default)) (layer "Edge.Cuts"))
  (gr_line (start 0 30) (end 0 0) (stroke (width 0.1) (type default)) (layer "Edge.Cuts"))
  (gr_line (start 5 5) (end 6 6) (stroke (width 0.1) (type default)) (layer "F.SilkS"))
  (segment (start 10 21) (end 30 20) (width 0.25) (layer "F.Cu") (net 1))
  (segment (start 10 19) (end 12 19) (width 0.25) (layer "B.Cu") (net "Net \"quoted\""))
  (arc (start 0 10) (mid 1 11) (end 2 10) (width 0.2) (layer "F.Cu") (net 1))
  (via (at 12 19) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (net 2))
  (zone (net 1) (net_name "GND") (layers "F&B.Cu") (hatch edge 0.5)
    (polygon (pts (xy 0 0) (xy 40 0) (xy 40 30) (xy 0 30))))
))SX";

// KiCad 4/5 syntax: (module ...), unquoted names, (net n) on items, centre/angle arcs.
const char* kLegacyBoard = R"SX((kicad_pcb (version 20171130) (host pcbnew 5.1.6)
  (layers (0 F.Cu signal) (31 B.Cu signal) (2 In2.Cu signal) (1 In1.Cu power hide) (44 Edge.Cuts user))
  (net 0 "")
  (net 1 GND)
  (net 2 VCC)
  (net_class Default "This is the default net class." (clearance 0.1) (trace_width 0.127)
    (via_dia 0.4) (via_drill 0.2) (add_net GND) (add_net VCC))
  (net_class Power "Supply nets" (clearance 0.3) (trace_width 0.6) (via_dia 1) (via_drill 0.5)
    (add_net VCC))
  (module R_0603 (layer F.Cu) (tedit 0) (tstamp 0) (at 50 50 180)
    (fp_text reference R7 (at 0 0 180) (layer F.SilkS))
    (fp_line (start -2 -1) (end 2 -1) (layer F.SilkS) (width 0.12))
    (pad 1 smd rect (at -1 0 180) (size 1 1) (layers F.Cu F.Paste F.Mask) (net 1 GND))
    (pad 2 thru_hole circle (at 1 0 180) (size 1.5 1.5) (drill 0.8) (layers *.Cu *.Mask) (net 2 VCC))
  )
  (gr_arc (start 0 0) (end 10 0) (angle 90) (layer Edge.Cuts) (width 0.15))
  (gr_line (start 0 10) (end 0 0) (angle 90) (layer Edge.Cuts) (width 0.15))
  (gr_line (start 0 0) (end 10 0) (angle 90) (layer Edge.Cuts) (width 0.15))
  (segment (start 49 50) (end 40 50) (width 0.25) (layer B.Cu) (net 2))
  (segment (start 1 1) (end 2 2) (width 0.25) (layer F.SilkS) (net 2))
  (via (at 40 50) (size 0.6) (drill 0.3) (layers F.Cu B.Cu) (net 2))
  (via blind (at 41 50) (size 0.6) (layers In1.Cu F.Cu) (net 1))
  (zone (net 1) (net_name GND) (layer F.Cu) (tstamp 0) (hatch edge 0.508)
    (polygon (pts (xy 0 0) (xy 10 0) (xy 10 10) (xy 0 10))))
  (zone (net 0) (net_name "") (layer B.Cu) (tstamp 0) (hatch edge 0.508)
    (keepout (tracks not_allowed) (vias allowed) (copperpour not_allowed))
    (polygon (pts (xy 0 0) (xy 5 0) (xy 5 5))))
))SX";

} // namespace

TEST_CASE("Parser (KiCad 6+): footprint pads are placed in board coordinates", "[core][parser]")
{
    auto board = Parse(kModernBoard);

    // Footprint at (10,20) rotated 90: local (-1,0) -> (0,+1) on a Y-down board.
    const PcbPad& p1 = FindPad(*board, "R1", "1");
    CheckPos(p1.pos, {10, 21});
    CHECK(p1.rotation == 90);
    CHECK(p1.shape == PadShape::Rect);
    CHECK(p1.type == PadType::Smd);
    CHECK(p1.layers == LayerBit(0));

    const PcbPad& p2 = FindPad(*board, "R1", "2");
    CheckPos(p2.pos, {10, 19});
    CHECK(p2.shape == PadShape::RoundRect);
    CHECK(p2.roundRectRatio == Approx(0.2));

    CheckPos(FindPad(*board, "R1", "3").pos, {8, 20});

    const PcbPad& npth = FindPad(*board, "R1", "");
    CheckPos(npth.pos, {12, 20});
    CHECK(npth.type == PadType::NpThroughHole);
    CHECK(npth.layers == board->GetAllCopperLayers());

    // The paste-only aperture is dropped: R1 keeps its 4 copper/hole pads.
    int r1Pads = 0;
    for (const auto& pad : board->GetPads()) r1Pads += (pad.footprintRef == "R1");
    CHECK(r1Pads == 4);

    // KiCad 8+ writes the reference as a property.
    const PcbPad& j2 = FindPad(*board, "J2", "1");
    CheckPos(j2.pos, {30, 20});
    CHECK(j2.drill.x == Approx(1.0));
    CHECK(j2.drill.y == Approx(1.2));
    CHECK(j2.layers == board->GetAllCopperLayers());
}

TEST_CASE("Parser (KiCad 6+): net codes are KiCad's own numbers", "[core][parser]")
{
    auto board = Parse(kModernBoard);
    REQUIRE(board->GetNets().size() == 3); // includes the no-net entry
    CHECK(board->FindNetCode("GND") == 1);
    CHECK(board->GetNetName(2) == "Net \"quoted\"");
    CHECK(board->FindNetCode("does not exist") == -1);

    CHECK(FindPad(*board, "R1", "1").netCode == 1);
    CHECK(FindPad(*board, "R1", "2").netCode == 2);
    CHECK(FindPad(*board, "R1", "3").netCode == kNoNet); // unconnected pads are kept
    CHECK(FindPad(*board, "J2", "1").netCode == 1);

    // GND has two pads; net 2 only one.
    CHECK(board->GetRoutableNetCodes() == std::vector<int>{1});
}

TEST_CASE("Parser (KiCad 6+): tracks, arcs, vias, zones and outline", "[core][parser]")
{
    auto board = Parse(kModernBoard);
    CHECK(board->GetCopperLayerNames() == std::vector<std::string>{"F.Cu", "B.Cu"});

    const auto& tracks = board->GetTracks();
    REQUIRE(tracks.size() >= 4); // two segments + the arc split into pieces
    CHECK(tracks[0].netCode == 1);
    CHECK(tracks[0].layer == 0);
    CHECK(tracks[1].layer == 1);
    CHECK(tracks[1].netCode == 2); // net referenced by name

    // Arc track (0,10)->(1,11)->(2,10): centre (1,10), radius 1.
    std::vector<PcbTrack> arcPieces(tracks.begin() + 2, tracks.end());
    CheckPos(arcPieces.front().start, {0, 10});
    CheckPos(arcPieces.back().end, {2, 10});
    for (const auto& t : arcPieces) {
        CHECK(Distance(t.end, {1, 10}) == Approx(1.0));
        CHECK(t.width == Approx(0.2));
    }

    REQUIRE(board->GetVias().size() == 1);
    CHECK(board->GetVias()[0].startLayer == 0);
    CHECK(board->GetVias()[0].endLayer == 1);

    REQUIRE(board->GetZones().size() == 1);
    CHECK(board->GetZones()[0].layers == (LayerBit(0) | LayerBit(1))); // "F&B.Cu"

    // Outline: only Edge.Cuts graphics, KiCad 7 stroke widths, arc bulges to y = 40.
    REQUIRE(board->GetOutline().size() > 4);
    CHECK(board->GetOutline()[0].width == Approx(0.1));
    const BBox outline = board->GetOutlineBoundingBox();
    CHECK(outline.minX == Approx(0));
    CHECK(outline.minY == Approx(0));
    CHECK(outline.maxX == Approx(40));
    // Circle centre (20,15), radius 25: the apex is y = 40, tessellation stays just inside.
    CHECK(outline.maxY > 39.5);
    CHECK(outline.maxY <= 40.0 + 1e-9);
}

TEST_CASE("Parser (KiCad 4/5): legacy syntax", "[core][parser]")
{
    auto board = Parse(kLegacyBoard);

    // Default net class rules.
    const DesignRules& rules = board->GetDesignRules();
    CHECK(rules.clearance == Approx(0.1));
    CHECK(rules.trackWidth == Approx(0.127));
    CHECK(rules.viaDiameter == Approx(0.4));
    CHECK(rules.viaDrill == Approx(0.2));
    CHECK(rules.source == "net_class Default");

    // A second class takes VCC over from Default.
    REQUIRE(board->GetNetClasses().size() == 2);
    CHECK(board->GetNetClasses()[1].name == "Power");
    CHECK(board->GetRulesForNet(board->FindNetCode("VCC")).trackWidth == Approx(0.6));
    CHECK(board->GetRulesForNet(board->FindNetCode("VCC")).clearance == Approx(0.3));
    CHECK(board->GetRulesForNet(board->FindNetCode("GND")).trackWidth == Approx(0.127));

    // Copper layers ordered top to bottom whatever the file order.
    CHECK(board->GetCopperLayerNames() == std::vector<std::string>{"F.Cu", "In1.Cu", "In2.Cu", "B.Cu"});

    // Module at (50,50) rotated 180.
    const PcbPad& p1 = FindPad(*board, "R7", "1");
    CheckPos(p1.pos, {51, 50});
    CHECK(p1.netCode == 1);
    const PcbPad& p2 = FindPad(*board, "R7", "2");
    CheckPos(p2.pos, {49, 50});
    CHECK(p2.type == PadType::ThroughHole);
    CHECK(p2.layers == 0xFu); // *.Cu on a 4-layer board
    CHECK(p2.drill.x == Approx(0.8));

    // Non-copper segment is ignored; the copper one keeps its numeric net.
    REQUIRE(board->GetTracks().size() == 1);
    CHECK(board->GetTracks()[0].layer == 3);
    CHECK(board->GetTracks()[0].netCode == 2);

    REQUIRE(board->GetVias().size() == 2);
    CHECK(board->GetVias()[0].startLayer == 0);
    CHECK(board->GetVias()[0].endLayer == 3);
    const PcbVia& blind = board->GetVias()[1];
    CHECK(blind.startLayer == 0);
    CHECK(blind.endLayer == 1);
    CHECK(blind.drill == Approx(0.3)); // missing drill defaults to half the diameter
    CHECK(blind.Layers() == 0x3u);

    REQUIRE(board->GetZones().size() == 2);
    CHECK_FALSE(board->GetZones()[0].isKeepout);
    const PcbZone& keepout = board->GetZones()[1];
    CHECK(keepout.isKeepout);
    CHECK(keepout.keepoutTracks);
    CHECK_FALSE(keepout.keepoutVias);
    CHECK(keepout.layers == LayerBit(3));

    // Legacy arc: centre (0,0), start (10,0), 90 degrees -> ends at (0,10).
    const BBox outline = board->GetOutlineBoundingBox();
    CHECK(outline.minX == Approx(0).margin(1e-9));
    CHECK(outline.maxX == Approx(10));
    CHECK(outline.maxY == Approx(10));
    bool arcReachesTopLeft = false;
    for (const auto& e : board->GetOutline()) {
        if (Distance(e.end, {0, 10}) < 1e-9) arcReachesTopLeft = true;
    }
    CHECK(arcReachesTopLeft);
}

TEST_CASE("Parser: inner layers sort numerically", "[core][parser]")
{
    auto board = Parse(R"SX((kicad_pcb (layers (0 "F.Cu" signal) (10 "In10.Cu" signal) (2 "In2.Cu" signal) (31 "B.Cu" signal))))SX");
    CHECK(board->GetCopperLayerNames() == std::vector<std::string>{"F.Cu", "In2.Cu", "In10.Cu", "B.Cu"});
}

TEST_CASE("Parser: bounding box covers the board, not the origin", "[core][parser]")
{
    auto board = Parse(kLegacyBoard);
    const BBox box = board->GetBoundingBox();
    REQUIRE(box.IsValid());
    CHECK(box.maxX > 50);
    auto empty = Parse("(kicad_pcb (version 1))");
    CHECK_FALSE(empty->GetBoundingBox().IsValid());
}

TEST_CASE("Parser: errors are reported, not thrown", "[core][parser]")
{
    PcbParser parser;
    CHECK(parser.parseString("(not_a_board)") == nullptr);
    CHECK_FALSE(parser.GetLastError().empty());

    CHECK(parser.parseString("(kicad_pcb (net 1 \"x\"") == nullptr);
    CHECK_THAT(parser.GetLastError(), Catch::Contains("parse error"));

    CHECK(parser.parseFile("definitely/missing/board.kicad_pcb") == nullptr);
    CHECK_THAT(parser.GetLastError(), Catch::Contains("missing/board.kicad_pcb"));

    // Garbage numbers are skipped rather than throwing std::invalid_argument.
    auto board = parser.parseString(R"SX((kicad_pcb (net x "bad") (segment (start a b) (end 1 1) (width 0.2) (layer "F.Cu") (net 1))))SX");
    REQUIRE(board != nullptr);
    CHECK(board->GetNets().empty());
    CHECK(board->GetTracks().empty());
}

TEST_CASE("Parser (KiCad 10): nets named on items without a net table", "[core][parser]")
{
    auto board = Parse(R"SX((kicad_pcb (version 20260206) (generator "pcbnew")
  (layers (0 "F.Cu" signal) (2 "B.Cu" signal))
  (footprint "R" (layer "F.Cu") (at 10 10)
    (property "Reference" "R1" (at 0 0 0) (layer "F.SilkS"))
    (pad "1" smd rect (at -1 0) (size 1 1) (layers "F.Cu") (net "VCC"))
    (pad "2" smd rect (at 1 0) (size 1 1) (layers "F.Cu") (net "GND"))
    (pad "3" smd rect (at 3 0) (size 1 1) (layers "F.Cu"))
  )
  (segment (start 9 10) (end 5 10) (width 0.2) (layer "F.Cu") (net "VCC"))
  (via (at 5 10) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (net "GND"))
))SX");
    // Codes are handed out in order of first appearance.
    CHECK(board->FindNetCode("VCC") == 1);
    CHECK(board->FindNetCode("GND") == 2);
    CHECK(board->GetNets().size() == 2);
    CHECK(FindPad(*board, "R1", "1").netCode == 1);
    CHECK(FindPad(*board, "R1", "3").netCode == kNoNet);
    REQUIRE(board->GetTracks().size() == 1);
    CHECK(board->GetTracks()[0].netCode == 1);
    REQUIRE(board->GetVias().size() == 1);
    CHECK(board->GetVias()[0].netCode == 2);
}

TEST_CASE("Parser: project net classes, assignments and patterns", "[core][parser]")
{
    auto board = Parse(R"SX((kicad_pcb (version 20240108)
  (layers (0 "F.Cu" signal) (31 "B.Cu" signal))
  (net 0 "") (net 1 "GND") (net 2 "+3V3") (net 3 "+5V") (net 4 "USB_D+") (net 5 "SIG")
  (net 6 "LEGACY") (net 7 "SPECIAL") (net 8 "+12V")
))SX");
    const std::string project = R"({
  "board": {"design_settings": {"rules": {"min_clearance": 0.0}}},
  "net_settings": {
    "classes": [
      {"name": "Default", "clearance": 0.2, "track_width": 0.25, "via_diameter": 0.8, "via_drill": 0.4},
      {"name": "Power", "clearance": 0.3, "track_width": 1.0},
      {"name": "Old", "track_width": 0.3, "nets": ["LEGACY"]}
    ],
    "netclass_assignments": {"USB_D+": ["Power"], "SPECIAL": "Old", "+12V": ["Old"]},
    "netclass_patterns": [{"netclass": "Power", "pattern": "+*V*"}, {"netclass": "Old", "pattern": "gnd"}]
  }
})";
    std::string error;
    REQUIRE(PcbParser::ApplyProjectFile(*board, project, "test.kicad_pro", &error));

    auto classOf = [&](const char* net) {
        return board->GetNetClasses()[board->GetNetClassIndex(board->FindNetCode(net))].name;
    };
    CHECK(board->GetDesignRules().trackWidth == Approx(0.25));
    CHECK(board->GetDesignRules().source == "test.kicad_pro");
    CHECK(classOf("GND") == "Old");        // pattern, case-insensitive
    CHECK(classOf("+3V3") == "Power");     // wildcard pattern
    CHECK(classOf("+5V") == "Power");
    CHECK(classOf("USB_D+") == "Power");   // KiCad 8 assignment (list)
    CHECK(classOf("SPECIAL") == "Old");    // KiCad 7 assignment (string)
    CHECK(classOf("LEGACY") == "Old");     // KiCad 6 per-class net list
    CHECK(classOf("+12V") == "Old");       // explicit assignment beats the pattern
    CHECK(classOf("SIG") == "Default");

    // Values a class leaves out follow Default.
    const DesignRules& power = board->GetRulesForNet(board->FindNetCode("+5V"));
    CHECK(power.trackWidth == Approx(1.0));
    CHECK(power.clearance == Approx(0.3));
    CHECK(power.viaDiameter == Approx(0.8));

    CHECK_FALSE(PcbParser::ApplyProjectFile(*board, "{ not json", "bad.kicad_pro", &error));
    CHECK_FALSE(error.empty());
}
