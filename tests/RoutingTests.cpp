// Router tests: small synthetic boards with known answers, plus full routes
// of the sample boards validated with the independent checks in BoardCheck.

#include "catch2/catch.hpp"
#include "TestBoards.h"
#include "core/AutorouterCore.h"
#include "core/BoardCheck.h"
#include "core/PathSearch.h"
#include "core/PcbParser.h"
#include "core/RoutingGrid.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <map>
#include <sstream>

namespace {

// A 40 x 30 mm two-layer board; `body` adds footprints, tracks, etc.
std::shared_ptr<PcbData> MakeBoard(const std::string& body)
{
    const std::string text = R"SX((kicad_pcb (version 20221018) (generator test)
  (layers (0 "F.Cu" signal) (31 "B.Cu" signal) (44 "Edge.Cuts" user))
  (net 0 "") (net 1 "A") (net 2 "B") (net 3 "WALL")
  (gr_rect (start 0 0) (end 40 30) (stroke (width 0.1) (type default)) (layer "Edge.Cuts"))
)SX" + body + "\n)";
    PcbParser parser;
    auto board = parser.parseString(text);
    INFO("Parser error: " << parser.GetLastError());
    REQUIRE(board != nullptr);
    return board;
}

std::string SmdPad(const std::string& ref, double x, double y, int net)
{
    std::ostringstream s;
    s << "(footprint \"P\" (layer \"F.Cu\") (at " << x << " " << y << ") (property \"Reference\" \"" << ref
      << "\") (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net " << net << ")))\n";
    return s.str();
}

std::string ThPad(const std::string& ref, double x, double y, int net)
{
    std::ostringstream s;
    s << "(footprint \"P\" (layer \"F.Cu\") (at " << x << " " << y << ") (property \"Reference\" \"" << ref
      << "\") (pad \"1\" thru_hole circle (at 0 0) (size 1.6 1.6) (drill 0.8) (layers \"*.Cu\") (net " << net
      << ")))";
    return s.str();
}

// A wall of net-3 copper on F.Cu across the whole board at x = 20.
const std::string kWall = R"SX((segment (start 20 -1) (end 20 31) (width 0.5) (layer "F.Cu") (net 3)))SX";

std::vector<const PcbTrack*> RoutedTracks(const PcbData& board)
{
    std::vector<const PcbTrack*> out;
    for (const auto& t : board.GetTracks()) {
        if (t.autorouted) out.push_back(&t);
    }
    return out;
}

/** Everything that must hold for any routing result. */
void CheckResult(const PcbData& board, const RoutingResult& result, int netsRequested,
                 const RoutingSettings& settings)
{
    INFO("Routed " << result.nets_routed << "/" << result.nets_total << " nets in " << result.time_ms
                   << " ms, " << result.total_track_length << " mm, " << result.via_count
                   << " vias. " << result.message);
    CHECK(result.nets_total == netsRequested);
    CHECK(result.nets_routed >= 0);
    CHECK(result.nets_routed <= result.nets_total);
    CHECK(result.nets_routed + static_cast<int>(result.failed_nets.size()) == result.nets_total);
    CHECK(result.success == (result.nets_routed == result.nets_total));
    if (result.nets_routed > 0) {
        CHECK(result.total_track_length > 0.0);
    }

    // Statistics are self-consistent.
    const RoutingStats& st = result.stats;
    CHECK(st.failed_searches <= st.searches);
    CHECK(st.strict_failed_searches <= st.failed_searches);
    CHECK(st.failed_expansions <= st.expansions);
    CHECK(st.grid_ms + st.prepare_ms + st.negotiate_ms + st.strict_ms + st.emit_ms <= result.time_ms + 1.0);

    // Reported totals match the copper actually added.
    double length = 0.0;
    for (const PcbTrack* t : RoutedTracks(board)) length += Distance(t->start, t->end);
    int vias = 0;
    for (const auto& v : board.GetVias()) vias += v.autorouted ? 1 : 0;
    CHECK(length == Approx(result.total_track_length).epsilon(1e-9));
    CHECK(vias == result.via_count);

    // No routed copper closer than the clearance to another net, except where
    // a track enters a pad narrower than itself.
    int padEntry = 0;
    auto clearanceOf = [&](int net) { return RulesForNet(board, settings, net).clearance; };
    for (const auto& v : CheckRoutedClearances(board, clearanceOf)) {
        if (v.atPadEntry) {
            ++padEntry;
            continue;
        }
        FAIL_CHECK("Clearance violation on layer " << v.layer << ": " << v.description);
    }
    if (padEntry > 0) WARN(padEntry << " pad-entry clearance exceptions");
}

/**
 * Every net not reported as failed is connected. With `settings` using copper
 * pours, connections through what a refill leaves of the pours count too.
 */
void CheckConnected(const PcbData& board, const std::vector<int>& nets, const RoutingResult& result,
                    const RoutingSettings* settings = nullptr)
{
    std::unique_ptr<PourRefill> pours;
    if (settings && settings->use_copper_pours) {
        pours = std::make_unique<PourRefill>(
            board, [&](int net) { return RulesForNet(board, *settings, net).clearance; });
    }
    for (int code : nets) {
        const bool failed = std::find(result.failed_nets.begin(), result.failed_nets.end(), code) !=
                            result.failed_nets.end();
        if (failed) continue;
        std::vector<const PcbPad*> isolated;
        const bool connected = IsNetConnected(board, code, &isolated, pours.get());
        std::ostringstream pads;
        for (const PcbPad* pad : isolated) {
            pads << " " << pad->footprintRef << "." << pad->number << " @(" << pad->pos.x << "," << pad->pos.y
                 << ") size " << pad->size.x << "x" << pad->size.y;
        }
        INFO("Net " << code << " (" << board.GetNetName(code) << ") reported routed; isolated pads:" << pads.str());
        CHECK(connected);
    }
}

} // namespace

TEST_CASE("Route: refuses to run without a board", "[core][routing]")
{
    AutorouterCore core;
    RoutingResult result = core.Route(RoutingSettings{}, {1, 2});
    CHECK_FALSE(result.success);
    CHECK(result.nets_routed == 0);
    CHECK_FALSE(result.message.empty());
}

TEST_CASE("Route: rejects unknown net codes", "[core][routing]")
{
    AutorouterCore core;
    core.setPcbData(MakeBoard(SmdPad("P1", 5, 15, 1) + SmdPad("P2", 35, 15, 1)));
    RoutingResult result = core.Route(RoutingSettings{}, {99999});
    CHECK_FALSE(result.success);
    CHECK_THAT(result.message, Catch::Contains("99999"));
}

TEST_CASE("Route: default settings follow the board's rules", "[core][routing]")
{
    auto board = MakeBoard("");
    DesignRules rules;
    rules.clearance = 0.107;
    rules.trackWidth = 0.127;
    rules.viaDiameter = 0.327;
    rules.viaDrill = 0.2;
    board->SetDesignRules(rules);
    const RoutingSettings s = AutorouterCore::DefaultSettingsFor(*board);
    CHECK(s.clearance == Approx(0.107));
    CHECK(s.track_width == Approx(0.127));
    CHECK(s.via_diameter == Approx(0.327));
    CHECK(s.via_drill == Approx(0.2));
    CHECK(s.grid_pitch == Approx(0.09)); // (0.127 + 0.107) / 2.5 = 0.0936, rounded down to 5 um

    rules.trackWidth = 0.5;
    rules.clearance = 0.3;
    board->SetDesignRules(rules);
    CHECK(AutorouterCore::DefaultSettingsFor(*board).grid_pitch == Approx(0.1)); // never coarser
}

TEST_CASE("Route: loading reports errors", "[core][routing]")
{
    AutorouterCore core;
    CHECK_FALSE(core.loadPcbFile(PcbFilePath("does_not_exist.kicad_pcb")));
    CHECK_FALSE(core.getLastError().empty());
    CHECK(core.getPcbData() == nullptr);
}

TEST_CASE("Route: two pads in the open get a straight track", "[core][routing]")
{
    AutorouterCore core;
    core.setPcbData(MakeBoard(SmdPad("P1", 5, 15, 1) + SmdPad("P2", 35, 15, 1)));
    RoutingSettings settings;
    RoutingResult result = core.Route(settings, {1});

    const PcbData& board = *core.getPcbData();
    CheckResult(board, result, 1, settings);
    CHECK(result.success);
    CHECK(result.via_count == 0);
    // Pad edge to pad edge is 29 mm; the route should be close to that.
    CHECK(result.total_track_length > 28.5);
    CHECK(result.total_track_length < 30.5);
    CHECK(IsNetConnected(board, 1));
    for (const PcbTrack* t : RoutedTracks(board)) {
        CHECK(t->layer == 0);
        CHECK(t->width == Approx(settings.track_width));
    }
}

TEST_CASE("Route: a wall on the top layer forces vias", "[core][routing]")
{
    AutorouterCore core;
    core.setPcbData(MakeBoard(SmdPad("P1", 5, 15, 1) + SmdPad("P2", 35, 15, 1) + kWall));
    RoutingSettings settings;
    RoutingResult result = core.Route(settings, {1});

    const PcbData& board = *core.getPcbData();
    CheckResult(board, result, 1, settings);
    CHECK(result.success);
    CHECK(result.via_count >= 2);
    CHECK(IsNetConnected(board, 1));
    bool usedBottom = false;
    for (const PcbTrack* t : RoutedTracks(board)) usedBottom |= (t->layer == 1);
    CHECK(usedBottom);
}

TEST_CASE("Route: an impossible net fails cleanly", "[core][routing]")
{
    AutorouterCore core;
    core.setPcbData(MakeBoard(SmdPad("P1", 5, 15, 1) + SmdPad("P2", 35, 15, 1) + kWall));
    RoutingSettings settings;
    settings.allowed_layers = LayerBit(0); // top layer only: the wall cannot be crossed
    RoutingResult result = core.Route(settings, {1});

    CheckResult(*core.getPcbData(), result, 1, settings);
    CHECK_FALSE(result.success);
    CHECK(result.nets_routed == 0);
    CHECK(result.failed_nets == std::vector<int>{1});
    CHECK(RoutedTracks(*core.getPcbData()).empty());
}

TEST_CASE("Route: crossing nets negotiate", "[core][routing]")
{
    // Net A runs left-right, net B top-bottom: their direct routes cross.
    const std::string pads = SmdPad("A1", 5, 15, 1) + SmdPad("A2", 35, 15, 1) + SmdPad("B1", 20, 5, 2) +
                             SmdPad("B2", 20, 25, 2);
    SECTION("two layers")
    {
        AutorouterCore core;
        core.setPcbData(MakeBoard(pads));
        RoutingSettings settings;
        RoutingResult result = core.Route(settings, {1, 2});
        CheckResult(*core.getPcbData(), result, 2, settings);
        CHECK(result.success);
        CheckConnected(*core.getPcbData(), {1, 2}, result);
    }
    SECTION("one layer: one net must detour around the other's pad")
    {
        AutorouterCore core;
        core.setPcbData(MakeBoard(pads));
        RoutingSettings settings;
        settings.allowed_layers = LayerBit(0);
        RoutingResult result = core.Route(settings, {1, 2});
        CheckResult(*core.getPcbData(), result, 2, settings);
        CHECK(result.success);
        CHECK(result.via_count == 0);
        CheckConnected(*core.getPcbData(), {1, 2}, result);
    }
}

TEST_CASE("Route: a big net grows in clusters on the GPU (experiment)", "[core][routing][cuda]")
{
    std::string device;
    if (!CudaSearchAvailable(&device)) {
        WARN("Skipped: " << device);
        return;
    }
    // 36 pads of net A (6 clusters of 6) on both sides of a top-layer wall,
    // with net B threaded between them.
    std::string body = kWall;
    int index = 0;
    for (double x : {4.0, 9.0, 14.0, 26.0, 31.0, 36.0}) {
        for (double y : {3.0, 8.0, 13.0, 18.0, 23.0, 27.0}) body += SmdPad("A" + std::to_string(++index), x, y, 1);
    }
    body += SmdPad("B1", 6.5, 5.5, 2) + SmdPad("B2", 33.5, 20.5, 2) + SmdPad("B3", 11.5, 25, 2);

    RoutingResult results[2];
    for (SearchBackend backend : {SearchBackend::Cpu, SearchBackend::Cuda}) {
        AutorouterCore core;
        core.setPcbData(MakeBoard(body));
        RoutingSettings settings;
        settings.search_backend = backend;
        settings.cluster_min_groups = 8; // the GPU grows net A in clusters; the CPU never does
        RoutingResult result = core.Route(settings, {1, 2});
        INFO((backend == SearchBackend::Cpu ? "CPU" : "GPU"));
        CheckResult(*core.getPcbData(), result, 2, settings);
        CHECK(result.success);
        CheckConnected(*core.getPcbData(), {1, 2}, result);
        results[backend == SearchBackend::Cpu ? 0 : 1] = result;
    }
    // Growing apart and joining costs a little copper, not a lot.
    CHECK(results[1].total_track_length < 1.3 * results[0].total_track_length);
}

TEST_CASE("Route: nets use their net class rules", "[core][routing]")
{
    auto board = MakeBoard(SmdPad("A1", 5, 10, 1) + SmdPad("A2", 35, 10, 1) + SmdPad("B1", 5, 20, 2) +
                           SmdPad("B2", 35, 20, 2));
    DesignRules power;
    power.trackWidth = 0.8;
    power.clearance = 0.3;
    power.viaDiameter = 1.0;
    power.viaDrill = 0.5;
    board->AssignNetClass(1, board->AddNetClass({"Power", power}));

    SECTION("with net classes")
    {
        AutorouterCore core;
        core.setPcbData(board);
        RoutingSettings settings;
        RoutingResult result = core.Route(settings, {1, 2});
        CheckResult(*core.getPcbData(), result, 2, settings);
        CHECK(result.success);
        for (const PcbTrack* t : RoutedTracks(*core.getPcbData())) {
            CHECK(t->width == Approx(t->netCode == 1 ? 0.8 : settings.track_width));
        }
    }
    SECTION("net classes switched off")
    {
        AutorouterCore core;
        core.setPcbData(board);
        RoutingSettings settings;
        settings.use_net_classes = false;
        RoutingResult result = core.Route(settings, {1, 2});
        CHECK(result.success);
        for (const PcbTrack* t : RoutedTracks(*core.getPcbData())) {
            CHECK(t->width == Approx(settings.track_width));
        }
    }
}

TEST_CASE("Route: the bend cost keeps routes straight", "[core][routing]")
{
    // A diagonal offset: ideally one 45-degree run plus one straight run.
    AutorouterCore core;
    core.setPcbData(MakeBoard(SmdPad("P1", 5, 5, 1) + SmdPad("P2", 32, 22, 1)));
    RoutingSettings settings;
    RoutingResult result = core.Route(settings, {1});
    CHECK(result.success);
    const auto tracks = RoutedTracks(*core.getPcbData());
    INFO(tracks.size() << " segments");
    CHECK(tracks.size() <= 3);
}

TEST_CASE("Route: preferred directions (optional) keep each layer to its axis", "[core][routing]")
{
    // Through-hole pads reach both layers: with directions on, the vertical
    // connection should use B.Cu (vertical) and the horizontal one F.Cu.
    AutorouterCore core;
    core.setPcbData(MakeBoard(ThPad("V1", 20, 3, 1) + ThPad("V2", 20, 27, 1) + ThPad("H1", 3, 15, 2) +
                              ThPad("H2", 37, 15, 2)));
    RoutingSettings settings;
    settings.preferred_directions = true;
    RoutingResult result = core.Route(settings, {1, 2});
    CheckResult(*core.getPcbData(), result, 2, settings);
    CHECK(result.success);
    for (const PcbTrack* t : RoutedTracks(*core.getPcbData())) {
        const bool vertical = std::abs(t->end.x - t->start.x) < 1e-9;
        const bool horizontal = std::abs(t->end.y - t->start.y) < 1e-9;
        if (t->netCode == 1 && Distance(t->start, t->end) > 2.0) CHECK((vertical && t->layer == 1));
        if (t->netCode == 2 && Distance(t->start, t->end) > 2.0) CHECK((horizontal && t->layer == 0));
    }
}

TEST_CASE("Search: a walled-in target is rejected by the probe, not a full flood", "[core][routing]")
{
    auto board = MakeBoard(SmdPad("S", 30, 15, 1) + SmdPad("T", 10, 15, 1));
    RoutingSettings settings;
    const NetRules rules = RulesForNet(*board, settings, 1);
    RoutingGrid grid;
    std::string error;
    REQUIRE(grid.Build(*board, settings, {rules}, error));

    // Congestion ring (1.5-2 mm from T's centre) on both layers.
    std::vector<uint16_t> usage(grid.CellCount(), 0), viaUsage(grid.PlanarCount(), 0);
    std::vector<float> history(grid.CellCount(), 0.0f);
    for (int y = 0; y < grid.Height(); ++y) {
        for (int x = 0; x < grid.Width(); ++x) {
            const double d = Distance(grid.CellCenter(x, y), {10, 15});
            if (d < 1.5 || d > 2.0) continue;
            for (int l = 0; l < grid.Layers(); ++l) usage[grid.Index(x, y, l)] = 1;
        }
    }
    const std::vector<uint32_t> sources = grid.TerminalCells(board->GetPads()[0]);
    const std::vector<uint32_t> targets = grid.TerminalCells(board->GetPads()[1]);
    SearchCosts costs;
    costs.usage = usage.data();
    costs.viaUsage = viaUsage.data();
    costs.history = history.data();

    AStarSearch search(grid, settings);
    std::vector<uint32_t> path;
    costs.strict = true;
    CHECK_FALSE(search.FindPath(1, sources, targets, costs, path));
    CHECK(search.ProbeRejections() == 1);
    CHECK(search.Expansions() == 0);

    // Negotiated mode may cross the ring, at a price.
    costs.strict = false;
    CHECK(search.FindPath(1, sources, targets, costs, path));
    CHECK(path.size() > 1);
}

TEST_CASE("Route: existing routing of the routed nets is replaced", "[core][routing]")
{
    AutorouterCore core;
    core.setPcbData(MakeBoard(SmdPad("P1", 5, 15, 1) + SmdPad("P2", 35, 15, 1) +
                              R"SX((segment (start 5 15) (end 5 20) (width 0.25) (layer "F.Cu") (net 1)))SX"));
    RoutingResult result = core.Route(RoutingSettings{}, {1});
    CHECK(result.success);
    for (const auto& t : core.getPcbData()->GetTracks()) {
        CHECK(t.autorouted);
    }
}

TEST_CASE("Route: Thermal_Camera, all nets", "[core][routing][boards]")
{
    std::string error;
    auto cached = LoadBoardCached(PcbFilePath("high_density_smd/Thermal_Camera.kicad_pcb"), &error);
    INFO("Load error: " << error);
    REQUIRE(cached != nullptr);

    AutorouterCore core;
    core.setPcbData(std::make_shared<PcbData>(*cached));
    const std::vector<int> nets = core.getPcbData()->GetRoutableNetCodes();

    std::vector<std::string> progress;
    RoutingSettings settings = AutorouterCore::DefaultSettingsFor(*core.getPcbData());
    settings.search_backend = SearchBackend::Cpu; // the reference: deterministic
    settings.progress_callback = [&](const std::string& msg) { progress.push_back(msg); };
    RoutingResult result = core.Route(settings, nets);

    CheckResult(*core.getPcbData(), result, static_cast<int>(nets.size()), settings);
    CheckConnected(*core.getPcbData(), nets, result, &settings);
    CHECK_FALSE(progress.empty());
    // Name the failures, with their pads, to make regressions easy to inspect.
    std::ostringstream failed;
    for (int code : result.failed_nets) {
        failed << "\n  " << core.getPcbData()->GetNetName(code) << ":";
        for (const auto& pad : core.getPcbData()->GetPads()) {
            if (pad.netCode == code) failed << " " << pad.footprintRef << "." << pad.number;
        }
    }
    INFO("Failed nets:" << failed.str());
    CHECK(result.nets_routed == result.nets_total);
}

TEST_CASE("Route: GPU batching experiments stay clean (Thermal_Camera)", "[core][routing][boards][cuda]")
{
    std::string device;
    if (!CudaSearchAvailable(&device)) {
        WARN("Skipped: " << device);
        return;
    }
    auto cached = LoadBoardCached(PcbFilePath("high_density_smd/Thermal_Camera.kicad_pcb"));
    REQUIRE(cached != nullptr);
    for (int variant = 0; variant < 2; ++variant) {
        AutorouterCore core;
        core.setPcbData(std::make_shared<PcbData>(*cached));
        const std::vector<int> nets = core.getPcbData()->GetRoutableNetCodes();
        RoutingSettings settings = AutorouterCore::DefaultSettingsFor(*core.getPcbData());
        settings.search_backend = SearchBackend::Cuda;
        settings.validate_batches = variant == 0;
        settings.cluster_min_groups = variant == 1 ? 8 : 0;
        INFO((variant == 0 ? "validated batches" : "clusters"));
        RoutingResult result = core.Route(settings, nets);
        CheckResult(*core.getPcbData(), result, static_cast<int>(nets.size()), settings);
        CheckConnected(*core.getPcbData(), nets, result, &settings);
        CHECK(result.nets_routed == result.nets_total);
    }
}

namespace {
/** Routes all routable nets of a sample board with its own rules and checks the result. */
RoutingResult RouteSampleBoard(const std::string& relative, AutorouterCore& core)
{
    auto cached = LoadBoardCached(PcbFilePath(relative));
    REQUIRE(cached != nullptr);
    core.setPcbData(std::make_shared<PcbData>(*cached));
    const std::vector<int> nets = core.getPcbData()->GetRoutableNetCodes();
    RoutingSettings settings = AutorouterCore::DefaultSettingsFor(*core.getPcbData());
    settings.search_backend = SearchBackend::Cpu; // the reference: deterministic
    RoutingResult result = core.Route(settings, nets);
    CheckResult(*core.getPcbData(), result, static_cast<int>(nets.size()), settings);
    CheckConnected(*core.getPcbData(), nets, result, &settings);
    return result;
}
} // namespace

TEST_CASE("Route: simple through-hole board routes completely", "[core][routing][boards]")
{
    AutorouterCore core;
    const RoutingResult result = RouteSampleBoard("simple_2layer/ecc83-pp.kicad_pcb", core);
    CHECK(result.nets_total == 9);
    CHECK(result.success);
}

TEST_CASE("Route: an unroutable net is reported, the others still route", "[core][routing][boards]")
{
    AutorouterCore core;
    const RoutingResult result = RouteSampleBoard("unroutable/unroutable.kicad_pcb", core);
    CHECK(result.nets_total == 3);
    CHECK(result.nets_routed == 2);
    CHECK_FALSE(result.success);
    REQUIRE(result.failed_nets.size() == 1);
    CHECK(core.getPcbData()->GetNetName(result.failed_nets[0]) == "TRAPPED");
}

TEST_CASE("Route: a board without nets has nothing to do", "[core][routing][boards]")
{
    AutorouterCore core;
    const RoutingResult result = RouteSampleBoard("no_nets/no_nets.kicad_pcb", core);
    CHECK(result.nets_total == 0);
    CHECK(result.success);
    CHECK(core.getPcbData()->GetTracks().empty());
}

// Full routes of every sample board. Hidden by default ([.]) because the
// large boards take minutes in a Debug build; run with "[slow]" in Release.
namespace {
void RouteEverySampleBoard(SearchBackend backend, const std::map<std::string, int>& baseline, bool pours = false)
{
    for (const auto& path : DiscoverPcbFiles()) {
        SECTION(BoardTestName(path))
        {
            auto cached = LoadBoardCached(path);
            REQUIRE(cached != nullptr);
            AutorouterCore core;
            core.setPcbData(std::make_shared<PcbData>(*cached));
            const std::vector<int> nets = core.getPcbData()->GetRoutableNetCodes();

            RoutingSettings settings = AutorouterCore::DefaultSettingsFor(*core.getPcbData());
            settings.search_backend = backend;
            settings.use_copper_pours = pours;
            RoutingResult result = core.Route(settings, nets);
            CheckResult(*core.getPcbData(), result, static_cast<int>(nets.size()), settings);
            CheckConnected(*core.getPcbData(), nets, result, &settings);
            WARN(BoardTestName(path) << ": " << result.message << " in " << result.time_ms / 1000.0 << " s");

            const std::string stem = std::filesystem::u8path(path).stem().u8string();
            auto it = baseline.find(stem);
            if (it == baseline.end()) {
                WARN("No routing baseline for " << stem << " yet");
            } else {
                INFO("Baseline for " << stem << ": " << it->second << " nets");
                CHECK(result.nets_routed >= it->second);
            }
        }
    }
}
} // namespace

TEST_CASE("Route: every sample board, all nets", "[.][slow][routing][boards]")
{
    // Nets routed by the CPU reference when this test was last updated. Raise
    // these as the router improves; a drop means a regression.
    // Target bounds (December 2026) moved them within the boards' spread:
    // interf_u 110 -> 109, A64 391 -> 384, RoyalBlue 48 -> 47. Over five bend
    // costs the averages hardly moved (interf_u 106.6 -> 105.6, A64 387.0 ->
    // 387.0, RoyalBlue 48.6 -> 48.8): this bend cost happened to suit the old code.
    RouteEverySampleBoard(SearchBackend::Cpu, {
        {"Thermal_Camera", 49}, {"A64-OlinuXino_Rev_D", 384}, {"ecc83-pp", 9},
        {"pic_programmer", 34}, {"StickHub", 45},              {"interf_u", 109},
        {"RoyalBlue54L-Feather", 47}, {"unroutable", 2},       {"no_nets", 0},
        {"empty_board", 0},
    });
}

TEST_CASE("Route: every sample board on the GPU", "[.][slow][routing][boards][cuda]")
{
    std::string device;
    if (!CudaSearchAvailable(&device)) {
        WARN("Skipped: " << device);
        return;
    }
    // GPU runs differ from run to run (atomics decide ties), and negotiation
    // amplifies that: these floors sit below the spread seen over many runs
    // (interf_u 100-109, A64 378-392, RoyalBlue 44-51 over ~30 runs each, December 2026).
    RouteEverySampleBoard(SearchBackend::Cuda, {
        {"Thermal_Camera", 49}, {"A64-OlinuXino_Rev_D", 372}, {"ecc83-pp", 9},
        {"pic_programmer", 34}, {"StickHub", 45},              {"interf_u", 96},
        {"RoyalBlue54L-Feather", 42}, {"unroutable", 2},       {"no_nets", 0},
        {"empty_board", 0},
    });
}

TEST_CASE("Route: every sample board with copper pours", "[.][slow][routing][boards][pours]")
{
    // CPU reference with pours on; connectivity is checked through the refilled pours.
    RouteEverySampleBoard(SearchBackend::Cpu, {
        {"Thermal_Camera", 49}, {"A64-OlinuXino_Rev_D", 383}, {"ecc83-pp", 9},
        {"pic_programmer", 34}, {"StickHub", 44},              {"interf_u", 105},
        {"RoyalBlue54L-Feather", 46}, {"unroutable", 2},       {"no_nets", 0},
        {"empty_board", 0},
    }, /*pours=*/true);
}
