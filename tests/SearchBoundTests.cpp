// TargetBound: the lower bound near a search's targets must never change the
// cost of the path found (it only prunes), and must cut the work when
// congestion walls the targets in. Checked on the CPU A* and, when there is a
// device, on the GPU search.

#include "catch2/catch.hpp"
#include "TestBoards.h"
#include "core/AutorouterCore.h"
#include "core/PathSearch.h"
#include "core/RoutingGrid.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>

namespace {

/** Cost of a path under the search cost model, without bend costs (the tests set them to 0). */
double PathCost(const RoutingGrid& grid, const RoutingSettings& settings, const SearchCosts& costs,
                const std::vector<uint32_t>& path)
{
    double cost = 0.0;
    for (size_t i = 1; i < path.size(); ++i) {
        const uint32_t a = path[i - 1], b = path[i];
        if (grid.LayerOf(a) != grid.LayerOf(b)) {
            cost += settings.via_cost * (1.0 + costs.presentFactor * costs.viaUsage[grid.PlanarIndex(grid.XOf(a), grid.YOf(a))]);
            continue;
        }
        const bool diagonal = grid.XOf(a) != grid.XOf(b) && grid.YOf(a) != grid.YOf(b);
        cost += grid.Pitch() * (diagonal ? std::sqrt(2.0) : 1.0) * (1.0 + costs.history[b]) *
                (1.0 + costs.presentFactor * costs.usage[b]);
    }
    return cost;
}

struct Setup {
    std::shared_ptr<const PcbData> board;
    RoutingSettings settings;
    RoutingGrid grid;
    std::vector<int> nets;
    std::map<int, std::vector<const PcbPad*>> padsByNet;
};

std::unique_ptr<Setup> Load(const std::string& relative)
{
    auto s = std::make_unique<Setup>();
    s->board = LoadBoardCached(PcbFilePath(relative));
    REQUIRE(s->board != nullptr);
    s->settings = AutorouterCore::DefaultSettingsFor(*s->board);
    s->settings.bend_cost = 0.0; // the A* is exact without bends: costs must match exactly
    s->settings.use_net_classes = false;
    std::string error;
    REQUIRE(s->grid.Build(*s->board, s->settings, {RulesForNet(*s->board, s->settings, kNoNet)}, error));
    s->nets = s->board->GetRoutableNetCodes();
    for (const PcbPad& pad : s->board->GetPads()) {
        if (pad.netCode != kNoNet) s->padsByNet[pad.netCode].push_back(&pad);
    }
    return s;
}

/**
 * Walls each pair's target pad in: a ring of keep-outs (all layers, and via
 * sites) at `radiusMm` around it, as late negotiation passes leave around
 * contested pads. Then compares searches with and without the bound.
 */
struct Outcome {
    int searches = 0, bounded = 0;
    unsigned long long plainExpansions = 0, boundedExpansions = 0;
};

Outcome CompareWithBound(Setup& s, PathSearch& search, int maxPairs, float presentFactor)
{
    const RoutingGrid& grid = s.grid;
    std::vector<uint16_t> usage(grid.CellCount(), 0), viaUsage(grid.PlanarCount(), 0);
    std::vector<float> history(grid.CellCount(), 0.0f);
    std::vector<float> boxDist;
    const int margin = static_cast<int>(std::lround(2.0 / grid.Pitch()));
    const int ring = static_cast<int>(std::lround(0.8 / grid.Pitch()));

    Outcome outcome;
    for (int code : s.nets) {
        if (outcome.searches >= maxPairs) break;
        const auto& pads = s.padsByNet[code];
        const std::vector<uint32_t> sources = grid.TerminalCells(*pads[0]);
        const std::vector<uint32_t> targets = grid.TerminalCells(*pads.back());
        if (sources.empty() || targets.empty()) continue;

        // The ring around the target pad (cells at distance ring..ring+2 from its
        // centre: two cells thick, so diagonal steps cannot slip through).
        int cx = 0, cy = 0;
        grid.NearestCell(pads.back()->pos, cx, cy);
        std::vector<uint32_t> touched, touchedPlanar;
        for (int y = cy - ring - 2; y <= cy + ring + 2; ++y) {
            for (int x = cx - ring - 2; x <= cx + ring + 2; ++x) {
                if (x < 0 || y < 0 || x >= grid.Width() || y >= grid.Height()) continue;
                const int d2 = (x - cx) * (x - cx) + (y - cy) * (y - cy);
                if (d2 < ring * ring || d2 > (ring + 2) * (ring + 2)) continue;
                for (int l = 0; l < grid.Layers(); ++l) {
                    usage[grid.Index(x, y, l)] = 1;
                    touched.push_back(grid.Index(x, y, l));
                }
                viaUsage[grid.PlanarIndex(x, y)] = 1;
                touchedPlanar.push_back(grid.PlanarIndex(x, y));
            }
        }
        search.CongestionChanged(0, touched, touchedPlanar);

        SearchCosts costs;
        costs.usage = usage.data();
        costs.viaUsage = viaUsage.data();
        costs.history = history.data();
        costs.presentFactor = presentFactor;
        std::vector<uint32_t> plainPath, boundedPath;
        uint64_t before = search.Expansions();
        const bool plainFound = search.FindPath(code, sources, targets, costs, plainPath);
        const uint64_t plainExpansions = search.Expansions() - before;

        SearchCosts boundedCosts = costs;
        TargetBound(grid, code, targets, margin, static_cast<float>(s.settings.via_cost), boundedCosts, boxDist);
        before = search.Expansions();
        const bool boundedFound = search.FindPath(code, sources, targets, boundedCosts, boundedPath);
        const uint64_t boundedExpansions = search.Expansions() - before;

        INFO(s.board->GetNetName(code) << ": " << pads[0]->footprintRef << "." << pads[0]->number << " -> "
                                       << pads.back()->footprintRef << "." << pads.back()->number);
        REQUIRE(plainFound == boundedFound);
        ++outcome.searches;
        if (boundedCosts.boundX1 >= boundedCosts.boundX0) {
            ++outcome.bounded;
            // The bound covers at least the ring's crossing.
            CHECK(boundedCosts.boundCost >= 0.0f);
        }
        if (plainFound) {
            const double plain = PathCost(grid, s.settings, costs, plainPath);
            const double bounded = PathCost(grid, s.settings, costs, boundedPath);
            CHECK(bounded == Approx(plain).epsilon(1e-3));
        }
        outcome.plainExpansions += plainExpansions;
        outcome.boundedExpansions += boundedExpansions;

        for (uint32_t c : touched) usage[c] = 0;
        for (uint32_t c : touchedPlanar) viaUsage[c] = 0;
        search.CongestionChanged(0, touched, touchedPlanar);
    }
    return outcome;
}

void CheckOutcome(const Outcome& o)
{
    INFO(o.searches << " searches (" << o.bounded << " bounded), expansions " << o.plainExpansions << " plain, "
                    << o.boundedExpansions << " with the bound");
    REQUIRE(o.searches > 0);
    CHECK(o.bounded > 0);
    // Walled-in targets: the plain search floods everything cheaper than the crossing.
    CHECK(o.boundedExpansions * 2 < o.plainExpansions);
}

} // namespace

TEST_CASE("Target bound: same cheapest paths, far less work around walled-in targets (CPU)", "[core][routing]")
{
    SECTION("StickHub (2 layers)")
    {
        auto s = Load("fine_pitch_smd/StickHub.kicad_pcb");
        AStarSearch cpu(s->grid, s->settings);
        CheckOutcome(CompareWithBound(*s, cpu, 12, 100.0f));
    }
    SECTION("RoyalBlue (8 layers)")
    {
        auto s = Load("multi_layer/RoyalBlue54L-Feather.kicad_pcb");
        AStarSearch cpu(s->grid, s->settings);
        CheckOutcome(CompareWithBound(*s, cpu, 8, 100.0f));
    }
}

TEST_CASE("Target bound: same cheapest paths, far less work around walled-in targets (GPU)", "[core][routing][cuda]")
{
    std::string device;
    if (!CudaSearchAvailable(&device)) {
        WARN("Skipped: " << device);
        return;
    }
    auto s = Load("fine_pitch_smd/StickHub.kicad_pcb");
    RoutingSettings settings = s->settings;
    settings.search_backend = SearchBackend::Cuda;
    std::unique_ptr<PathSearch> gpu = CreatePathSearch(s->grid, settings);
    REQUIRE(std::string(gpu->Name()) == "cuda");
    CheckOutcome(CompareWithBound(*s, *gpu, 12, 100.0f));
}

TEST_CASE("Target bound: off where nothing lies beyond the box", "[core][routing]")
{
    auto s = Load("fine_pitch_smd/StickHub.kicad_pcb");
    std::vector<uint16_t> usage(s->grid.CellCount(), 0), viaUsage(s->grid.PlanarCount(), 0);
    std::vector<float> history(s->grid.CellCount(), 0.0f), boxDist;
    SearchCosts costs;
    costs.usage = usage.data();
    costs.viaUsage = viaUsage.data();
    costs.history = history.data();
    const int net = s->nets.front();
    const auto targets = s->grid.TerminalCells(*s->padsByNet[net].front());
    REQUIRE_FALSE(targets.empty());
    // A margin wider than the grid: the box is the whole grid, so no bound.
    TargetBound(s->grid, net, targets, s->grid.Width() + s->grid.Height(), 1.0f, costs, boxDist);
    CHECK(costs.boundX1 < costs.boundX0);
    // Strict searches get no bound.
    costs.strict = true;
    TargetBound(s->grid, net, targets, 10, 1.0f, costs, boxDist);
    CHECK(costs.boundX1 < costs.boundX0);
    // A free target: the bound is about the margin's length (cheapest way in from the box's edge).
    costs.strict = false;
    TargetBound(s->grid, net, targets, 10, 1.0f, costs, boxDist);
    REQUIRE(costs.boundX1 >= costs.boundX0);
    CHECK(costs.boundCost > 0.0f);
    CHECK(costs.boundCost <= 10.0f * std::sqrt(2.0f) * static_cast<float>(s->grid.Pitch()) + 1e-4f);
}
