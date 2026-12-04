// RouteBoard: command-line driver for the core library (no wxWidgets).
//
//   RouteBoard <board.kicad_pcb> [--out-dir DIR] [--passes N] [--pitch MM] [--no-route]
//              [--via-cost MM] [--bend-cost MM] [--wrong-way F] [--directions|--no-directions] [--no-net-classes]
//              [--gpu|--cpu] [--pours|--no-pours] [--target-bound MM] [--keep-routing] [--save-board]
//
// Prints a summary of the board, routes every routable net with the board's
// own design rules, checks the result (clearance + connectivity) and writes
// <name>_before.svg / <name>_after.svg into DIR (default: current directory).
// --keep-routing keeps the nets' existing tracks and vias and routes only the
// connections they leave open. --save-board also writes the routed board as
// DIR/<name>_routed.kicad_pcb.

#include "core/AutorouterCore.h"
#include "core/BoardCheck.h"
#include "core/PathSearch.h"
#include "core/PcbData.h"
#include "core/PcbWriter.h"
#include "core/SvgExport.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>

namespace fs = std::filesystem;

namespace {
int Usage()
{
    std::cerr << "usage: RouteBoard <board.kicad_pcb> [--out-dir DIR] [--passes N] [--pitch MM] [--no-route]\n"
                 "                  [--via-cost MM] [--bend-cost MM] [--wrong-way F] [--directions|--no-directions]\n"
                 "                  [--no-net-classes] [--gpu|--cpu] [--pours|--no-pours] [--target-bound MM]\n"
                 "                  [--keep-routing] [--save-board]\n";
    return 2;
}

std::string Fmt(const char* format, double a, double b = 0, double c = 0, double d = 0)
{
    char buffer[256];
    std::snprintf(buffer, sizeof(buffer), format, a, b, c, d);
    return buffer;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 2) return Usage();
    std::string boardPath = argv[1];
    fs::path outDir = ".";
    int passes = -1;
    double pitch = -1.0;
    bool route = true;
    double viaCost = -1, bendCost = -1, wrongWay = -1, targetBound = -1;
    int directions = -1; // -1: keep the default, 0: off, 1: on
    bool netClasses = true;
    bool saveBoard = false;
    bool keepRouting = false;
    int poursOption = -1; // -1: keep the default, 0: off, 1: on
    SearchBackend backend = SearchBackend::Auto; // the GPU if there is one
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--out-dir" && i + 1 < argc) outDir = fs::u8path(argv[++i]);
        else if (arg == "--passes" && i + 1 < argc) passes = std::atoi(argv[++i]);
        else if (arg == "--pitch" && i + 1 < argc) pitch = std::atof(argv[++i]);
        else if (arg == "--no-route") route = false;
        else if (arg == "--via-cost" && i + 1 < argc) viaCost = std::atof(argv[++i]);
        else if (arg == "--bend-cost" && i + 1 < argc) bendCost = std::atof(argv[++i]);
        else if (arg == "--wrong-way" && i + 1 < argc) wrongWay = std::atof(argv[++i]);
        else if (arg == "--no-directions") directions = 0;
        else if (arg == "--directions") directions = 1;
        else if (arg == "--no-net-classes") netClasses = false;
        else if (arg == "--gpu") backend = SearchBackend::Cuda;
        else if (arg == "--cpu") backend = SearchBackend::Cpu;
        else if (arg == "--no-pours") poursOption = 0;
        else if (arg == "--pours") poursOption = 1;
        else if (arg == "--save-board") saveBoard = true;
        else if (arg == "--target-bound" && i + 1 < argc) targetBound = std::atof(argv[++i]);
        else if (arg == "--keep-routing") keepRouting = true;
        else return Usage();
    }

    AutorouterCore core;
    if (!core.loadPcbFile(boardPath)) {
        std::cerr << "error: " << core.getLastError() << "\n";
        return 1;
    }
    PcbData& board = *core.getPcbData();
    const std::string name = fs::u8path(boardPath).stem().u8string();

    // --- Summary ---------------------------------------------------------
    const std::vector<int> nets = board.GetRoutableNetCodes();
    const DesignRules& rules = board.GetDesignRules();
    const BBox outline = board.GetOutlineBoundingBox();
    size_t fillIslands = 0;
    for (const auto& z : board.GetZones()) fillIslands += z.fills.size();
    std::string layerNames;
    for (const auto& l : board.GetCopperLayerNames()) layerNames += (layerNames.empty() ? "" : " ") + l;
    std::cout << "Board:   " << name << "\n"
              << "Layers:  " << board.GetCopperLayerCount() << " (" << layerNames << ")\n"
              << "Size:    " << (outline.IsValid() ? Fmt("%.1f x %.1f mm", outline.Width(), outline.Height()) : "no outline") << "\n"
              << "Items:   " << board.GetPads().size() << " pads, " << board.GetTracks().size() << " tracks, "
              << board.GetVias().size() << " vias, " << board.GetZones().size() << " zones (" << fillIslands
              << " filled islands)\n"
              << "Nets:    " << board.GetNets().size() << " declared, " << nets.size() << " routable\n"
              << "Rules:   " << Fmt("track %.3f, clearance %.3f, via %.3f/%.3f mm", rules.trackWidth, rules.clearance,
                                    rules.viaDiameter, rules.viaDrill)
              << " (" << (rules.source.empty() ? "built-in defaults" : rules.source) << ")\n";

    fs::create_directories(outDir);
    SvgOptions before;
    before.title = name + " - original";
    before.subtitle = {std::to_string(board.GetTracks().size()) + " tracks, " + std::to_string(board.GetVias().size()) +
                       " vias as designed"};
    WriteBoardSvg(board, (outDir / (name + "_before.svg")).u8string(), before);

    if (!route) return 0;

    // --- Route -----------------------------------------------------------
    RoutingSettings settings = AutorouterCore::DefaultSettingsFor(board);
    if (passes > 0) settings.routing_passes = passes;
    std::string gpu;
    const bool haveGpu = CudaSearchAvailable(&gpu);
    if (pitch > 0) settings.grid_pitch = pitch;
    if (viaCost >= 0) settings.via_cost = viaCost;
    if (bendCost >= 0) settings.bend_cost = bendCost;
    if (wrongWay >= 0) settings.wrong_way_factor = wrongWay;
    if (directions >= 0) settings.preferred_directions = directions == 1;
    settings.use_net_classes = netClasses;
    settings.search_backend = backend;
    if (poursOption >= 0) settings.use_copper_pours = poursOption == 1;
    if (targetBound >= 0) settings.target_bound_mm = targetBound;
    settings.remove_existing_routing = !keepRouting;
    settings.progress_callback = [](const std::string& msg) { std::cout << "  " << msg << "\n"; };
    const bool onGpu = backend != SearchBackend::Cpu && haveGpu;
    std::cout << "Routing: " << nets.size() << " nets, grid " << Fmt("%.3f", settings.grid_pitch) << " mm, "
              << settings.routing_passes << " passes, searching on the " << (onGpu ? "GPU (" + gpu + ")" : "CPU")
              << "\n";
    const RoutingResult result = core.Route(settings, nets);

    // --- Check -----------------------------------------------------------
    int violations = 0, padEntry = 0, disconnected = 0;
    auto clearanceOf = [&](int net) { return RulesForNet(board, settings, net).clearance; };
    for (const auto& v : CheckRoutedClearances(board, clearanceOf)) {
        (v.atPadEntry ? padEntry : violations)++;
        if (!v.atPadEntry) {
            std::cout << "Violation: " << v.description << Fmt(" at (%.3f, %.3f), gap %.4f < %.4f mm", v.location.x,
                                                                v.location.y, v.gap, v.required)
                      << "\n";
        }
    }
    // Pours connect through what a refill would leave of them (checked independently).
    std::unique_ptr<PourRefill> pours;
    if (settings.use_copper_pours) pours = std::make_unique<PourRefill>(board, clearanceOf);
    std::vector<int> unrouted = result.failed_nets;
    for (int code : nets) {
        bool failed = false;
        for (int f : result.failed_nets) failed |= (f == code);
        if (!failed && !IsNetConnected(board, code, nullptr, pours.get())) {
            ++disconnected;
            unrouted.push_back(code);
        }
    }
    const double pct = nets.empty() ? 100.0 : 100.0 * result.nets_routed / nets.size();
    std::cout << "Result:  " << result.message << Fmt(" (%.1f%%) in %.2f s", pct, result.time_ms / 1000.0) << "\n"
              << "Check:   " << violations << " clearance violations, " << padEntry << " pad-entry exceptions, "
              << disconnected << " routed nets not connected\n";
    if (!result.failed_nets.empty()) {
        std::string names;
        for (int code : result.failed_nets) names += (names.empty() ? "" : ", ") + board.GetNetName(code);
        std::cout << "Failed:  " << names << "\n";
    }
    if (std::getenv("AUTOROUTER_POUR_DEBUG")) {
        for (int code : unrouted) {
            std::vector<const PcbPad*> isolated;
            IsNetConnected(board, code, &isolated, pours.get());
            std::string list;
            for (const PcbPad* p : isolated) list += " " + p->footprintRef + "." + p->number + Fmt("@(%.2f,%.2f)", p->pos.x, p->pos.y);
            std::cout << "  " << board.GetNetName(code) << " isolated:" << list << "\n";
        }
    }

    const RoutingStats& st = result.stats;
    std::cout << "Phases:  " << Fmt("grid %.0f ms, prepare %.0f ms, negotiate %.0f ms, ", st.grid_ms, st.prepare_ms, st.negotiate_ms)
              << Fmt("strict %.0f ms, emit %.0f ms", st.strict_ms, st.emit_ms) << "\n"
              << "Search:  " << st.searches << " searches in " << st.search_batches << " batches ("
              << st.failed_searches << " failed, "
              << st.strict_failed_searches << Fmt(" of them strict in %.0f ms; ", st.strict_failed_ms)
              << st.skipped_searches << " skipped as known unreachable, " << st.probe_rejections
              << " settled by the enclosure probe), "
              << Fmt("%.0f ms in search (%.0f ms in failed ones), %.0f ms keep-out bookkeeping", st.search_ms,
                     st.failed_search_ms, st.halo_ms)
              << (st.bound_ms > 0 ? Fmt(", %.0f ms target bounds", st.bound_ms) : std::string())
              << "\n"
              << "Batches: " << st.nets_routed << " nets routed in " << st.net_batches << " batches"
              << Fmt(" (%.2f per batch), ", st.net_batches ? double(st.nets_routed) / st.net_batches : 0.0)
              << st.batch_rejections << " nets sent back to route again\n"
              << "Nodes:   " << st.expansions << " expansions (" << st.failed_expansions << " in failed searches)"
              << Fmt(", %.1f M/s", st.search_ms > 0 ? st.expansions / st.search_ms / 1000.0 : 0.0)
              << "; critical path " << st.critical_expansions << " (largest search per step)\n";

    SvgOptions after;
    after.title = name + " - autorouted";
    after.subtitle = {std::to_string(result.nets_routed) + " of " + std::to_string(nets.size()) + " nets routed" +
                          Fmt(" (%.1f%%), %.0f mm of track, ", pct, result.total_track_length) +
                          std::to_string(result.via_count) + " vias, " + Fmt("%.1f s", result.time_ms / 1000.0),
                      Fmt("track %.3f / clearance %.3f / via %.3f mm, grid %.3f mm", settings.track_width,
                          settings.clearance, settings.via_diameter, settings.grid_pitch)};
    after.dimExistingCopper = true;
    after.ratsnestNets = unrouted;
    const fs::path afterPath = outDir / (name + "_after.svg");
    WriteBoardSvg(board, afterPath.u8string(), after);
    std::cout << "Images:  " << (outDir / (name + "_before.svg")).u8string() << ", " << afterPath.u8string() << "\n";
    if (saveBoard) {
        const std::string routedPath = (outDir / (name + "_routed.kicad_pcb")).u8string();
        std::string error;
        if (SaveRoutedKicadPcb(boardPath, board, routedPath, error)) {
            std::cout << "Board:   " << routedPath << "\n";
        } else {
            std::cerr << "error: " << error << "\n";
            return 1;
        }
    }
    return (violations == 0 && disconnected == 0) ? 0 : 3;
}
