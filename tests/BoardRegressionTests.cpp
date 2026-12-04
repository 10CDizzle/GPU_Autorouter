// Regression tests against the real boards in tests/pcb_files.
//
// The exact counts below were taken from the files themselves (grep), and the
// LED3 pad position was checked by hand against the tracks that end on it.

#include "catch2/catch.hpp"
#include "TestBoards.h"

#include <cmath>
#include <unordered_map>


namespace {

std::shared_ptr<const PcbData> Load(const std::string& relative)
{
    std::string error;
    auto board = LoadBoardCached(PcbFilePath(relative), &error);
    INFO("Load error: " << error);
    REQUIRE(board != nullptr);
    return board;
}

const PcbPad* FindPad(const PcbData& board, const std::string& ref, const std::string& number)
{
    for (const auto& pad : board.GetPads()) {
        if (pad.footprintRef == ref && pad.number == number) return &pad;
    }
    return nullptr;
}

void CheckOutline(const PcbData& board, double minX, double minY, double maxX, double maxY)
{
    const BBox box = board.GetOutlineBoundingBox();
    REQUIRE(box.IsValid());
    CHECK(box.minX == Approx(minX).margin(1e-6));
    CHECK(box.minY == Approx(minY).margin(1e-6));
    CHECK(box.maxX == Approx(maxX).margin(1e-6));
    CHECK(box.maxY == Approx(maxY).margin(1e-6));
}

/** Uniform grid of item indices for quick neighbourhood queries. */
class SpatialIndex {
public:
    explicit SpatialIndex(double cell) : m_cell(cell) {}

    void Insert(int id, const BBox& box)
    {
        for (long long ix = Cell(box.minX); ix <= Cell(box.maxX); ++ix)
            for (long long iy = Cell(box.minY); iy <= Cell(box.maxY); ++iy)
                m_buckets[Key(ix, iy)].push_back(id);
    }

    template <typename F>
    void Query(Vec2 p, F&& visit) const
    {
        auto it = m_buckets.find(Key(Cell(p.x), Cell(p.y)));
        if (it == m_buckets.end()) return;
        for (int id : it->second) visit(id);
    }

private:
    long long Cell(double v) const { return static_cast<long long>(std::floor(v / m_cell)); }
    static long long Key(long long ix, long long iy) { return (ix << 32) ^ (iy & 0xffffffffLL); }
    double m_cell;
    std::unordered_map<long long, std::vector<int>> m_buckets;
};

struct EndpointStats {
    int padOnlyEnds = 0;  // track ends not joined to another track or a via
    int onSameNetPad = 0; // ...of which land on a pad (or zone) of the same net
};

/**
 * Track ends that don't meet another track or a via must terminate on a pad
 * (or in a zone) of the same net. If pads were in the wrong place or carried
 * the wrong net code, this would collapse towards zero.
 */
EndpointStats AnalyseTrackEnds(const PcbData& board)
{
    const double tol = 1e-3;
    const auto& tracks = board.GetTracks();
    const auto& pads = board.GetPads();
    const auto& vias = board.GetVias();

    SpatialIndex trackIndex(1.0), padIndex(1.0), viaIndex(1.0);
    for (int i = 0; i < static_cast<int>(tracks.size()); ++i) {
        BBox b;
        b.Expand(tracks[i].start);
        b.Expand(tracks[i].end);
        b.Inflate(tracks[i].width * 0.5 + tol);
        trackIndex.Insert(i, b);
    }
    for (int i = 0; i < static_cast<int>(pads.size()); ++i) {
        BBox b = pads[i].GetBoundingBox();
        b.Inflate(1.0); // track half-widths
        padIndex.Insert(i, b);
    }
    for (int i = 0; i < static_cast<int>(vias.size()); ++i) {
        BBox b;
        b.Expand(vias[i].pos, vias[i].diameter * 0.5 + tol);
        viaIndex.Insert(i, b);
    }

    EndpointStats stats;
    for (int ti = 0; ti < static_cast<int>(tracks.size()); ++ti) {
        const PcbTrack& t = tracks[ti];
        for (Vec2 p : {t.start, t.end}) {
            bool joined = false;
            trackIndex.Query(p, [&](int other) {
                const PcbTrack& o = tracks[other];
                if (other != ti && o.layer == t.layer && o.netCode == t.netCode &&
                    DistancePointToSegment(p, o.start, o.end) <= o.width * 0.5 + tol) joined = true;
            });
            viaIndex.Query(p, [&](int vi) {
                const PcbVia& v = vias[vi];
                if (v.netCode == t.netCode && IsOnLayer(v.Layers(), t.layer) &&
                    Distance(p, v.pos) <= v.diameter * 0.5 + tol) joined = true;
            });
            if (joined) continue;

            ++stats.padOnlyEnds;
            bool landed = false;
            padIndex.Query(p, [&](int pi) {
                const PcbPad& pad = pads[pi];
                if (pad.netCode == t.netCode && IsOnLayer(pad.layers, t.layer) &&
                    pad.Contains(p, t.width * 0.5 + tol)) landed = true;
            });
            for (const auto& zone : board.GetZones()) {
                if (!landed && !zone.isKeepout && zone.netCode == t.netCode &&
                    IsOnLayer(zone.layers, t.layer) && PointInPolygon(p, zone.outline)) landed = true;
            }
            if (landed) ++stats.onSameNetPad;
        }
    }
    return stats;
}

} // namespace

TEST_CASE("Board: empty_board", "[core][boards]")
{
    auto board = Load("empty_board/empty_board.kicad_pcb");
    CHECK(board->GetPads().empty());
    CHECK(board->GetNets().empty());
    CHECK(board->GetRoutableNetCodes().empty());
    CHECK(board->GetOutline().size() == 4);
    CheckOutline(*board, 100, 100, 150, 150);
    CHECK(board->GetDesignRules().source.empty()); // built-in defaults
}

TEST_CASE("Board: Thermal_Camera (KiCad 7)", "[core][boards]")
{
    auto board = Load("high_density_smd/Thermal_Camera.kicad_pcb");

    CHECK(board->GetCopperLayerNames() == std::vector<std::string>{"F.Cu", "B.Cu"});
    CHECK(board->GetNets().size() == 65);   // codes 0..64
    CHECK(board->GetPads().size() == 317);  // including pads with no net
    CHECK(board->GetTracks().size() == 505);
    CHECK(board->GetVias().size() == 100);
    CHECK(board->GetZones().size() == 3);

    // KiCad 7 keeps the net classes in Thermal_Camera.kicad_pro.
    const DesignRules& rules = board->GetDesignRules();
    CHECK(rules.source == "Thermal_Camera.kicad_pro");
    CHECK(rules.clearance == Approx(0.2));
    CHECK(rules.trackWidth == Approx(0.254));
    CHECK(rules.viaDiameter == Approx(0.8));
    CHECK(rules.viaDrill == Approx(0.4));

    // Outline uses (stroke (width ..)) lines and rounded-corner arcs.
    CheckOutline(*board, 116.55, 52.0225, 196.55, 102.0225);

    // LED3 at (195.35, 69.4225) rotated -90. Tracks end exactly on both pads.
    const PcbPad* k = FindPad(*board, "LED3", "1");
    const PcbPad* a = FindPad(*board, "LED3", "2");
    REQUIRE(k != nullptr);
    REQUIRE(a != nullptr);
    CHECK(k->pos.x == Approx(195.35));
    CHECK(k->pos.y == Approx(68.635));
    CHECK(a->pos.x == Approx(195.35));
    CHECK(a->pos.y == Approx(70.21));
    CHECK(k->rotation == 270);
    CHECK(k->shape == PadShape::RoundRect);
    CHECK(board->GetNetName(k->netCode) == "Net-(LED3-K)");
    CHECK(board->GetNetName(a->netCode) == "VBUS");
}

TEST_CASE("Board: A64-OlinuXino (KiCad 4, 6 layers)", "[core][boards]")
{
    auto board = Load("mixed_components/A64-OlinuXino_Rev_D.kicad_pcb");

    CHECK(board->GetCopperLayerNames() ==
          std::vector<std::string>{"F.Cu", "In1.Cu", "In2.Cu", "In3.Cu", "In4.Cu", "B.Cu"});
    CHECK(board->GetNets().size() == 459);
    CHECK(board->GetPads().size() == 2107 - 16); // 16 paste-only apertures carry no copper
    CHECK(board->GetTracks().size() == 16995);
    CHECK(board->GetVias().size() == 1161);
    CheckOutline(*board, 100, 37.5, 190, 100);
    CHECK(board->GetNetName(1) == "+5V_EXT");

    const DesignRules& rules = board->GetDesignRules();
    CHECK(rules.source == "net_class Default");
    CHECK(rules.clearance == Approx(0.10668));
    CHECK(rules.trackWidth == Approx(0.127));
    CHECK(rules.viaDiameter == Approx(0.327));
    CHECK(rules.viaDrill == Approx(0.2));
}

TEST_CASE("Board: every sample board is geometrically consistent", "[core][boards]")
{
    const auto files = DiscoverPcbFiles();
    REQUIRE_FALSE(files.empty());

    for (const auto& path : files) {
        SECTION(BoardTestName(path))
        {
            std::string error;
            auto board = LoadBoardCached(path, &error);
            INFO("Load error: " << error);
            REQUIRE(board != nullptr);

            // Pads sit on the board (connectors may overhang the edge a little).
            const BBox outline = board->GetOutlineBoundingBox();
            if (outline.IsValid() && !board->GetPads().empty()) {
                BBox margin = outline;
                margin.Inflate(10.0);
                int inside = 0;
                for (const auto& pad : board->GetPads()) {
                    if (margin.Contains(pad.pos)) ++inside;
                }
                INFO(inside << " of " << board->GetPads().size() << " pads inside the outline (+10 mm)");
                CHECK(inside == static_cast<int>(board->GetPads().size()));
            }

            // Every pad has a known net (or none) and at least one copper layer.
            for (const auto& pad : board->GetPads()) {
                CHECK((pad.netCode == kNoNet || board->FindNet(pad.netCode) != nullptr));
                CHECK(pad.layers != 0);
            }

            if (!board->GetTracks().empty()) {
                const EndpointStats stats = AnalyseTrackEnds(*board);
                const double ratio = stats.padOnlyEnds ? double(stats.onSameNetPad) / stats.padOnlyEnds : 1.0;
                INFO(stats.onSameNetPad << " of " << stats.padOnlyEnds
                                        << " free track ends land on a same-net pad or zone");
                // Real designs have track ends on pads; tiny handmade boards may not.
                if (board->GetTracks().size() >= 20) CHECK(stats.padOnlyEnds > 0);
                CHECK(ratio >= 0.95);
            }
        }
    }
}

TEST_CASE("Board: pic_programmer (KiCad 10, nets named on items)", "[core][boards]")
{
    auto board = Load("through_hole_heavy/pic_programmer.kicad_pcb");
    // KiCad 10 has no board-level net table; nets are created as items name them.
    CHECK(board->GetNets().size() == 111);
    CHECK(board->GetRoutableNetCodes().size() == 34);
    CHECK(board->FindNetCode("VCC") > 0);
    CHECK(board->FindNetCode("GND") > 0);
    CHECK(board->GetPads().size() == 247);
    CHECK(board->GetTracks().size() == 370);
    CHECK(board->GetVias().size() == 6);
    CHECK(board->GetDesignRules().source == "pic_programmer.kicad_pro");
    // GND and VCC match the POWER class's patterns.
    CHECK(board->GetRulesForNet(board->FindNetCode("GND")).trackWidth == Approx(0.8));
    CHECK(board->GetRulesForNet(board->FindNetCode("VCC")).trackWidth == Approx(0.8));
    for (const auto& t : board->GetTracks()) {
        CHECK(t.netCode != kNoNet);
    }
}

TEST_CASE("Board: RoyalBlue54L-Feather (8 layers)", "[core][boards]")
{
    auto board = Load("multi_layer/RoyalBlue54L-Feather.kicad_pcb");
    CHECK(board->GetCopperLayerNames() == std::vector<std::string>{"F.Cu", "In1.Cu", "In2.Cu", "In3.Cu", "In4.Cu",
                                                                    "In5.Cu", "In6.Cu", "B.Cu"});
    CHECK(board->GetPads().size() == 398);
    // The debugger USB pair is assigned to USB_DIFF explicitly (the project also lists a
    // stale /USB/D+ assignment for a net that no longer exists, which is ignored).
    CHECK(board->GetRulesForNet(board->FindNetCode("/Debugger/D+")).trackWidth == Approx(0.125));
    CHECK(board->GetRulesForNet(board->FindNetCode("/Debugger/D-")).clearance == Approx(0.2032));
    CHECK(board->GetRoutableNetCodes().size() == 69);
    bool innerTrack = false;
    for (const auto& t : board->GetTracks()) innerTrack |= (t.layer > 0 && t.layer < 7);
    CHECK(innerTrack);
}

TEST_CASE("Board: no_nets", "[core][boards]")
{
    auto board = Load("no_nets/no_nets.kicad_pcb");
    CHECK(board->GetPads().size() == 6);
    CHECK(board->GetRoutableNetCodes().empty());
    for (const auto& pad : board->GetPads()) {
        CHECK(pad.netCode == kNoNet);
    }
}

TEST_CASE("Board: interf_u net classes", "[core][boards]")
{
    auto board = Load("medium_density/interf_u.kicad_pcb");
    REQUIRE(board->GetNetClasses().size() == 2);
    CHECK(board->GetDesignRules().trackWidth == Approx(0.4));
    CHECK(board->GetRulesForNet(board->FindNetCode("GND")).trackWidth == Approx(0.5));
    CHECK(board->GetRulesForNet(board->FindNetCode("VCC")).viaDiameter == Approx(1.6));
}
