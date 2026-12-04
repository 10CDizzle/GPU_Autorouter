// The GPU search against the CPU reference (AStarSearch) on real board grids
// with random congestion. Skipped when no CUDA device is usable.

#include "catch2/catch.hpp"
#include "TestBoards.h"
#include "core/AutorouterCore.h"
#include "core/PathSearch.h"
#include "core/RoutingGrid.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <random>
#include <sstream>

namespace {

struct Congestion {
    std::vector<uint16_t> usage, viaUsage;
    std::vector<float> history;
};

/** Random blobs of congestion and a sprinkle of history, as a negotiated pass would leave. */
Congestion RandomCongestion(const RoutingGrid& grid, std::mt19937& rng, int blobs)
{
    Congestion c;
    c.usage.assign(grid.CellCount(), 0);
    c.viaUsage.assign(grid.PlanarCount(), 0);
    c.history.assign(grid.CellCount(), 0.0f);
    std::uniform_int_distribution<int> px(0, grid.Width() - 1), py(0, grid.Height() - 1);
    std::uniform_real_distribution<double> radius(0.3, 1.5);
    for (int b = 0; b < blobs; ++b) {
        const int cx = px(rng), cy = py(rng);
        const int r = std::max(1, static_cast<int>(radius(rng) / grid.Pitch()));
        const int layer = static_cast<int>(rng() % grid.Layers());
        for (int y = std::max(0, cy - r); y <= std::min(grid.Height() - 1, cy + r); ++y) {
            for (int x = std::max(0, cx - r); x <= std::min(grid.Width() - 1, cx + r); ++x) {
                if ((x - cx) * (x - cx) + (y - cy) * (y - cy) > r * r) continue;
                ++c.usage[grid.Index(x, y, layer)];
                ++c.viaUsage[grid.PlanarIndex(x, y)];
            }
        }
    }
    std::uniform_real_distribution<float> h(0.0f, 2.0f);
    for (size_t i = 0; i < c.history.size(); ++i) {
        if (rng() % 10 == 0) c.history[i] = h(rng);
    }
    return c;
}

/** Cost of a path under the search cost model (no preferred directions), bends judged per step. */
double PathCost(const RoutingGrid& grid, const RoutingSettings& settings, const SearchCosts& costs,
                const std::vector<uint32_t>& path)
{
    double cost = 0.0;
    int previousDir = -1;
    for (size_t i = 1; i < path.size(); ++i) {
        const uint32_t a = path[i - 1], b = path[i];
        const int dx = grid.XOf(b) - grid.XOf(a), dy = grid.YOf(b) - grid.YOf(a);
        if (grid.LayerOf(a) != grid.LayerOf(b)) {
            cost += settings.via_cost * (1.0 + costs.presentFactor * costs.viaUsage[grid.PlanarIndex(grid.XOf(a), grid.YOf(a))]);
            previousDir = -1;
            continue;
        }
        static const int kDirs[3][3] = {{5, 6, 7}, {4, -1, 0}, {3, 2, 1}}; // [dy + 1][dx + 1]
        const int dir = kDirs[dy + 1][dx + 1];
        const double length = (dx != 0 && dy != 0) ? std::sqrt(2.0) : 1.0;
        cost += grid.Pitch() * length * (1.0 + costs.history[b]) * (1.0 + costs.presentFactor * costs.usage[b]);
        if (previousDir >= 0 && previousDir != dir) {
            const int turn = std::abs(previousDir - dir);
            cost += settings.bend_cost * std::min(turn, 8 - turn);
        }
        previousDir = dir;
    }
    return cost;
}

/** Every step is a legal move for `net` under `costs`, from a source to a target. */
void CheckPathLegal(const RoutingGrid& grid, int net, const std::vector<uint32_t>& sources,
                    const std::vector<uint32_t>& targets, const SearchCosts& costs, const std::vector<uint32_t>& path)
{
    REQUIRE_FALSE(path.empty());
    CHECK(std::find(sources.begin(), sources.end(), path.front()) != sources.end());
    CHECK(std::find(targets.begin(), targets.end(), path.back()) != targets.end());
    for (size_t i = 1; i < path.size(); ++i) {
        const uint32_t a = path[i - 1], b = path[i];
        const int x = grid.XOf(b), y = grid.YOf(b);
        INFO("step " << i << " of " << path.size());
        CHECK(grid.IsLayerAllowed(grid.LayerOf(b)));
        CHECK(grid.TrackPassable(costs.ruleSet, net, b));
        CHECK((x >= costs.windowX0 && x <= costs.windowX1 && y >= costs.windowY0 && y <= costs.windowY1));
        if (grid.LayerOf(a) != grid.LayerOf(b)) {
            CHECK((grid.XOf(a) == x && grid.YOf(a) == y));
            CHECK(grid.ViaAllowed(costs.ruleSet, net, x, y));
            if (costs.strict) CHECK(costs.viaUsage[grid.PlanarIndex(x, y)] == 0);
        } else {
            CHECK(std::abs(grid.XOf(a) - x) <= 1);
            CHECK(std::abs(grid.YOf(a) - y) <= 1);
            CHECK(a != b);
            if (costs.strict) CHECK(costs.usage[b] == 0);
        }
    }
}

struct Comparison {
    int searches = 0, found = 0;
    double cpuCost = 0.0, gpuCost = 0.0, worstRatio = 0.0;
};

Comparison CompareOnBoard(const std::string& relative, int maxPairs, bool strict, bool windowed)
{
    auto board = LoadBoardCached(PcbFilePath(relative));
    REQUIRE(board != nullptr);
    RoutingSettings settings = AutorouterCore::DefaultSettingsFor(*board);
    std::vector<NetRules> ruleSets;
    const std::vector<int> nets = board->GetRoutableNetCodes();
    for (int code : nets) {
        const NetRules rules = RulesForNet(*board, settings, code);
        if (std::find(ruleSets.begin(), ruleSets.end(), rules) == ruleSets.end()) ruleSets.push_back(rules);
    }
    RoutingGrid grid;
    std::string error;
    REQUIRE(grid.Build(*board, settings, ruleSets, error));

    settings.search_backend = SearchBackend::Cuda;
    std::string note;
    std::unique_ptr<PathSearch> gpu = CreatePathSearch(grid, settings, &note);
    INFO(note);
    REQUIRE(std::string(gpu->Name()) == "cuda");
    AStarSearch cpu(grid, settings);

    std::mt19937 rng(1234);
    const Congestion congestion = RandomCongestion(grid, rng, strict ? 60 : 300);
    // A new GPU search copies the whole maps on its first search of each rule set.

    std::map<int, std::vector<const PcbPad*>> padsByNet;
    for (const PcbPad& pad : board->GetPads()) {
        if (pad.netCode != kNoNet) padsByNet[pad.netCode].push_back(&pad);
    }

    Comparison result;
    for (int code : nets) {
        if (result.searches >= maxPairs) break;
        const auto& pads = padsByNet[code];
        const NetRules rules = RulesForNet(*board, settings, code);
        const int rs = static_cast<int>(std::find(ruleSets.begin(), ruleSets.end(), rules) - ruleSets.begin());
        const std::vector<uint32_t> sources = grid.TerminalCells(*pads[0]);
        const std::vector<uint32_t> targets = grid.TerminalCells(*pads.back());
        if (sources.empty() || targets.empty()) continue;

        SearchCosts costs;
        costs.usage = congestion.usage.data();
        costs.viaUsage = congestion.viaUsage.data();
        costs.history = congestion.history.data();
        costs.presentFactor = 0.8f;
        costs.strict = strict;
        costs.ruleSet = rs;
        if (windowed) {
            int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
            grid.NearestCell(pads[0]->pos, x0, y0);
            grid.NearestCell(pads.back()->pos, x1, y1);
            const int margin = static_cast<int>(3.0 / grid.Pitch());
            costs.windowX0 = std::min(x0, x1) - margin;
            costs.windowY0 = std::min(y0, y1) - margin;
            costs.windowX1 = std::max(x0, x1) + margin;
            costs.windowY1 = std::max(y0, y1) + margin;
        }

        std::vector<uint32_t> cpuPath, gpuPath;
        const bool cpuFound = cpu.FindPath(code, sources, targets, costs, cpuPath);
        const bool gpuFound = gpu->FindPath(code, sources, targets, costs, gpuPath);
        ++result.searches;
        INFO(relative << ": net " << board->GetNetName(code) << (strict ? " (strict)" : "") << ", "
                      << pads[0]->footprintRef << "." << pads[0]->number << " -> " << pads.back()->footprintRef
                      << "." << pads.back()->number);
        REQUIRE(cpuFound == gpuFound);
        if (!cpuFound) continue;
        ++result.found;
        CheckPathLegal(grid, code, sources, targets, costs, gpuPath);
        const double c = PathCost(grid, settings, costs, cpuPath), g = PathCost(grid, settings, costs, gpuPath);
        result.cpuCost += c;
        result.gpuCost += g;
        if (c > 0) result.worstRatio = std::max(result.worstRatio, g / c);
    }
    return result;
}

void Report(const Comparison& c)
{
    INFO(c.searches << " searches, " << c.found << " found; total cost CPU " << c.cpuCost << ", GPU " << c.gpuCost
                    << ", worst GPU/CPU ratio " << c.worstRatio);
    CHECK(c.found > 0);
    // Both search the same cost model; they differ only in how bends break ties.
    CHECK(c.gpuCost <= c.cpuCost * 1.03);
    CHECK(c.worstRatio <= 1.25);
}

} // namespace

TEST_CASE("CUDA search: agrees with the CPU A* on real boards", "[core][routing][cuda]")
{
    std::string device;
    if (!CudaSearchAvailable(&device)) {
        WARN("Skipped: " << device);
        return;
    }
    SECTION("StickHub, negotiated") { Report(CompareOnBoard("fine_pitch_smd/StickHub.kicad_pcb", 60, false, false)); }
    SECTION("StickHub, strict, windowed") { Report(CompareOnBoard("fine_pitch_smd/StickHub.kicad_pcb", 60, true, true)); }
    SECTION("interf_u (two rule sets), negotiated") { Report(CompareOnBoard("medium_density/interf_u.kicad_pcb", 40, false, false)); }
    SECTION("RoyalBlue (8 layers), negotiated") { Report(CompareOnBoard("multi_layer/RoyalBlue54L-Feather.kicad_pcb", 40, false, false)); }
}

TEST_CASE("CUDA search: incremental congestion updates reach the device", "[core][routing][cuda]")
{
    std::string device;
    if (!CudaSearchAvailable(&device)) {
        WARN("Skipped: " << device);
        return;
    }
    auto board = LoadBoardCached(PcbFilePath("fine_pitch_smd/StickHub.kicad_pcb"));
    REQUIRE(board != nullptr);
    RoutingSettings settings = AutorouterCore::DefaultSettingsFor(*board);
    const int net = board->GetRoutableNetCodes().front();
    RoutingGrid grid;
    std::string error;
    REQUIRE(grid.Build(*board, settings, {RulesForNet(*board, settings, net)}, error));
    settings.search_backend = SearchBackend::Cuda;
    auto gpu = CreatePathSearch(grid, settings);
    REQUIRE(std::string(gpu->Name()) == "cuda");

    std::vector<const PcbPad*> pads;
    for (const PcbPad& pad : board->GetPads()) {
        if (pad.netCode == net) pads.push_back(&pad);
    }
    const auto sources = grid.TerminalCells(*pads[0]);
    const auto targets = grid.TerminalCells(*pads[1]);
    std::vector<uint16_t> usage(grid.CellCount(), 0), viaUsage(grid.PlanarCount(), 0);
    std::vector<float> history(grid.CellCount(), 0.0f);
    SearchCosts costs;
    costs.usage = usage.data();
    costs.viaUsage = viaUsage.data();
    costs.history = history.data();
    costs.strict = true;

    std::vector<uint32_t> first, second;
    REQUIRE(gpu->FindPath(net, sources, targets, costs, first));
    // Block the interior of the first path (and its via sites), report it, and search again.
    std::vector<uint32_t> changed, viaChanged;
    for (size_t i = 1; i + 1 < first.size(); ++i) {
        usage[first[i]] = 1;
        changed.push_back(first[i]);
        const uint32_t planar = grid.PlanarIndex(grid.XOf(first[i]), grid.YOf(first[i]));
        viaUsage[planar] = 1;
        viaChanged.push_back(planar);
    }
    gpu->CongestionChanged(0, changed, viaChanged);
    if (gpu->FindPath(net, sources, targets, costs, second)) {
        for (size_t i = 1; i + 1 < second.size(); ++i) CHECK(usage[second[i]] == 0);
    }
    // Clearing it again restores the original route cost.
    for (uint32_t c : changed) usage[c] = 0;
    for (uint32_t c : viaChanged) viaUsage[c] = 0;
    gpu->CongestionChanged(0, changed, viaChanged);
    std::vector<uint32_t> third;
    REQUIRE(gpu->FindPath(net, sources, targets, costs, third));
    CHECK(third.size() == first.size());
}
