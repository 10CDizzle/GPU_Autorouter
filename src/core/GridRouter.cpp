#include "core/GridRouter.h"
#include "core/BoardCheck.h"
#include "core/PcbData.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <set>
#include <unordered_set>

namespace {
using Clock = std::chrono::steady_clock;
double MsSince(Clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

constexpr float kInitialPresentFactor = 0.5f;
constexpr float kPresentGrowth = 1.8f;
constexpr float kHistoryIncrement = 0.4f;
// A pad whose reachable neighbourhood is smaller than this many cells gets escape stubs.
constexpr size_t kHemmedInCells = 200;
// Minimum margin around a strict search's window (mm).
constexpr double kStrictWindowMarginMm = 5.0;
// How far beyond the pad edge an escape stub may reach (mm).
constexpr double kEscapeMaxLength = 2.0;
// Spacing of the cells by which routes may join a pour island (plus its edge cells), mm.
constexpr double kPourTerminalSpacingMm = 0.5;
// Final strict rerouting rounds for pour nets split in the last passes (stops early when no better).
constexpr int kPourRepairRounds = 3;
// Nets routed in the same batch of a negotiated pass keep at least this far apart (mm).
constexpr double kBatchSeparationMm = 1.0;
// How many pending nets a batch may look past to find non-overlapping ones (x batch size).
constexpr size_t kBatchLookahead = 8;
// Validated batches (experiment, AUTOROUTER_BATCH_VALIDATE=1): footprint tile size (mm, AUTOROUTER_BATCH_TILE).
// Measured on interf_u, RoyalBlue and A64: batches grew (up to 3.4 nets) but routing was no faster,
// since a step lasts as long as its longest search; interf_u got slower.
constexpr double kBatchTileMm = 2.0;
// Multi-pad steps (experiment, off by default): with spare search slots a net
// may search for up to kMaxPadsPerStep pads at once - those at most
// kSpeculativeReach times as far as the nearest (AUTOROUTER_SPECULATIVE_REACH;
// 0 = one pad per step) - and keeps a further pad's path if no copper added in
// the same step lies closer to that pad than the path's length / kSpeculativeSlack.
// Measured on interf_u, A64 and RoyalBlue it was no faster (a batch lasts as
// long as its longest search) and completed slightly fewer nets.
constexpr size_t kMaxPadsPerStep = 8;
// Clusters (experiment, RoutingSettings::cluster_min_groups or AUTOROUTER_CLUSTERS=N):
// big nets grow in about sqrt(groups) clusters at once when the back end has
// spare slots, then the clusters merge in rounds, each with its nearest
// (AUTOROUTER_CLUSTER_MERGE=0: join them to the root's one by one).
// Measured (GPU, 4 runs each, from 8 groups): A64 60% fewer search steps but
// only 2% less critical path - the removed steps were short searches - and
// StickHub routed 44 instead of 45 in most runs.
constexpr double kSpeculativeReach = 0.0;
constexpr double kSpeculativeSlack = 1.15;
// Target bounds (RoutingSettings::target_bound_mm) only for pads whose last
// search expanded this many cells (AUTOROUTER_BOUND_MIN_EXP): a bound costs
// about its box's cells, and late passes search the same pads again. Bounding
// every search cost A64 5.8 s on the CPU for 8% fewer expansions.
constexpr uint32_t kBoundMinExpansions = 5000;
// Search-cost experiments, all off; measured on A64, RoyalBlue and interf_u
// (GPU 3 runs and CPU 5 bend costs each), against late passes whose searches
// flood the board because crossing congestion costs more than any detour:
// - AUTOROUTER_WINDOW_MM=m: negotiated searches confined to a window around the
//   target and its nearest connected pad (margin max(m, half its size)), grown
//   2x for a net whose path reached the edge (AUTOROUTER_WINDOW_GROW_CONFLICT=1:
//   also while it is in conflict). ~40% faster, but A64 routed ~8 nets fewer
//   and interf_u ~5: some floods find the detours negotiation needs.
// - AUTOROUTER_PRESENT_CAP=f: cap the present-congestion factor (it grows to
//   ~1900). 100 kept A64's completion and cut 12% of its critical path, but
//   did nothing for interf_u or RoyalBlue; 30 lost nets.
// - AUTOROUTER_HEURISTIC_WEIGHT=w: weighted A*. Little gain (the floods are
//   not long straight searches) and more copper.
} // namespace

GridRouter::GridRouter(PcbData& board, const RoutingSettings& settings)
    : m_board(board), m_settings(settings)
{
}

void GridRouter::Report(const std::string& message) const
{
    if (m_settings.progress_callback) m_settings.progress_callback(message);
}

bool GridRouter::Cancelled() const
{
    return m_settings.cancel_requested && m_settings.cancel_requested();
}

RoutingResult GridRouter::Run(const std::vector<int>& netCodes)
{
    RoutingResult result;
    result.nets_total = static_cast<int>(netCodes.size());

    // Distinct rule sets among the nets to route.
    std::vector<NetRules> ruleSets;
    for (int code : netCodes) {
        const NetRules rules = RulesForNet(m_board, m_settings, code);
        if (std::find(ruleSets.begin(), ruleSets.end(), rules) == ruleSets.end()) ruleSets.push_back(rules);
    }
    if (ruleSets.empty()) ruleSets.push_back(RulesForNet(m_board, m_settings, kNoNet));
    m_maxClearance = 0.0;
    for (const PcbNet& net : m_board.GetNets()) {
        m_maxClearance = std::max(m_maxClearance, RulesForNet(m_board, m_settings, net.code).clearance);
    }
    m_maxClearance = std::max(m_maxClearance, m_settings.clearance);

    m_stats = RoutingStats{};
    auto phase = Clock::now();
    std::string error;
    Report("Building routing grid...");
    if (!m_grid.Build(m_board, m_settings, ruleSets, error)) {
        result.message = error;
        result.failed_nets = netCodes;
        return result;
    }
    Report("Grid " + std::to_string(m_grid.Width()) + " x " + std::to_string(m_grid.Height()) + " x " +
           std::to_string(m_grid.Layers()) + " cells, " + std::to_string(ruleSets.size()) + " rule set" +
           (ruleSets.size() == 1 ? "." : "s."));

    const size_t cells = m_grid.CellCount();
    const size_t k = ruleSets.size();
    m_usage.assign(k, std::vector<uint16_t>(cells, 0));
    m_viaUsage.assign(k, std::vector<uint16_t>(m_grid.PlanarCount(), 0));
    m_history.assign(cells, 0.0f);
    m_haloStamp.assign(cells, 0);
    m_planarStamp.assign(m_grid.PlanarCount(), 0);
    std::string note;
    m_search = CreatePathSearch(m_grid, m_settings, &note);
    if (!note.empty()) Report(note);
    if (m_settings.search_backend != SearchBackend::Cpu) Report(std::string("Search back end: ") + m_search->Name());

    const double pitch = m_grid.Pitch();
    const double margin = kDynamicMarginPitches * pitch;
    m_maxHaloRadius = 0.0;
    auto table = [&](auto radius) {
        std::vector<std::vector<Disk>> t(k, std::vector<Disk>(k));
        for (size_t a = 0; a < k; ++a) {
            for (size_t b = 0; b < k; ++b) {
                const double r = radius(ruleSets[a], ruleSets[b]) + margin;
                m_maxHaloRadius = std::max(m_maxHaloRadius, r);
                t[a][b] = DiskOffsets(r, pitch);
            }
        }
        return t;
    };
    auto clear = [](const NetRules& a, const NetRules& b) { return std::max(a.clearance, b.clearance); };
    m_trackHalo = table([&](const NetRules& a, const NetRules& b) {
        return a.track_width * 0.5 + b.track_width * 0.5 + clear(a, b);
    });
    m_viaHalo = table([&](const NetRules& a, const NetRules& b) {
        return a.via_diameter * 0.5 + b.track_width * 0.5 + clear(a, b);
    });
    m_trackViaBlock = table([&](const NetRules& a, const NetRules& b) {
        return a.track_width * 0.5 + b.via_diameter * 0.5 + clear(a, b);
    });
    m_viaViaBlock = table([&](const NetRules& a, const NetRules& b) {
        return a.via_diameter * 0.5 + b.via_diameter * 0.5 + clear(a, b);
    });

    m_stats.grid_ms = MsSince(phase);
    phase = Clock::now();
    PrepareJobs(netCodes);
    // Experiment: make crossing a pour cost extra, so routes keep planes whole.
    if (m_settings.use_copper_pours) {
        static const float pourCost = [] {
            const char* env = std::getenv("AUTOROUTER_POUR_COST");
            return env ? static_cast<float>(std::atof(env)) : 0.0f;
        }();
        if (pourCost > 0.0f) {
            for (const PcbZone& zone : m_board.GetZones()) {
                if (zone.isKeepout || zone.netCode == kNoNet) continue;
                for (const ZoneFill& fill : zone.fills) {
                    if (fill.layer < 0 || fill.layer >= m_grid.Layers()) continue;
                    m_grid.ForCellsInPolygon(fill.polygon, fill.box, [&](int x, int y) {
                        m_history[m_grid.Index(x, y, fill.layer)] += pourCost;
                    });
                }
            }
        }
    }
    m_stats.prepare_ms = MsSince(phase);
    phase = Clock::now();

    // --- Negotiated passes -------------------------------------------------
    m_presentFactor = kInitialPresentFactor;
    const int passes = std::max(1, m_settings.routing_passes);
    std::vector<NetJob*> toRoute;
    for (auto& job : m_jobs) toRoute.push_back(&job);

    for (int pass = 0; pass < passes && !toRoute.empty(); ++pass) {
        result.passes_used = pass + 1;
        size_t done = 0;
        std::vector<NetJob*> pending = toRoute;
        while (!pending.empty() && !Cancelled()) {
            const std::vector<NetJob*> batch = TakeBatch(pending, /*strict=*/false);
            std::vector<SavedRoute> saved = RipUpBatch(batch, /*regroup=*/true);
            RouteNets(batch, /*strict=*/false);
            const std::vector<NetJob*> again = SettleBatch(batch, saved);
            pending.insert(pending.begin(), again.begin(), again.end());
            const size_t before = done;
            done += batch.size() - again.size();
            if (done / 50 != before / 50) {
                Report("Pass " + std::to_string(pass + 1) + ": routed " + std::to_string(done) + " of " +
                       std::to_string(toRoute.size()) + " nets");
            }
        }
        if (Cancelled()) break;

        toRoute.clear();
        size_t splitPours = 0;
        for (auto& job : m_jobs) {
            const auto conflicts = ConflictCells(job);
            if (conflicts.empty()) {
                // Pour nets also need another go when other nets cut their pour.
                if (m_settings.use_copper_pours && PourNetSplit(job)) {
                    toRoute.push_back(&job);
                    ++splitPours;
                }
                continue;
            }
            toRoute.push_back(&job);
            for (uint32_t cell : conflicts) m_history[cell] += kHistoryIncrement;
            static const bool growOnConflict = [] {
                const char* env = std::getenv("AUTOROUTER_WINDOW_GROW_CONFLICT");
                return env && std::atoi(env) != 0;
            }();
            if (growOnConflict) ++job.windowGrowth;
        }
        m_search->HistoryChanged();
        Report("Pass " + std::to_string(pass + 1) + ": " + std::to_string(toRoute.size() - splitPours) +
               " nets in conflict" +
               (splitPours ? ", " + std::to_string(splitPours) + " pour nets split" : std::string()));
        ReportPassStats("pass " + std::to_string(pass + 1));
        static const float presentCap = [] {
            const char* env = std::getenv("AUTOROUTER_PRESENT_CAP");
            return env ? static_cast<float>(std::atof(env)) : std::numeric_limits<float>::infinity();
        }();
        m_presentFactor = std::min(m_presentFactor * kPresentGrowth, presentCap);
    }

    m_stats.negotiate_ms = MsSince(phase);
    phase = Clock::now();

    // --- Legalise: reroute remaining conflicts with halos as hard obstacles --
    std::vector<NetJob*> conflicted;
    for (auto& job : m_jobs) {
        if (!ConflictCells(job).empty()) conflicted.push_back(&job);
    }
    if (!conflicted.empty() && !Cancelled()) {
        Report("Final pass: rerouting " + std::to_string(conflicted.size()) + " conflicting nets strictly");
        for (NetJob* job : conflicted) {
            RipUp(*job);
            RegroupByLivePours(*job);
        }
        std::vector<NetJob*> pending = conflicted;
        while (!pending.empty()) {
            const std::vector<NetJob*> batch = TakeBatch(pending, /*strict=*/true);
            std::vector<SavedRoute> saved = RipUpBatch(batch, /*regroup=*/false); // ripped up above
            RouteNets(batch, /*strict=*/true);
            const std::vector<NetJob*> again = SettleBatch(batch, saved);
            pending.insert(pending.begin(), again.begin(), again.end());
        }
    }

    if (m_settings.use_copper_pours && !Cancelled()) RepairPours();
    ReportPassStats("strict");

    m_stats.strict_ms = MsSince(phase);
    phase = Clock::now();

    // --- Emit geometry -----------------------------------------------------
    for (const auto& job : m_jobs) {
        Emit(job, result);
        if (job.complete) {
            ++result.nets_routed;
        } else {
            result.failed_nets.push_back(job.code);
        }
    }
    m_stats.emit_ms = MsSince(phase);
    m_stats.probe_rejections = static_cast<long long>(m_search->ProbeRejections());
    result.stats = m_stats;
    result.success = !Cancelled() && result.nets_routed == result.nets_total;

    char summary[160];
    std::snprintf(summary, sizeof(summary), "Routed %d of %d nets: %.1f mm of track, %d vias, %d pass%s.%s",
                  result.nets_routed, result.nets_total, result.total_track_length, result.via_count,
                  result.passes_used, result.passes_used == 1 ? "" : "es", Cancelled() ? " (cancelled)" : "");
    result.message = summary;
    return result;
}

void GridRouter::ReportPassStats(const std::string& label)
{
    static const bool enabled = [] {
        const char* env = std::getenv("AUTOROUTER_PASS_STATS");
        return env && std::atoi(env) != 0;
    }();
    if (enabled) {
        // Per decade of search size: searches found/failed, expansions (M) found/failed, critical path (M).
        char head[64];
        std::snprintf(head, sizeof(head), "] pf %.1f |", m_presentFactor);
        std::string line = "  [" + label + head;
        long long uptoExp = 0;
        for (size_t b = 0; b < m_passBuckets.size(); ++b) {
            const SizeBucket& s = m_passBuckets[b];
            if (s.found + s.failed == 0) continue;
            char text[160];
            std::snprintf(text, sizeof(text), " <1e%zu: %lld/%lld %.1f/%.1fM c%.1fM |", b + 1, s.found, s.failed,
                          s.foundExp / 1e6, s.failedExp / 1e6, s.critical / 1e6);
            line += text;
            uptoExp += s.foundExp + s.failedExp;
        }
        char tail[48];
        std::snprintf(tail, sizeof(tail), " total %.1fM", uptoExp / 1e6);
        line += tail;
        Report(line);
    }
    m_passBuckets = {};
}

void GridRouter::LogSearch(const SearchRequest& r) const
{
    // Diagnostics (AUTOROUTER_LOG_SEARCHES=N): one line per search of N+ expansions.
    auto boxOf = [&](const std::vector<uint32_t>& cells, int& x0, int& y0, int& x1, int& y1) {
        x0 = y0 = std::numeric_limits<int>::max();
        x1 = y1 = -1;
        for (uint32_t c : cells) {
            x0 = std::min(x0, m_grid.XOf(c)); x1 = std::max(x1, m_grid.XOf(c));
            y0 = std::min(y0, m_grid.YOf(c)); y1 = std::max(y1, m_grid.YOf(c));
        }
    };
    int sx0, sy0, sx1, sy1, tx0, ty0, tx1, ty1, px0 = 0, py0 = 0, px1 = 0, py1 = 0;
    boxOf(*r.sources, sx0, sy0, sx1, sy1);
    boxOf(*r.targets, tx0, ty0, tx1, ty1);
    if (r.found) boxOf(r.path, px0, py0, px1, py1);
    // How far the path leaves the box of its two ends (cells), and the gap between them.
    const int ex0 = std::min(sx0, tx0), ex1 = std::max(sx1, tx1);
    const int ey0 = std::min(sy0, ty0), ey1 = std::max(sy1, ty1);
    const int stray = r.found ? std::max({ex0 - px0, px1 - ex1, ey0 - py0, py1 - ey1, 0}) : -1;
    const int gapX = std::max({0, tx0 - sx1, sx0 - tx1}), gapY = std::max({0, ty0 - sy1, sy0 - ty1});
    // Cost of the path found (as the search counts it, without bends).
    double pathCost = 0.0;
    for (size_t i = 1; i < r.path.size(); ++i) {
        const uint32_t a = r.path[i - 1], b = r.path[i];
        if (m_grid.LayerOf(a) != m_grid.LayerOf(b)) {
            pathCost += m_settings.via_cost *
                        (1.0 + r.costs.presentFactor * r.costs.viaUsage[m_grid.PlanarIndex(m_grid.XOf(a), m_grid.YOf(a))]);
        } else {
            const bool diag = m_grid.XOf(a) != m_grid.XOf(b) && m_grid.YOf(a) != m_grid.YOf(b);
            pathCost += m_grid.Pitch() * (diag ? std::sqrt(2.0) : 1.0) * (1.0 + r.costs.history[b]) *
                        (1.0 + r.costs.presentFactor * r.costs.usage[b]);
        }
    }
    const bool hasBound = r.costs.boundX1 >= r.costs.boundX0;
    char line[512];
    std::snprintf(line, sizeof(line),
                  "big search %s: %llu exp, %s, pf %.0f, %zu sources box %dx%d, gap %dx%d, path %zu cells, "
                  "stray %d, cost %.1f, bound %s%.1f",
                  m_board.GetNetName(r.net).c_str(), static_cast<unsigned long long>(r.expansions),
                  r.found ? "found" : "FAILED", r.costs.presentFactor, r.sources->size(), sx1 - sx0, sy1 - sy0, gapX,
                  gapY, r.path.size(), stray, pathCost, hasBound ? "" : "none ", hasBound ? r.costs.boundCost : 0.0f);
    Report(line);
}

void GridRouter::PrepareJobs(const std::vector<int>& netCodes)
{
    std::map<int, std::vector<const PcbPad*>> padsByNet;
    for (const PcbPad& pad : m_board.GetPads()) {
        if (pad.netCode != kNoNet) padsByNet[pad.netCode].push_back(&pad);
    }

    std::unique_ptr<CopperIndex> copper; // built on first need
    size_t escaped = 0, pours = 0;

    m_jobs.clear();
    for (int code : netCodes) {
        NetJob job;
        job.code = code;
        job.rules = RulesForNet(m_board, m_settings, code);
        for (int k = 0; k < m_grid.RuleSetCount(); ++k) {
            if (m_grid.RuleSet(k) == job.rules) job.ruleSet = k;
        }
        job.halo.resize(m_grid.RuleSetCount());
        job.viaHalo.resize(m_grid.RuleSetCount());
        BBox box;
        std::vector<std::vector<uint32_t>> padTerminals;
        const auto& pads = padsByNet[code];
        for (const PcbPad* pad : pads) {
            std::vector<uint32_t> terminals = m_grid.TerminalCells(*pad);
            // Not where fixed copper of another net keeps tracks out (a track
            // there would reach past the pad's edge), unless that is all of it.
            std::vector<uint32_t> open;
            for (uint32_t cell : terminals) {
                if (m_grid.TrackPassable(job.ruleSet, code, cell)) open.push_back(cell);
            }
            if (!open.empty()) terminals.swap(open);
            // A pad smaller than a cell connects through the nearest cell, whose
            // centre may lie just outside the pad: bridge it with a short stub.
            for (uint32_t cell : terminals) {
                const Vec2 c = m_grid.CellCenter(m_grid.XOf(cell), m_grid.YOf(cell));
                if (pad->Contains(c)) continue;
                EscapeStub stub;
                stub.points = {pad->pos, c};
                stub.layer = m_grid.LayerOf(cell);
                stub.terminal = cell;
                stub.cells = {cell};
                job.escapes.emplace(cell, std::move(stub));
            }
            if (!terminals.empty() && IsHemmedIn(job.ruleSet, code, terminals)) {
                if (!copper) copper = std::make_unique<CopperIndex>(m_board);
                const size_t before = job.escapes.size();
                AddEscapes(*pad, *copper, job, terminals);
                if (job.escapes.size() > before) ++escaped;
            }
            padTerminals.push_back(std::move(terminals));
            box.Expand(pad->pos);
        }
        job.span = box.Width() + box.Height();
        BuildTerminalGroups(job, pads, padTerminals);
        for (const auto& group : job.terminals) {
            for (uint32_t cell : group) job.terminalBox.Expand(m_grid.CellCenter(m_grid.XOf(cell), m_grid.YOf(cell)));
        }
        pours += job.hasPours ? 1 : 0;
        m_jobs.push_back(std::move(job));
    }
    if (escaped > 0) Report("Added off-grid escapes for " + std::to_string(escaped) + " hemmed-in pads.");
    if (pours > 0) Report(std::to_string(pours) + " nets connect partly through copper pours.");

    // Short nets first: they have the fewest alternatives.
    std::stable_sort(m_jobs.begin(), m_jobs.end(),
                     [](const NetJob& a, const NetJob& b) { return a.span < b.span; });
}

void GridRouter::BuildTerminalGroups(NetJob& job, const std::vector<const PcbPad*>& pads,
                                     std::vector<std::vector<uint32_t>>& padTerminals)
{
    // Pour islands of this net, and which pads touch them.
    std::vector<const ZoneFill*> islands;
    if (m_settings.use_copper_pours) {
        for (const PcbZone& zone : m_board.GetZones()) {
            if (zone.isKeepout || zone.netCode != job.code) continue;
            for (const ZoneFill& fill : zone.fills) islands.push_back(&fill);
        }
    }
    job.pourFills = islands;
    job.padTerminals = padTerminals;
    job.padPositions.clear();
    for (const PcbPad* pad : pads) job.padPositions.push_back(pad->pos);
    const size_t n = pads.size();
    std::vector<size_t> parent(n + islands.size());
    for (size_t i = 0; i < parent.size(); ++i) parent[i] = i;
    auto find = [&](size_t i) {
        while (parent[i] != i) i = parent[i] = parent[parent[i]];
        return i;
    };
    std::vector<char> islandUsed(islands.size(), 0);
    for (size_t k = 0; k < islands.size(); ++k) {
        for (size_t i = 0; i < n; ++i) {
            if (!PadTouchesFill(*pads[i], *islands[k])) continue;
            parent[find(n + k)] = find(i);
            islandUsed[k] = 1;
        }
    }

    // Kept pre-routed copper: pads its tracks and vias already join form one
    // group, and a route may end anywhere on that copper. (It is a fixed
    // obstacle for other nets, so it is never ripped up.)
    job.keptCopper.clear();
    job.keptPads.clear();
    std::vector<std::pair<std::vector<size_t>, std::vector<uint32_t>>> kept; // per piece: its pads and cells
    if (!m_settings.remove_existing_routing) {
        const NetCopperPieces pieces = ConnectedCopper(m_board, job.code);
        std::vector<std::vector<size_t>> piecePads(pieces.count);
        for (const auto& [pad, piece] : pieces.pads) {
            const size_t i = std::find(pads.begin(), pads.end(), pad) - pads.begin();
            if (i == n) continue;
            if (!piecePads[piece].empty()) parent[find(i)] = find(piecePads[piece].front());
            piecePads[piece].push_back(i);
        }
        std::vector<std::vector<uint32_t>> cells(pieces.count);
        const double reach = 0.5 * m_grid.Pitch(); // thin copper still covers its nearest cells
        auto addCells = [&](int piece, Vec2 a, Vec2 b, double radius, LayerMask layers) {
            if (piecePads[piece].empty()) return; // joins no pad: just copper
            BBox box;
            box.Expand(a, std::max(radius, reach));
            box.Expand(b, std::max(radius, reach));
            int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
            m_grid.NearestCell({box.minX, box.minY}, x0, y0);
            m_grid.NearestCell({box.maxX, box.maxY}, x1, y1);
            for (int y = y0; y <= y1; ++y) {
                for (int x = x0; x <= x1; ++x) {
                    if (DistancePointToSegment(m_grid.CellCenter(x, y), a, b) > std::max(radius, reach)) continue;
                    for (int l = 0; l < m_grid.Layers(); ++l) {
                        const uint32_t c = m_grid.Index(x, y, l);
                        if (IsOnLayer(layers, l) && m_grid.IsLayerAllowed(l) && m_grid.TrackPassable(job.ruleSet, job.code, c)) {
                            cells[piece].push_back(c);
                        }
                    }
                }
            }
        };
        for (const auto& [t, piece] : pieces.tracks) addCells(piece, t->start, t->end, t->width * 0.5, LayerBit(t->layer));
        for (const auto& [v, piece] : pieces.vias) addCells(piece, v->pos, v->pos, v->diameter * 0.5, v->Layers());
        for (int piece = 0; piece < pieces.count; ++piece) {
            if (!cells[piece].empty()) kept.emplace_back(std::move(piecePads[piece]), std::move(cells[piece]));
        }
    }

    // One group per component that holds a pad, in pad order.
    std::map<size_t, size_t> groupOf; // component root -> group
    std::vector<size_t> padGroup(n);
    for (size_t i = 0; i < n; ++i) {
        const size_t root = find(i);
        auto it = groupOf.find(root);
        if (it == groupOf.end()) {
            it = groupOf.emplace(root, job.terminals.size()).first;
            job.terminals.emplace_back();
            job.padCenters.push_back(pads[i]->pos);
            job.groupPads.emplace_back();
            job.sourceCells.emplace_back();
            job.unreachable.push_back(0);
        }
        padGroup[i] = it->second;
        job.groupPads[it->second].push_back(pads[i]->pos);
        auto& cells = padTerminals[i];
        job.terminals[it->second].insert(job.terminals[it->second].end(), cells.begin(), cells.end());
        job.sourceCells[it->second].insert(job.sourceCells[it->second].end(), cells.begin(), cells.end());
    }
    // Island cells: a route may end anywhere on the pour (a sparse lattice
    // plus the island's edge is enough, and keeps the sets small).
    const int stride = std::max(1, static_cast<int>(std::lround(kPourTerminalSpacingMm / m_grid.Pitch())));
    for (size_t k = 0; k < islands.size(); ++k) {
        if (!islandUsed[k]) continue;
        const size_t g = groupOf.at(find(n + k));
        const auto cells = m_grid.FillCells(*islands[k], job.ruleSet, job.code, stride);
        job.terminals[g].insert(job.terminals[g].end(), cells.begin(), cells.end());
        job.hasPours = true;
    }
    for (auto& [piecePads, cells] : kept) {
        const size_t g = padGroup[piecePads.front()];
        job.terminals[g].insert(job.terminals[g].end(), cells.begin(), cells.end());
        job.keptCopper.push_back(std::move(cells));
        job.keptPads.push_back(std::move(piecePads));
    }
    for (auto& cells : job.terminals) {
        std::sort(cells.begin(), cells.end());
        cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
    }
    if (!job.hasPours) job.sourceCells.clear(); // plain nets search from the tree, as always
}

std::vector<uint8_t> GridRouter::LivePourCells(const NetJob& job) const
{
    const size_t cells = m_grid.CellCount();
    std::vector<uint8_t> live(cells, 0);
    if (job.pourFills.empty()) return live;
    const int k = job.ruleSet;
    const std::vector<uint16_t>& usage = m_usage[k];
    // The net's own keep-outs count in its usage map too: discount them.
    std::vector<uint8_t> own(cells, 0);
    for (uint32_t c : job.halo[k]) own[c] = 1;

    // Our halos keep track centrelines of this net's width clear of other
    // copper; a refill keeps the zone's clearance and at least its minimum
    // copper width. Where the zone asks for more, shrink the islands further.
    double extra = 0.0;
    for (const PcbZone& zone : m_board.GetZones()) {
        if (zone.isKeepout || zone.netCode != job.code) continue;
        extra = std::max(extra, (zone.clearance - job.rules.clearance) +
                                    std::max(0.0, zone.minThickness - job.rules.track_width) * 0.5);
    }
    const int erode = extra > 0 ? static_cast<int>(std::ceil(extra / m_grid.Pitch())) : 0;

    std::vector<uint32_t> dead;
    for (const ZoneFill* fill : job.pourFills) {
        const int layer = fill->layer;
        if (layer < 0 || layer >= m_grid.Layers()) continue;
        m_grid.ForCellsInPolygon(fill->polygon, fill->box, [&](int x, int y) {
            const uint32_t c = m_grid.Index(x, y, layer);
            if (usage[c] > own[c] || !m_grid.TrackPassable(k, job.code, c)) {
                dead.push_back(c);
            } else {
                live[c] = 1;
            }
        });
    }
    for (uint32_t c : dead) {
        const int x = m_grid.XOf(c), y = m_grid.YOf(c), l = m_grid.LayerOf(c);
        for (int dy = -erode; dy <= erode; ++dy) {
            for (int dx = -erode; dx <= erode; ++dx) {
                const int x2 = x + dx, y2 = y + dy;
                if (x2 >= 0 && y2 >= 0 && x2 < m_grid.Width() && y2 < m_grid.Height()) live[m_grid.Index(x2, y2, l)] = 0;
            }
        }
    }
    return live;
}

std::vector<size_t> GridRouter::ConnectedPadGroups(const NetJob& job, const std::vector<uint8_t>& live,
                                                   bool withPaths, std::vector<int32_t>* cellGroup) const
{
    // Union-find over the net's copper cells: live pour cells, pad cells,
    // and optionally its paths and stubs. Tracks and pads are wider than a
    // cell, so they join copper in any of the 8 neighbouring cells; two pour
    // cells join only side by side (a diagonal pinch is not copper a refill keeps).
    const size_t cells = m_grid.CellCount();
    std::vector<int32_t> parent(cells, -1); // -1: not copper of this net
    std::vector<uint8_t> pourOnly(cells, 0);
    auto find = [&](int32_t i) {
        while (parent[i] != i) i = parent[i] = parent[parent[i]];
        return i;
    };
    auto add = [&](uint32_t c) {
        if (parent[c] < 0) parent[c] = static_cast<int32_t>(c);
    };
    auto unite = [&](uint32_t a, uint32_t b) { parent[find(static_cast<int32_t>(a))] = find(static_cast<int32_t>(b)); };

    std::vector<uint32_t> members;
    for (const ZoneFill* fill : job.pourFills) {
        const int layer = fill->layer;
        if (layer < 0 || layer >= m_grid.Layers()) continue;
        m_grid.ForCellsInPolygon(fill->polygon, fill->box, [&](int x, int y) {
            const uint32_t c = m_grid.Index(x, y, layer);
            if (live[c] && parent[c] < 0) {
                add(c);
                pourOnly[c] = 1;
                members.push_back(c);
            }
        });
    }
    for (size_t p = 0; p < job.padTerminals.size(); ++p) {
        const auto& t = job.padTerminals[p];
        for (uint32_t c : t) {
            add(c);
            pourOnly[c] = 0;
            members.push_back(c);
            unite(c, t.front()); // a pad is one piece of copper on all its layers
        }
    }
    for (size_t k = 0; k < job.keptCopper.size(); ++k) { // kept tracks and vias join their pads already
        const auto& piece = job.keptCopper[k];
        for (uint32_t c : piece) {
            add(c);
            pourOnly[c] = 0;
            members.push_back(c);
            unite(c, piece.front());
        }
        for (size_t p : job.keptPads[k]) {
            if (!job.padTerminals[p].empty()) unite(job.padTerminals[p].front(), piece.front());
        }
    }
    if (withPaths) {
        for (const auto& path : job.paths) {
            for (size_t i = 0; i < path.size(); ++i) {
                add(path[i]);
                pourOnly[path[i]] = 0;
                members.push_back(path[i]);
                if (i > 0) unite(path[i], path[i - 1]);
            }
        }
        for (const auto& stub : job.usedStubs) {
            for (uint32_t c : stub.cells) {
                add(c);
                pourOnly[c] = 0;
                members.push_back(c);
                unite(c, stub.terminal);
            }
        }
    }
    for (uint32_t c : members) {
        const int x = m_grid.XOf(c), y = m_grid.YOf(c), l = m_grid.LayerOf(c);
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                const int x2 = x + dx, y2 = y + dy;
                if ((dx == 0 && dy == 0) || x2 < 0 || y2 < 0 || x2 >= m_grid.Width() || y2 >= m_grid.Height()) continue;
                const uint32_t n = m_grid.Index(x2, y2, l);
                if (parent[n] < 0) continue;
                if (pourOnly[c] && pourOnly[n] && dx != 0 && dy != 0) continue; // diagonal pour pinch
                unite(c, n);
            }
        }
    }

    std::vector<size_t> group(job.padTerminals.size());
    std::map<int32_t, size_t> ids;
    for (size_t p = 0; p < group.size(); ++p) {
        if (job.padTerminals[p].empty()) {
            group[p] = ids.size() + 1000000 + p; // unconnectable: a group of its own
            continue;
        }
        const int32_t root = find(static_cast<int32_t>(job.padTerminals[p].front()));
        group[p] = ids.emplace(root, ids.size()).first->second;
    }
    if (cellGroup) { // the pad group each member cell is connected to, or -1
        cellGroup->assign(cells, -1);
        for (uint32_t c : members) {
            auto it = ids.find(find(static_cast<int32_t>(c)));
            if (it != ids.end()) (*cellGroup)[c] = static_cast<int32_t>(it->second);
        }
    }
    return group;
}

void GridRouter::RegroupByLivePours(NetJob& job)
{
    if (job.pourFills.empty()) return;
    const int stride = std::max(1, static_cast<int>(std::lround(kPourTerminalSpacingMm / m_grid.Pitch())));
    // Regroup the pads by the islands that survive the other nets' routing.
    const std::vector<uint8_t> live = LivePourCells(job);
    std::vector<int32_t> cellGroup;
    const std::vector<size_t> padGroup = ConnectedPadGroups(job, live, /*withPaths=*/false, &cellGroup);
    job.terminals.clear();
    job.padCenters.clear();
    job.groupPads.clear();
    job.sourceCells.clear();
    job.unreachable.clear();
    std::map<size_t, size_t> index; // pad group -> terminal group
    for (size_t p = 0; p < padGroup.size(); ++p) {
        auto it = index.find(padGroup[p]);
        if (it == index.end()) {
            it = index.emplace(padGroup[p], job.terminals.size()).first;
            job.terminals.emplace_back();
            job.padCenters.push_back(job.padPositions[p]);
            job.groupPads.emplace_back();
            job.sourceCells.emplace_back();
            job.unreachable.push_back(0);
        }
        const size_t g = it->second;
        job.groupPads[g].push_back(job.padPositions[p]);
        const auto& cells = job.padTerminals[p];
        job.terminals[g].insert(job.terminals[g].end(), cells.begin(), cells.end());
        job.sourceCells[g].insert(job.sourceCells[g].end(), cells.begin(), cells.end());
    }
    // Live island cells join the group of the pads they reach.
    for (const ZoneFill* fill : job.pourFills) {
        for (uint32_t c : m_grid.FillCells(*fill, job.ruleSet, job.code, stride)) {
            if (!live[c] || cellGroup[c] < 0) continue;
            auto it = index.find(static_cast<size_t>(cellGroup[c]));
            if (it != index.end()) job.terminals[it->second].push_back(c);
        }
    }
    for (auto& cells : job.terminals) {
        std::sort(cells.begin(), cells.end());
        cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
    }
    job.hasPours = true;
}

bool GridRouter::PourNetSplit(const NetJob& job) const
{
    if (job.pourFills.empty()) return false;
    const auto groups = ConnectedPadGroups(job, LivePourCells(job), /*withPaths=*/true);
    return !std::all_of(groups.begin(), groups.end(), [&](size_t g) { return g == groups.front(); });
}

void GridRouter::BuildPourCorridors(NetJob& job)
{
    job.corridors.clear();
    if (job.pourFills.empty()) return;
    const std::vector<uint8_t> live = LivePourCells(job);
    const size_t cells = m_grid.CellCount();
    constexpr uint32_t kUnseen = std::numeric_limits<uint32_t>::max() - 1, kSource = kUnseen + 1;
    std::vector<uint32_t> parent(cells, kUnseen);

    // Pads as pieces of copper: every cell of a pad joins all of its cells.
    std::vector<int32_t> padOf(cells, -1);
    for (size_t p = 0; p < job.padTerminals.size(); ++p) {
        for (uint32_t c : job.padTerminals[p]) padOf[c] = static_cast<int32_t>(p);
    }

    // Breadth-first search through the live pour from the net's real copper
    // (its paths and stubs; the first pad if it has none).
    std::vector<uint32_t> queue;
    auto seed = [&](uint32_t c) {
        if (parent[c] != kUnseen) return;
        parent[c] = kSource;
        queue.push_back(c);
    };
    for (const auto& path : job.paths) for (uint32_t c : path) seed(c);
    for (const auto& stub : job.usedStubs) for (uint32_t c : stub.cells) seed(c);
    if (queue.empty()) {
        for (size_t p = 0; p < job.padTerminals.size() && queue.empty(); ++p) {
            for (uint32_t c : job.padTerminals[p]) seed(c);
        }
    }
    std::vector<char> padSeen(job.padTerminals.size(), 0);
    for (size_t head = 0; head < queue.size(); ++head) {
        const uint32_t c = queue[head];
        if (padOf[c] >= 0 && !padSeen[padOf[c]]) { // reaching a pad reaches all of it
            padSeen[padOf[c]] = 1;
            for (uint32_t d : job.padTerminals[padOf[c]]) {
                if (parent[d] == kUnseen) {
                    parent[d] = c;
                    queue.push_back(d);
                }
            }
        }
        const int x = m_grid.XOf(c), y = m_grid.YOf(c), l = m_grid.LayerOf(c);
        const bool fromPad = padOf[c] >= 0;
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                if (dx == 0 && dy == 0) continue;
                const bool diagonal = dx != 0 && dy != 0;
                const int x2 = x + dx, y2 = y + dy;
                if (x2 < 0 || y2 < 0 || x2 >= m_grid.Width() || y2 >= m_grid.Height()) continue;
                const uint32_t n = m_grid.Index(x2, y2, l);
                if (parent[n] != kUnseen) continue;
                // Pour cells join side by side; pads touch the pour (spokes) from any side.
                const bool ok = (live[n] && (!diagonal || fromPad || padOf[n] >= 0)) || (padOf[n] >= 0 && live[c]);
                if (!ok) continue;
                parent[n] = c;
                queue.push_back(n);
            }
        }
    }

    // A corridor from each pad that the pour reaches back to the real copper
    // (or to a corridor already traced). Split where it changes layer.
    std::vector<uint8_t> onCorridor(cells, 0);
    for (size_t p = 0; p < job.padTerminals.size(); ++p) {
        if (job.padTerminals[p].empty()) continue;
        uint32_t c = job.padTerminals[p].front();
        if (parent[c] == kUnseen || parent[c] == kSource) continue;
        std::vector<uint32_t> corridor;
        while (c != kSource && !onCorridor[c]) {
            const uint32_t up = parent[c];
            if (live[c] && padOf[c] < 0) {
                onCorridor[c] = 1;
                if (!corridor.empty() && m_grid.LayerOf(corridor.back()) != m_grid.LayerOf(c)) {
                    job.corridors.push_back(std::move(corridor));
                    corridor.clear();
                }
                corridor.push_back(c);
            }
            if (up == kSource) break;
            c = up;
        }
        if (!corridor.empty()) job.corridors.push_back(std::move(corridor));
    }
}

void GridRouter::RepairPours()
{
    // Pour nets were regrouped and rerouted during negotiation; the last
    // passes may still have cut a pour. Reroute split pour nets strictly
    // while that keeps reducing the number of split nets.
    size_t lastBroken = std::numeric_limits<size_t>::max();
    for (int round = 0; round < kPourRepairRounds && !Cancelled(); ++round) {
        std::vector<NetJob*> broken;
        for (auto& job : m_jobs) {
            if (job.pourFills.empty()) continue;
            if (PourNetSplit(job)) broken.push_back(&job);
        }
        if (broken.empty() || broken.size() >= lastBroken) break;
        lastBroken = broken.size();
        Report("Pours: " + std::to_string(broken.size()) + " nets split by new copper; rerouting them strictly");
        for (NetJob* job : broken) {
            RipUp(*job);
            RegroupByLivePours(*job);
            RouteNets({job}, /*strict=*/true);
            Settle(*job);
        }
    }
    // A pour net is complete when its pads are connected through what survives.
    for (auto& job : m_jobs) {
        if (!job.pourFills.empty()) job.complete = !PourNetSplit(job);
    }
}

double GridRouter::GroupDistance(const NetJob& job, size_t a, size_t b)
{
    double best = std::numeric_limits<double>::infinity();
    for (const Vec2& p : job.groupPads[a])
        for (const Vec2& q : job.groupPads[b]) best = std::min(best, Distance(p, q));
    return best;
}

bool GridRouter::IsHemmedIn(int rs, int net, const std::vector<uint32_t>& cells) const
{
    // Bounded flood fill over cells this net may use, within each layer.
    std::unordered_set<uint32_t> seen(cells.begin(), cells.end());
    std::vector<uint32_t> frontier(cells.begin(), cells.end());
    while (!frontier.empty()) {
        if (seen.size() > kHemmedInCells) return false;
        const uint32_t cell = frontier.back();
        frontier.pop_back();
        const int x = m_grid.XOf(cell), y = m_grid.YOf(cell), l = m_grid.LayerOf(cell);
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                const int x2 = x + dx, y2 = y + dy;
                if ((dx == 0 && dy == 0) || x2 < 0 || y2 < 0 || x2 >= m_grid.Width() || y2 >= m_grid.Height()) continue;
                const uint32_t n = m_grid.Index(x2, y2, l);
                if (m_grid.TrackPassable(rs, net, n) && seen.insert(n).second) frontier.push_back(n);
            }
        }
    }
    return true;
}

void GridRouter::AddEscapes(const PcbPad& pad, const CopperIndex& copper, NetJob& job,
                            std::vector<uint32_t>& terminals)
{
    const double pitch = m_grid.Pitch();
    // Exact checks use the largest clearance on the board: conservative for
    // pairs with smaller rules, and escapes are short.
    const double halfWidth = job.rules.track_width * 0.5;
    const double required = std::max(job.rules.clearance, m_maxClearance) + 1e-3;
    const double search = required + job.rules.track_width;

    struct Axis { Vec2 dir; double extent; };
    const Vec2 u = RotateKicad({1, 0}, pad.rotation), v = RotateKicad({0, 1}, pad.rotation);
    const Axis axes[4] = {{u, pad.size.x * 0.5}, {-u, pad.size.x * 0.5}, {v, pad.size.y * 0.5}, {-v, pad.size.y * 0.5}};

    for (int layer = 0; layer < m_grid.Layers(); ++layer) {
        if (!IsOnLayer(pad.layers, layer) || !m_grid.IsLayerAllowed(layer)) continue;
        for (const Axis& axis : axes) {
            for (double t = axis.extent; t <= axis.extent + kEscapeMaxLength; t += pitch * 0.5) {
                const Vec2 q = pad.pos + axis.dir * t;
                int x = 0, y = 0;
                m_grid.NearestCell(q, x, y);
                const uint32_t cell = m_grid.Index(x, y, layer);
                // Must be open space, not more of the pad itself.
                if (!m_grid.TrackPassable(job.ruleSet, job.code, cell) || m_grid.PadNet(job.ruleSet)[cell] == job.code) continue;
                const Vec2 c = m_grid.CellCenter(x, y);
                if (copper.GapToOtherNets(pad.pos, q, halfWidth, LayerBit(layer), job.code, search) < required ||
                    copper.GapToOtherNets(q, c, halfWidth, LayerBit(layer), job.code, search) < required) {
                    continue;
                }
                EscapeStub stub;
                stub.points = {pad.pos, q, c};
                stub.layer = layer;
                stub.terminal = cell;
                std::unordered_set<uint32_t> cells;
                for (size_t s = 1; s < stub.points.size(); ++s) {
                    const Vec2 a = stub.points[s - 1], b = stub.points[s];
                    const int steps = std::max(1, static_cast<int>(std::ceil(Distance(a, b) / (pitch * 0.5))));
                    for (int k = 0; k <= steps; ++k) {
                        int sx = 0, sy = 0;
                        m_grid.NearestCell(a + (b - a) * (static_cast<double>(k) / steps), sx, sy);
                        cells.insert(m_grid.Index(sx, sy, layer));
                    }
                }
                stub.cells.assign(cells.begin(), cells.end());
                if (job.escapes.emplace(cell, std::move(stub)).second) terminals.push_back(cell);
                break; // nearest workable escape in this direction
            }
        }
    }
}

void GridRouter::UseStubAt(NetJob& job, uint32_t cell)
{
    auto it = job.escapes.find(cell);
    if (it == job.escapes.end()) return;
    for (const auto& used : job.usedStubs) {
        if (used.terminal == cell) return;
    }
    job.usedStubs.push_back(it->second);
}

bool GridRouter::BeginNet(NetSearch& state, NetJob& job, bool strict, size_t slots)
{
    state.job = &job;
    state.strict = strict;
    state.phase = NetSearch::Phase::Tree;
    job.paths.clear();
    job.usedStubs.clear();
    const size_t n = job.terminals.size();
    if (n < 2) {
        job.complete = true;
        return false;
    }

    SearchCosts& costs = state.costs;
    costs = SearchCosts{};
    costs.usage = m_usage[job.ruleSet].data();
    costs.viaUsage = m_viaUsage[job.ruleSet].data();
    costs.ruleSet = job.ruleSet;
    costs.history = m_history.data();
    costs.presentFactor = m_presentFactor;
    costs.strict = strict;
    static const float heuristicWeight = [] {
        const char* env = std::getenv("AUTOROUTER_HEURISTIC_WEIGHT");
        return env ? std::max(1.0f, static_cast<float>(std::atof(env))) : 1.0f;
    }();
    costs.heuristicWeight = heuristicWeight;

    // Pads with no usable cell (e.g. only on disabled layers) can never connect.
    state.connected.assign(n, 0);
    state.failed.assign(n, 0);
    state.unwindowed.assign(n, 0);
    state.windowGrown = false;
    for (size_t i = 0; i < n; ++i) state.failed[i] = job.terminals[i].empty() ? 1 : 0;
    state.root = std::find(state.failed.begin(), state.failed.end(), 0) - state.failed.begin();
    if (job.hasPours) {
        for (size_t i = 0; i < n; ++i) {
            if (!state.failed[i] && job.terminals[i].size() > job.terminals[state.root].size()) state.root = i;
        }
    }
    if (state.root == n) {
        job.complete = false;
        return false;
    }
    state.connected[state.root] = 1;
    state.tree = job.terminals[state.root];

    static const int envMinGroups = [] {
        const char* env = std::getenv("AUTOROUTER_CLUSTERS"); // minimum pad groups; 0 = off
        return env ? std::max(0, std::atoi(env)) : -1;
    }();
    const size_t minGroups = static_cast<size_t>(envMinGroups >= 0 ? envMinGroups : std::max(0, m_settings.cluster_min_groups));
    if (minGroups > 0 && slots > 1 && !job.hasPours && n >= minGroups) {
        // About sqrt(n) clusters of sqrt(n) pads: as many steps growing them as joining them.
        const size_t k = std::min(slots, static_cast<size_t>(std::lround(std::sqrt(static_cast<double>(n)))));
        if (k >= 2) BeginClusters(state, k);
    }
    return true;
}

void GridRouter::BeginClusters(NetSearch& state, size_t k)
{
    const NetJob& job = *state.job;
    const size_t n = job.terminals.size();
    std::vector<size_t> groups;
    for (size_t g = 0; g < n; ++g) {
        if (!state.failed[g]) groups.push_back(g);
    }
    if (groups.size() < 2 * k) return;

    // Seeds: farthest-point from the root (deterministic), then Lloyd rounds.
    std::vector<Vec2> centres{job.padCenters[state.root]};
    std::vector<double> dist(n, std::numeric_limits<double>::infinity());
    while (centres.size() < k) {
        size_t far = groups.front();
        double farDist = -1.0;
        for (size_t g : groups) {
            dist[g] = std::min(dist[g], Distance(job.padCenters[g], centres.back()));
            if (dist[g] > farDist) {
                farDist = dist[g];
                far = g;
            }
        }
        if (farDist <= 0.0) break;
        centres.push_back(job.padCenters[far]);
    }
    std::vector<size_t> label(n, 0);
    auto assign = [&] {
        for (size_t g : groups) {
            double best = std::numeric_limits<double>::infinity();
            for (size_t c = 0; c < centres.size(); ++c) {
                const double d = Distance(job.padCenters[g], centres[c]);
                if (d < best) {
                    best = d;
                    label[g] = c;
                }
            }
        }
    };
    for (int round = 0; round < 8; ++round) {
        assign();
        std::vector<Vec2> sum(centres.size(), Vec2{0.0, 0.0});
        std::vector<size_t> count(centres.size(), 0);
        for (size_t g : groups) {
            sum[label[g]] = sum[label[g]] + job.padCenters[g];
            ++count[label[g]];
        }
        for (size_t c = 0; c < centres.size(); ++c) {
            if (count[c]) centres[c] = sum[c] * (1.0 / static_cast<double>(count[c]));
        }
    }
    assign();

    // Non-empty clusters; each grows from the pad nearest its centre (the root's from the root).
    std::vector<int> index(centres.size(), -1);
    state.unitOf.assign(n, -1);
    state.unitGroups.clear();
    for (size_t g : groups) {
        if (index[label[g]] < 0) {
            index[label[g]] = static_cast<int>(state.unitGroups.size());
            state.unitGroups.emplace_back();
        }
        state.unitOf[g] = index[label[g]];
        state.unitGroups[index[label[g]]].push_back(g);
    }
    if (state.unitGroups.size() < 2) return;
    state.unitTree.assign(state.unitGroups.size(), {});
    state.unitDone.assign(state.unitGroups.size(), 0);
    for (size_t c = 0; c < state.unitGroups.size(); ++c) {
        const std::vector<size_t>& members = state.unitGroups[c];
        size_t seed = members.front();
        if (std::find(members.begin(), members.end(), state.root) != members.end()) {
            seed = state.root;
        } else {
            const Vec2 centre = centres[label[seed]];
            for (size_t g : members) {
                if (Distance(job.padCenters[g], centre) < Distance(job.padCenters[seed], centre)) seed = g;
            }
        }
        state.connected[seed] = 1;
        state.unitTree[c] = job.terminals[seed];
    }
    state.phase = NetSearch::Phase::Clusters;
}

void GridRouter::BeginJoin(NetSearch& state)
{
    const NetJob& job = *state.job;
    const size_t n = job.terminals.size();
    // The root's cluster is the tree. Every other cluster becomes a unit to
    // join (its connected pads and copper), and so does every pad a cluster
    // could not reach (it gets another try from the tree).
    const int rootCluster = state.unitParent.empty() ? state.unitOf[state.root] : FindUnit(state, state.unitOf[state.root]);
    state.unitParent.clear(); // merged clusters were emptied into their representative
    std::vector<std::vector<uint32_t>> clusterTree = std::move(state.unitTree);
    std::vector<std::vector<size_t>> clusterGroups = std::move(state.unitGroups);
    state.tree = std::move(clusterTree[rootCluster]);
    state.unitTree.clear();
    state.unitGroups.clear();
    std::vector<int> unitOf(n, -1);
    for (size_t c = 0; c < clusterGroups.size(); ++c) {
        int unit = -1;
        for (size_t g : clusterGroups[c]) {
            const bool inCluster = state.connected[g] != 0;
            if (inCluster && static_cast<int>(c) == rootCluster) continue; // part of the tree
            if (inCluster) {
                if (unit < 0) {
                    unit = static_cast<int>(state.unitGroups.size());
                    state.unitGroups.emplace_back();
                    state.unitTree.push_back(std::move(clusterTree[c]));
                }
                state.unitGroups[unit].push_back(g);
                unitOf[g] = unit;
                state.connected[g] = 0;
            } else {
                unitOf[g] = static_cast<int>(state.unitGroups.size());
                state.unitGroups.push_back({g});
                state.unitTree.push_back(job.terminals[g]);
                state.failed[g] = 0;
            }
        }
    }
    state.unitOf = std::move(unitOf);
    state.unitDone.assign(state.unitGroups.size(), 0);
    state.phase = NetSearch::Phase::Join;
}

int GridRouter::FindUnit(NetSearch& state, int c) const
{
    while (state.unitParent[c] != c) {
        state.unitParent[c] = state.unitParent[state.unitParent[c]];
        c = state.unitParent[c];
    }
    return c;
}

SearchCosts GridRouter::TargetCosts(const NetSearch& state, size_t next, const std::vector<size_t>& from) const
{
    SearchCosts costs = state.costs;
    static const double negotiatedMargin = [] {
        const char* env = std::getenv("AUTOROUTER_WINDOW_MM"); // negotiated window margin; negative = no window
        return env ? std::atof(env) : -1.0;
    }();
    double margin = kStrictWindowMarginMm;
    if (!state.strict) {
        if (negotiatedMargin < 0.0 || state.phase != NetSearch::Phase::Tree || state.unwindowed[next] || from.empty()) {
            return costs;
        }
        margin = negotiatedMargin;
    }
    // Strict (legalising) searches repair local conflicts: confine them to
    // the target pad and its nearest connected pad, with a generous margin,
    // instead of flooding the whole board when no legal route exists.
    const NetJob& job = *state.job;
    size_t nearest = state.root;
    double nearestDist = std::numeric_limits<double>::infinity();
    for (size_t i : from) {
        const double d = GroupDistance(job, i, next);
        if (d < nearestDist) {
            nearestDist = d;
            nearest = i;
        }
    }
    BBox window;
    for (uint32_t t : job.terminals[next]) window.Expand(m_grid.CellCenter(m_grid.XOf(t), m_grid.YOf(t)));
    for (uint32_t t : job.terminals[nearest]) window.Expand(m_grid.CellCenter(m_grid.XOf(t), m_grid.YOf(t)));
    double inflate = std::max(margin, 0.5 * std::max(window.Width(), window.Height()));
    if (!state.strict) inflate *= static_cast<double>(1 << std::min(job.windowGrowth, 16));
    window.Inflate(inflate);
    m_grid.NearestCell({window.minX, window.minY}, costs.windowX0, costs.windowY0);
    m_grid.NearestCell({window.maxX, window.maxY}, costs.windowX1, costs.windowY1);
    return costs;
}

bool GridRouter::NextTargets(NetSearch& state, size_t width)
{
    NetJob& job = *state.job;
    const size_t n = job.terminals.size();
    state.targets.clear();
    state.targetCosts.clear();
    state.targetFrom.clear();
    state.targetTo.clear();
    state.targetUnit.clear();
    state.targetPeer.clear();
    auto nearestTo = [&](const std::vector<size_t>& from, const std::vector<size_t>& candidates, size_t& best) {
        double bestDist = std::numeric_limits<double>::infinity();
        for (size_t g : candidates) {
            for (size_t f : from) {
                const double d = GroupDistance(job, f, g);
                if (d < bestDist) {
                    bestDist = d;
                    best = g;
                }
            }
        }
        return bestDist;
    };

    if (state.phase == NetSearch::Phase::Clusters) {
        // Each cluster searches for its nearest unconnected pad.
        for (size_t c = 0; c < state.unitGroups.size(); ++c) {
            if (state.unitDone[c]) continue;
            std::vector<size_t> from, open;
            for (size_t g : state.unitGroups[c]) (state.connected[g] ? from : open).push_back(g);
            open.erase(std::remove_if(open.begin(), open.end(), [&](size_t g) { return state.failed[g] || job.unreachable[g]; }),
                       open.end());
            size_t next = n;
            nearestTo(from, open, next);
            if (next == n) {
                state.unitDone[c] = 1;
                continue;
            }
            state.targets.push_back(next);
            state.targetCosts.push_back(TargetCosts(state, next, from));
            state.targetFrom.push_back(&state.unitTree[c]);
            state.targetTo.push_back(&job.terminals[next]);
            state.targetUnit.push_back(static_cast<int>(c));
        }
        if (!state.targets.empty()) return true;
        static const bool merge = [] {
            const char* env = std::getenv("AUTOROUTER_CLUSTER_MERGE");
            return !env || std::atoi(env) != 0;
        }();
        if (merge) {
            state.unitParent.resize(state.unitGroups.size());
            for (size_t c = 0; c < state.unitParent.size(); ++c) state.unitParent[c] = static_cast<int>(c);
            state.unitDone.assign(state.unitGroups.size(), 0);
            state.phase = NetSearch::Phase::Merge;
        } else {
            BeginJoin(state);
        }
    }

    if (state.phase == NetSearch::Phase::Merge) {
        // Every cluster searches for its nearest other one; the closer of two
        // paths between the same clusters wins (union-find on acceptance).
        std::vector<int> roots;
        std::vector<std::vector<size_t>> linked(state.unitGroups.size());
        for (size_t c = 0; c < state.unitGroups.size(); ++c) {
            if (FindUnit(state, static_cast<int>(c)) != static_cast<int>(c)) continue;
            for (size_t g : state.unitGroups[c]) {
                if (state.connected[g]) linked[c].push_back(g);
            }
            if (!linked[c].empty()) roots.push_back(static_cast<int>(c));
        }
        std::set<std::pair<int, int>> pairs;
        for (int r : roots) {
            if (roots.size() < 2) break;
            if (state.unitDone[r]) continue; // could not reach its nearest
            int peer = -1;
            size_t peerGroup = n;
            double peerDist = std::numeric_limits<double>::infinity();
            for (int d : roots) {
                if (d == r) continue;
                size_t g = n;
                const double dist = nearestTo(linked[r], linked[d], g);
                if (g != n && dist < peerDist) {
                    peerDist = dist;
                    peer = d;
                    peerGroup = g;
                }
            }
            if (peer < 0 || !pairs.insert({std::min(r, peer), std::max(r, peer)}).second) continue;
            state.targets.push_back(peerGroup);
            state.targetCosts.push_back(TargetCosts(state, peerGroup, linked[r]));
            state.targetFrom.push_back(&state.unitTree[r]);
            state.targetTo.push_back(&state.unitTree[peer]);
            state.targetUnit.push_back(r);
            state.targetPeer.push_back(peer);
        }
        if (!state.targets.empty()) return true;
        BeginJoin(state);
    }

    if (state.phase == NetSearch::Phase::Join) {
        // The nearest unit to the tree.
        std::vector<size_t> from;
        for (size_t g = 0; g < n; ++g) {
            if (state.connected[g]) from.push_back(g);
        }
        for (;;) {
            int bestUnit = -1;
            size_t bestGroup = n;
            double bestDist = std::numeric_limits<double>::infinity();
            for (size_t u = 0; u < state.unitGroups.size(); ++u) {
                if (state.unitDone[u]) continue;
                size_t g = n;
                const double d = nearestTo(from, state.unitGroups[u], g);
                if (g != n && d < bestDist) {
                    bestDist = d;
                    bestUnit = static_cast<int>(u);
                    bestGroup = g;
                }
            }
            if (bestUnit < 0) break;
            const std::vector<size_t>& members = state.unitGroups[bestUnit];
            if (std::all_of(members.begin(), members.end(), [&](size_t g) { return job.unreachable[g] != 0; })) {
                ++m_stats.skipped_searches;
                state.unitDone[bestUnit] = 1;
                for (size_t g : members) state.failed[g] = 1;
                continue;
            }
            state.targets.push_back(bestGroup);
            state.targetCosts.push_back(TargetCosts(state, bestGroup, from));
            state.targetFrom.push_back(&state.tree);
            state.targetTo.push_back(&state.unitTree[bestUnit]);
            state.targetUnit.push_back(bestUnit);
            return true;
        }
        job.complete = std::all_of(state.connected.begin(), state.connected.end(), [](char c) { return c != 0; });
        return false;
    }

    // Unconnected pads by distance to the connected ones, nearest first.
    std::vector<std::pair<double, size_t>> candidates;
    for (size_t j = 0; j < n; ++j) {
        if (state.connected[j] || state.failed[j]) continue;
        double best = std::numeric_limits<double>::infinity();
        for (size_t i = 0; i < n; ++i) {
            if (state.connected[i]) best = std::min(best, GroupDistance(job, i, j));
        }
        candidates.emplace_back(best, j);
    }
    std::sort(candidates.begin(), candidates.end());
    std::vector<size_t> from;
    for (size_t i = 0; i < n; ++i) {
        if (state.connected[i]) from.push_back(i);
    }

    static const double reach = [] {
        const char* env = std::getenv("AUTOROUTER_SPECULATIVE_REACH");
        return env ? std::atof(env) : kSpeculativeReach;
    }();
    for (const auto& [distance, next] : candidates) {
        if (state.targets.size() >= width) break;
        // Further pads only if about as near as the first: a batch takes as
        // long as its longest search.
        if (!state.targets.empty() && distance > reach * candidates.front().first) break;
        // In negotiated mode congestion only costs, never blocks, and the tree
        // always lies in the root pad's region: a pad unreachable once stays so.
        if (job.unreachable[next]) {
            ++m_stats.skipped_searches;
            state.failed[next] = 1;
            continue;
        }
        state.targets.push_back(next);
        state.targetCosts.push_back(TargetCosts(state, next, from));
        if (job.hasPours) {
            // The tree may hold whole pour islands: search from the group's
            // pads to it (a large target set is cheap, a large source set is not).
            state.targetFrom.push_back(&job.sourceCells[next]);
            state.targetTo.push_back(&state.tree);
        } else {
            state.targetFrom.push_back(&state.tree);
            state.targetTo.push_back(&job.terminals[next]);
        }
        state.targetUnit.push_back(-1);
    }
    if (state.targets.empty()) {
        job.complete = std::all_of(state.connected.begin(), state.connected.end(), [](char c) { return c != 0; });
        return false;
    }
    return true;
}

double GridRouter::PathLength(const std::vector<uint32_t>& path) const
{
    double length = 0.0;
    for (size_t i = 1; i < path.size(); ++i) {
        const int dx = m_grid.XOf(path[i]) - m_grid.XOf(path[i - 1]);
        const int dy = m_grid.YOf(path[i]) - m_grid.YOf(path[i - 1]);
        length += (dx != 0 && dy != 0) ? std::sqrt(2.0) : (dx != 0 || dy != 0 ? 1.0 : 0.0);
    }
    return length * m_grid.Pitch();
}

void GridRouter::FinishSearches(NetSearch& state, SearchRequest* requests, double searchMs)
{
    NetJob& job = *state.job;
    const size_t count = state.targets.size();
    const NetSearch::Phase phase = state.phase;

    // Statistics, and failures: the nearest pad's failure is final (as in a
    // sequential route); the other pads' are final only in negotiated mode,
    // where reachability does not depend on how far the tree has grown.
    // A cluster's failure is not final: the pad gets another try from the tree.
    auto Windowed = [&](const SearchCosts& c) {
        return c.windowX0 > 0 || c.windowY0 > 0 || c.windowX1 < m_grid.Width() - 1 || c.windowY1 < m_grid.Height() - 1;
    };
    // A negotiated path along its window's edge may have wanted to go further:
    // the net's windows grow from its next route on (as in VPR).
    auto touchesEdge = [&](const std::vector<uint32_t>& path, const SearchCosts& c) {
        const int x0 = std::max(0, c.windowX0), y0 = std::max(0, c.windowY0);
        const int x1 = std::min(m_grid.Width() - 1, c.windowX1), y1 = std::min(m_grid.Height() - 1, c.windowY1);
        for (uint32_t cell : path) {
            const int x = m_grid.XOf(cell), y = m_grid.YOf(cell);
            if ((x == x0 && x0 > 0) || (y == y0 && y0 > 0) || (x == x1 && x1 < m_grid.Width() - 1) ||
                (y == y1 && y1 < m_grid.Height() - 1)) {
                return true;
            }
        }
        return false;
    };
    std::vector<size_t> found;
    for (size_t j = 0; j < count; ++j) {
        const SearchRequest& request = requests[j];
        const long long expansions = static_cast<long long>(request.expansions);
        ++m_stats.searches;
        m_stats.search_ms += searchMs;
        m_stats.expansions += expansions;
        if (request.found) {
            found.push_back(j);
            if (!state.strict && !state.windowGrown && Windowed(state.targetCosts[j]) &&
                touchesEdge(request.path, state.targetCosts[j])) {
                ++job.windowGrowth;
                state.windowGrown = true;
            }
            continue;
        }
        ++m_stats.failed_searches;
        m_stats.failed_expansions += expansions;
        m_stats.failed_search_ms += searchMs;
        if (state.strict) {
            ++m_stats.strict_failed_searches;
            m_stats.strict_failed_ms += searchMs;
        }
        const size_t next = state.targets[j];
        if (phase == NetSearch::Phase::Clusters) {
            state.failed[next] = 1;
        } else if (phase == NetSearch::Phase::Merge) {
            state.unitDone[state.targetUnit[j]] = 1; // left for the join from the tree
        } else if (phase == NetSearch::Phase::Join) {
            const int unit = state.targetUnit[j];
            state.unitDone[unit] = 1;
            for (size_t g : state.unitGroups[unit]) {
                state.failed[g] = 1;
                if (!state.strict) job.unreachable[g] = 1; // no path to any of its copper
            }
        } else if (!state.strict && Windowed(state.targetCosts[j])) {
            state.unwindowed[next] = 1; // the window may have cut it off: search again everywhere
        } else if (!state.strict) {
            job.unreachable[next] = 1;
            state.failed[next] = 1;
        } else if (j == 0) {
            state.failed[next] = 1;
        }
    }

    auto accept = [&](const std::vector<uint32_t>& path) {
        // Paths that start or end on an escape cell need that pad's stub.
        UseStubAt(job, path.front());
        UseStubAt(job, path.back());
        if (path.size() > 1) job.paths.push_back(path);
    };
    if (phase == NetSearch::Phase::Clusters) {
        for (size_t j : found) {
            const size_t next = state.targets[j];
            std::vector<uint32_t>& tree = state.unitTree[state.targetUnit[j]];
            tree.insert(tree.end(), requests[j].path.begin(), requests[j].path.end());
            tree.insert(tree.end(), job.terminals[next].begin(), job.terminals[next].end());
            state.connected[next] = 1;
            accept(requests[j].path);
        }
        return;
    }
    if (phase == NetSearch::Phase::Merge) {
        std::vector<double> lengths(count, 0.0);
        for (size_t j : found) lengths[j] = PathLength(requests[j].path);
        std::stable_sort(found.begin(), found.end(), [&](size_t a, size_t b) { return lengths[a] < lengths[b]; });
        for (size_t j : found) {
            const int a = FindUnit(state, state.targetUnit[j]), b = FindUnit(state, state.targetPeer[j]);
            if (a == b) continue; // already joined by a shorter path in this round
            state.unitParent[b] = a;
            std::vector<uint32_t>& tree = state.unitTree[a];
            tree.insert(tree.end(), requests[j].path.begin(), requests[j].path.end());
            tree.insert(tree.end(), state.unitTree[b].begin(), state.unitTree[b].end());
            state.unitTree[b].clear();
            state.unitGroups[a].insert(state.unitGroups[a].end(), state.unitGroups[b].begin(), state.unitGroups[b].end());
            state.unitGroups[b].clear();
            state.unitDone[a] = 0;
            accept(requests[j].path);
        }
        return;
    }
    if (phase == NetSearch::Phase::Join) {
        for (size_t j : found) {
            const int unit = state.targetUnit[j];
            state.tree.insert(state.tree.end(), requests[j].path.begin(), requests[j].path.end());
            state.tree.insert(state.tree.end(), state.unitTree[unit].begin(), state.unitTree[unit].end());
            for (size_t g : state.unitGroups[unit]) state.connected[g] = 1;
            state.unitDone[unit] = 1;
            accept(requests[j].path);
        }
        return;
    }

    // Accept the shortest path, then each other one whose pad is no closer to
    // the copper accepted in this step than its own path is long: joining that
    // copper instead could not have been shorter. The rest are searched again.
    std::vector<double> lengths(count, 0.0);
    for (size_t j : found) lengths[j] = PathLength(requests[j].path);
    std::stable_sort(found.begin(), found.end(), [&](size_t a, size_t b) { return lengths[a] < lengths[b]; });
    std::vector<Vec2> added; // cell centres of paths accepted in this step
    for (size_t j : found) {
        const size_t next = state.targets[j];
        const std::vector<uint32_t>& path = requests[j].path;
        if (!added.empty()) {
            double nearest = std::numeric_limits<double>::infinity();
            for (const Vec2& c : added) nearest = std::min(nearest, Distance(c, job.padCenters[next]));
            if (lengths[j] > nearest * kSpeculativeSlack) continue;
        }
        for (uint32_t c : path) added.push_back(m_grid.CellCenter(m_grid.XOf(c), m_grid.YOf(c)));
        state.tree.insert(state.tree.end(), path.begin(), path.end());
        state.tree.insert(state.tree.end(), job.terminals[next].begin(), job.terminals[next].end());
        state.connected[next] = 1;
        accept(path);
    }
}

void GridRouter::RouteNets(const std::vector<NetJob*>& jobs, bool strict)
{
    // Search slots beyond one per net go to further pads of the same nets.
    const size_t slots = static_cast<size_t>(std::max(1, m_search->BatchSize()));
    auto width = [&](size_t activeNets) {
        return std::max<size_t>(1, std::min(kMaxPadsPerStep, slots / std::max<size_t>(1, activeNets)));
    };
    std::vector<NetSearch> states(jobs.size());
    std::vector<size_t> active;
    for (size_t i = 0; i < jobs.size(); ++i) {
        if (BeginNet(states[i], *jobs[i], strict, slots / jobs.size())) active.push_back(i);
    }
    {
        const size_t w = width(active.size());
        std::vector<size_t> started;
        for (size_t i : active) {
            if (NextTargets(states[i], w)) started.push_back(i);
        }
        active.swap(started);
    }
    std::vector<SearchRequest> requests;
    std::vector<std::pair<NetJob*, size_t>> requestTarget; // per request: its net and target group
    while (!active.empty()) {
        requests.clear();
        requestTarget.clear();
        for (size_t i : active) {
            const NetSearch& state = states[i];
            for (size_t t = 0; t < state.targets.size(); ++t) {
                requestTarget.emplace_back(state.job, state.targets[t]);
                SearchRequest r;
                r.net = state.job->code;
                r.sources = state.targetFrom[t];
                r.targets = state.targetTo[t];
                r.costs = state.targetCosts[t];
                requests.push_back(std::move(r));
            }
        }
        // Target bounds (RoutingSettings::target_bound_mm), computed on the CPU.
        static const char* envBoundMm = std::getenv("AUTOROUTER_TARGET_BOUND_MM");
        static const char* envBoundMin = std::getenv("AUTOROUTER_BOUND_MIN_EXP");
        const double boundMm = envBoundMm ? std::atof(envBoundMm) : m_settings.target_bound_mm;
        const uint32_t boundMinExpansions =
            envBoundMin ? static_cast<uint32_t>(std::atoll(envBoundMin)) : kBoundMinExpansions;
        auto lastExpansions = [&](size_t j) -> uint32_t& {
            NetJob& job = *requestTarget[j].first;
            if (job.lastExpansions.size() != job.terminals.size()) job.lastExpansions.assign(job.terminals.size(), 0);
            return job.lastExpansions[requestTarget[j].second];
        };
        if (boundMm > 0.0 && !strict) {
            const auto boundStart = Clock::now();
            const int margin = std::max(1, static_cast<int>(std::lround(boundMm / m_grid.Pitch())));
            if (m_boundMaps.size() < requests.size()) m_boundMaps.resize(requests.size());
            for (size_t j = 0; j < requests.size(); ++j) {
                if (lastExpansions(j) < boundMinExpansions) continue; // its last search was cheap: no bound
                TargetBound(m_grid, requests[j].net, *requests[j].targets, margin,
                            static_cast<float>(m_settings.via_cost), requests[j].costs, m_boundMaps[j]);
            }
            m_stats.bound_ms += MsSince(boundStart);
        }
        const auto start = Clock::now();
        m_search->FindPaths(requests);
        for (size_t j = 0; j < requests.size(); ++j) {
            lastExpansions(j) = static_cast<uint32_t>(std::min<uint64_t>(requests[j].expansions, UINT32_MAX));
        }
        uint64_t longest = 0;
        auto bucketOf = [&](uint64_t e) {
            size_t b = 0;
            for (uint64_t limit = 10; e >= limit && b + 1 < m_passBuckets.size(); limit *= 10) ++b;
            return b;
        };
        static const long long logAbove = [] {
            const char* env = std::getenv("AUTOROUTER_LOG_SEARCHES");
            return env ? std::atoll(env) : 0LL;
        }();
        for (const SearchRequest& r : requests) {
            if (logAbove > 0 && static_cast<long long>(r.expansions) >= logAbove) LogSearch(r);
            longest = std::max<uint64_t>(longest, r.expansions);
            SizeBucket& bucket = m_passBuckets[bucketOf(r.expansions)];
            (r.found ? bucket.found : bucket.failed) += 1;
            (r.found ? bucket.foundExp : bucket.failedExp) += static_cast<long long>(r.expansions);
        }
        m_passBuckets[bucketOf(longest)].critical += static_cast<long long>(longest);
        m_stats.critical_expansions += static_cast<long long>(longest);
        // Searches of a batch run together: share its time out evenly.
        const double ms = MsSince(start) / static_cast<double>(requests.size());
        ++m_stats.search_batches;

        const size_t w = width(active.size());
        std::vector<size_t> stillActive;
        size_t offset = 0;
        for (size_t i : active) {
            NetSearch& state = states[i];
            const size_t count = state.targets.size();
            FinishSearches(state, requests.data() + offset, ms);
            offset += count;
            if (NextTargets(state, w)) stillActive.push_back(i);
        }
        active.swap(stillActive);
    }
}

BBox GridRouter::BatchArea(const NetJob& job, bool strict) const
{
    BBox area = job.terminalBox;
    if (!area.IsValid()) return area;
    if (strict) {
        // Every strict window of this net lies within the terminal box grown
        // like the windows themselves; its keep-outs reach a halo further.
        area.Inflate(std::max(kStrictWindowMarginMm, 0.5 * std::max(area.Width(), area.Height())) +
                     m_maxHaloRadius + m_grid.Pitch());
    } else {
        static const double separation = [] {
            const char* env = std::getenv("AUTOROUTER_BATCH_SEPARATION");
            return env ? std::atof(env) : kBatchSeparationMm;
        }();
        if (separation < 0) return BBox{}; // experiment: negotiated batches ignore overlap
        area.Inflate(0.5 * separation);
    }
    return area;
}

std::vector<GridRouter::NetJob*> GridRouter::TakeBatch(std::vector<NetJob*>& pending, bool strict)
{
    const size_t maxSize = static_cast<size_t>(std::max(1, m_search->BatchSize()));
    std::vector<NetJob*> batch;
    if (maxSize == 1 || pending.front()->solo) {
        pending.front()->solo = false;
        batch.push_back(pending.front());
        pending.erase(pending.begin());
        return batch;
    }
    const bool validate = ValidateBatches();
    if (validate && m_tileCells == 0) {
        static const double tileMm = [] {
            const char* env = std::getenv("AUTOROUTER_BATCH_TILE");
            return env ? std::atof(env) : kBatchTileMm;
        }();
        m_tileCells = std::max(1, static_cast<int>(std::lround(tileMm / m_grid.Pitch())));
        m_tilesX = (m_grid.Width() + m_tileCells - 1) / m_tileCells;
        m_tilesY = (m_grid.Height() + m_tileCells - 1) / m_tileCells;
        m_tileStamp.assign(static_cast<size_t>(m_tilesX) * m_tilesY, 0);
    }
    if (validate && ++m_tileGeneration == 0) {
        std::fill(m_tileStamp.begin(), m_tileStamp.end(), 0);
        m_tileGeneration = 1;
    }
    std::vector<BBox> areas;
    std::vector<char> taken(pending.size(), 0);
    const size_t lookahead = std::min(pending.size(), maxSize * kBatchLookahead);
    for (size_t i = 0; i < lookahead && batch.size() < maxSize; ++i) {
        NetJob& job = *pending[i];
        if (job.solo) continue; // waits for its own batch
        bool overlaps = false;
        if (validate) {
            UpdateFootprint(job, strict);
            for (uint32_t t : job.footprint) {
                if (m_tileStamp[t] == m_tileGeneration) {
                    overlaps = true;
                    break;
                }
            }
            if (overlaps) continue;
            for (uint32_t t : job.footprint) m_tileStamp[t] = m_tileGeneration;
        } else {
            const BBox area = BatchArea(job, strict);
            for (const BBox& other : areas) {
                if (!area.IsValid() || !other.IsValid()) continue;
                overlaps |= area.minX <= other.maxX && other.minX <= area.maxX && area.minY <= other.maxY &&
                            other.minY <= area.maxY;
            }
            if (overlaps) continue;
            areas.push_back(area);
        }
        batch.push_back(&job);
        taken[i] = 1;
    }
    size_t out = 0;
    for (size_t i = 0; i < pending.size(); ++i) {
        if (!taken[i]) pending[out++] = pending[i];
    }
    pending.resize(out);
    return batch;
}

void GridRouter::UpdateFootprint(NetJob& job, bool strict)
{
    if (!job.footprintStale) return;
    job.footprintStale = false;
    std::vector<uint32_t>& tiles = job.footprint;
    tiles.clear();
    const int tc = m_tileCells;
    auto addCell = [&](int x, int y) {
        x = std::clamp(x, 0, m_grid.Width() - 1);
        y = std::clamp(y, 0, m_grid.Height() - 1);
        tiles.push_back(static_cast<uint32_t>((y / tc) * m_tilesX + x / tc));
    };
    if (job.hasPours || !job.pourFills.empty()) {
        // Pour nets: their whole area. Their islands are regrouped around the
        // other nets before routing, which a batch cannot validate.
        const BBox area = BatchArea(job, strict);
        if (area.IsValid()) {
            const Vec2 o = m_grid.CellCenter(0, 0);
            const double p = m_grid.Pitch();
            const int x0 = static_cast<int>((area.minX - o.x) / p), x1 = static_cast<int>((area.maxX - o.x) / p);
            const int y0 = static_cast<int>((area.minY - o.y) / p), y1 = static_cast<int>((area.maxY - o.y) / p);
            for (int ty = std::max(0, y0) / tc; ty <= std::clamp(y1, 0, m_grid.Height() - 1) / tc; ++ty) {
                for (int tx = std::max(0, x0) / tc; tx <= std::clamp(x1, 0, m_grid.Width() - 1) / tc; ++tx) {
                    tiles.push_back(static_cast<uint32_t>(ty * m_tilesX + tx));
                }
            }
        }
    } else {
        bool routed = false;
        for (const auto& path : job.paths) {
            for (uint32_t c : path) addCell(m_grid.XOf(c), m_grid.YOf(c));
            routed = routed || !path.empty();
        }
        for (const auto& stub : job.usedStubs) {
            for (uint32_t c : stub.cells) addCell(m_grid.XOf(c), m_grid.YOf(c));
        }
        if (!routed) {
            // Not routed yet: where a direct route would run.
            const Vec2 o = m_grid.CellCenter(0, 0);
            const double p = m_grid.Pitch();
            for (const auto& [a, b] : SpanningTreeEdges(job.padPositions)) {
                const double ax = (a.x - o.x) / p, ay = (a.y - o.y) / p, bx = (b.x - o.x) / p, by = (b.y - o.y) / p;
                const int steps = 1 + static_cast<int>(std::max(std::abs(bx - ax), std::abs(by - ay)) / (0.5 * tc));
                for (int s = 0; s <= steps; ++s) {
                    const double f = static_cast<double>(s) / steps;
                    addCell(static_cast<int>(std::lround(ax + (bx - ax) * f)), static_cast<int>(std::lround(ay + (by - ay) * f)));
                }
            }
            for (const Vec2& pad : job.padPositions) {
                addCell(static_cast<int>(std::lround((pad.x - o.x) / p)), static_cast<int>(std::lround((pad.y - o.y) / p)));
            }
        }
    }
    // Grow by one tile: routes in neighbouring tiles can still meet.
    std::sort(tiles.begin(), tiles.end());
    tiles.erase(std::unique(tiles.begin(), tiles.end()), tiles.end());
    const std::vector<uint32_t> core = tiles;
    for (uint32_t t : core) {
        const int tx = static_cast<int>(t % m_tilesX), ty = static_cast<int>(t / m_tilesX);
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                const int x = tx + dx, y = ty + dy;
                if (x >= 0 && y >= 0 && x < m_tilesX && y < m_tilesY) tiles.push_back(static_cast<uint32_t>(y * m_tilesX + x));
            }
        }
    }
    std::sort(tiles.begin(), tiles.end());
    tiles.erase(std::unique(tiles.begin(), tiles.end()), tiles.end());
}

std::vector<GridRouter::SavedRoute> GridRouter::RipUpBatch(const std::vector<NetJob*>& batch, bool regroup)
{
    ++m_stats.net_batches;
    m_stats.nets_routed += static_cast<long long>(batch.size());
    std::vector<SavedRoute> saved(batch.size());
    const bool keep = batch.size() > 1 && ValidateBatches();
    for (size_t i = 0; i < batch.size(); ++i) {
        NetJob& job = *batch[i];
        if (keep) {
            SavedRoute& s = saved[i];
            s.halo = job.halo;
            s.viaHalo = job.viaHalo;
            s.paths = job.paths;
            s.corridors = job.corridors;
            s.usedStubs = job.usedStubs;
            s.complete = job.complete;
        }
        RipUp(job);
        if (regroup) RegroupByLivePours(job); // pour nets: by the islands other nets have left
    }
    return saved;
}

bool GridRouter::ValidateBatches() const
{
    static const bool forced = [] {
        const char* env = std::getenv("AUTOROUTER_BATCH_VALIDATE");
        return env && std::atoi(env) != 0;
    }();
    return forced || m_settings.validate_batches;
}

std::vector<uint16_t> GridRouter::PathCongestion(const NetJob& job) const
{
    // Exactly what the searches read: the usage of each cell a path enters
    // and the via usage where it changes layer (plus its stubs' cells).
    std::vector<uint16_t> seen;
    const std::vector<uint16_t>& usage = m_usage[job.ruleSet];
    const std::vector<uint16_t>& viaUsage = m_viaUsage[job.ruleSet];
    for (const auto& path : job.paths) {
        for (size_t i = 0; i < path.size(); ++i) {
            seen.push_back(usage[path[i]]);
            if (IsViaCell(path, i)) seen.push_back(viaUsage[m_grid.PlanarIndex(m_grid.XOf(path[i]), m_grid.YOf(path[i]))]);
        }
    }
    for (const auto& stub : job.usedStubs) {
        for (uint32_t cell : stub.cells) seen.push_back(usage[cell]);
    }
    return seen;
}

void GridRouter::CountHalo(const SavedRoute& route, int delta)
{
    for (size_t k = 0; k < route.halo.size(); ++k) {
        for (uint32_t cell : route.halo[k]) {
            uint16_t& u = m_usage[k][cell];
            if (delta > 0 ? u < std::numeric_limits<uint16_t>::max() : u > 0) u = static_cast<uint16_t>(u + delta);
        }
        for (uint32_t cell : route.viaHalo[k]) {
            uint16_t& u = m_viaUsage[k][cell];
            if (delta > 0 ? u < std::numeric_limits<uint16_t>::max() : u > 0) u = static_cast<uint16_t>(u + delta);
        }
    }
}

std::vector<GridRouter::NetJob*> GridRouter::SettleBatch(const std::vector<NetJob*>& batch,
                                                         std::vector<SavedRoute>& saved)
{
    std::vector<NetJob*> again;
    if (batch.size() < 2 || !ValidateBatches()) {
        for (NetJob* job : batch) Settle(*job);
        return again;
    }
    // The searches ran with all the batch's nets ripped up. Routed one after
    // the other, each would have seen the new keep-outs of those before it
    // and the old ones of those after. Both only raise costs, so a net's paths
    // are still what its search would have found (cheapest; in a strict
    // search, legal) if none of those keep-outs reaches a cell they use.
    std::vector<std::vector<uint16_t>> seen(batch.size());
    for (size_t i = 0; i < batch.size(); ++i) seen[i] = PathCongestion(*batch[i]);
    for (const SavedRoute& s : saved) CountHalo(s, +1);
    for (size_t i = 0; i < batch.size(); ++i) {
        NetJob& job = *batch[i];
        CountHalo(saved[i], -1); // its own old route is gone at its turn
        if (PathCongestion(job) == seen[i]) {
            Settle(job);
            continue;
        }
        // Sent back: it keeps its old routing until routed again.
        CountHalo(saved[i], +1);
        job.paths = std::move(saved[i].paths);
        job.corridors = std::move(saved[i].corridors);
        job.usedStubs = std::move(saved[i].usedStubs);
        job.halo = std::move(saved[i].halo);
        job.viaHalo = std::move(saved[i].viaHalo);
        job.complete = saved[i].complete;
        job.footprintStale = true;
        for (size_t k = 0; k < job.halo.size(); ++k) {
            m_search->CongestionChanged(static_cast<int>(k), job.halo[k], job.viaHalo[k]);
        }
        if (i == 0) job.solo = true; // so that it makes progress
        again.push_back(&job);
    }
    m_stats.batch_rejections += static_cast<long long>(again.size());
    return again;
}

bool GridRouter::IsViaCell(const std::vector<uint32_t>& path, size_t i) const
{
    auto sameXY = [&](uint32_t a, uint32_t b) {
        return m_grid.XOf(a) == m_grid.XOf(b) && m_grid.YOf(a) == m_grid.YOf(b) &&
               m_grid.LayerOf(a) != m_grid.LayerOf(b);
    };
    return (i > 0 && sameXY(path[i - 1], path[i])) || (i + 1 < path.size() && sameXY(path[i], path[i + 1]));
}

void GridRouter::ClaimHalo(NetJob& job)
{
    const auto start = Clock::now();
    struct AddTime {
        double& total;
        Clock::time_point start;
        ~AddTime() { total += MsSince(start); }
    } addTime{m_stats.halo_ms, start};
    const int nx = m_grid.Width(), ny = m_grid.Height(), nl = m_grid.Layers();
    const int a = job.ruleSet;
    job.footprintStale = true;

    // One claim per rule set k, sized for the pair (a, k).
    for (int k = 0; k < m_grid.RuleSetCount(); ++k) {
        if (++m_haloGeneration == 0) {
            std::fill(m_haloStamp.begin(), m_haloStamp.end(), 0);
            std::fill(m_planarStamp.begin(), m_planarStamp.end(), 0);
            m_haloGeneration = 1;
        }
        const uint32_t gen = m_haloGeneration;
        std::vector<uint16_t>& usage = m_usage[k];
        std::vector<uint16_t>& viaUsage = m_viaUsage[k];

        auto claimDisk = [&](int x, int y, int layer, const Disk& disk) {
            for (const auto& [dx, dy] : disk) {
                const int cx = x + dx, cy = y + dy;
                if (cx < 0 || cy < 0 || cx >= nx || cy >= ny) continue;
                const uint32_t cell = m_grid.Index(cx, cy, layer);
                if (m_haloStamp[cell] == gen) continue;
                m_haloStamp[cell] = gen;
                job.halo[k].push_back(cell);
                if (usage[cell] < std::numeric_limits<uint16_t>::max()) ++usage[cell];
            }
        };
        auto claimViaDisk = [&](int x, int y, const Disk& disk) {
            for (const auto& [dx, dy] : disk) {
                const int cx = x + dx, cy = y + dy;
                if (cx < 0 || cy < 0 || cx >= nx || cy >= ny) continue;
                const uint32_t cell = m_grid.PlanarIndex(cx, cy);
                if (m_planarStamp[cell] == gen) continue;
                m_planarStamp[cell] = gen;
                job.viaHalo[k].push_back(cell);
                if (viaUsage[cell] < std::numeric_limits<uint16_t>::max()) ++viaUsage[cell];
            }
        };

        for (const auto& path : job.paths) {
            for (size_t i = 0; i < path.size(); ++i) {
                const int x = m_grid.XOf(path[i]), y = m_grid.YOf(path[i]);
                if (IsViaCell(path, i)) {
                    for (int l = 0; l < nl; ++l) claimDisk(x, y, l, m_viaHalo[a][k]);
                    claimViaDisk(x, y, m_viaViaBlock[a][k]);
                } else {
                    claimDisk(x, y, m_grid.LayerOf(path[i]), m_trackHalo[a][k]);
                    claimViaDisk(x, y, m_trackViaBlock[a][k]);
                }
            }
        }
        for (const auto& stub : job.usedStubs) {
            for (uint32_t cell : stub.cells) {
                const int x = m_grid.XOf(cell), y = m_grid.YOf(cell);
                claimDisk(x, y, stub.layer, m_trackHalo[a][k]);
                claimViaDisk(x, y, m_trackViaBlock[a][k]);
            }
        }
        for (const auto& corridor : job.corridors) {
            for (uint32_t cell : corridor) {
                const int x = m_grid.XOf(cell), y = m_grid.YOf(cell);
                claimDisk(x, y, m_grid.LayerOf(cell), m_trackHalo[a][k]);
                claimViaDisk(x, y, m_trackViaBlock[a][k]);
            }
        }
        m_search->CongestionChanged(k, job.halo[k], job.viaHalo[k]);
    }
}

void GridRouter::RipUp(NetJob& job)
{
    struct AddTime {
        double& total;
        Clock::time_point start;
        ~AddTime() { total += MsSince(start); }
    } addTime{m_stats.halo_ms, Clock::now()};
    for (size_t k = 0; k < job.halo.size(); ++k) {
        for (uint32_t cell : job.halo[k]) {
            if (m_usage[k][cell] > 0) --m_usage[k][cell];
        }
        for (uint32_t cell : job.viaHalo[k]) {
            if (m_viaUsage[k][cell] > 0) --m_viaUsage[k][cell];
        }
        m_search->CongestionChanged(static_cast<int>(k), job.halo[k], job.viaHalo[k]);
        job.halo[k].clear();
        job.viaHalo[k].clear();
    }
    job.usedStubs.clear();
    job.paths.clear();
    job.corridors.clear();
    job.complete = false;
    job.footprintStale = true;
}

std::vector<uint32_t> GridRouter::ConflictCells(const NetJob& job) const
{
    // A net's own keep-outs cover its own path, so a count >= 2 means
    // another net's keep-out reaches this track cell or via site.
    std::vector<uint32_t> cells;
    const std::vector<uint16_t>& usage = m_usage[job.ruleSet];
    const std::vector<uint16_t>& viaUsage = m_viaUsage[job.ruleSet];
    for (const auto& path : job.paths) {
        for (size_t i = 0; i < path.size(); ++i) {
            const bool contested = IsViaCell(path, i)
                ? viaUsage[m_grid.PlanarIndex(m_grid.XOf(path[i]), m_grid.YOf(path[i]))] >= 2
                : usage[path[i]] >= 2;
            if (contested) cells.push_back(path[i]);
        }
    }
    for (const auto& stub : job.usedStubs) {
        for (uint32_t cell : stub.cells) {
            if (usage[cell] >= 2) cells.push_back(cell);
        }
    }
    for (const auto& corridor : job.corridors) {
        for (uint32_t cell : corridor) {
            if (usage[cell] >= 2) cells.push_back(cell);
        }
    }
    return cells;
}

void GridRouter::Emit(const NetJob& job, RoutingResult& result)
{
    const double w = job.rules.track_width;
    std::set<std::pair<int, int>> viaSites;

    auto center = [&](uint32_t cell) { return m_grid.CellCenter(m_grid.XOf(cell), m_grid.YOf(cell)); };
    auto addTrack = [&](uint32_t a, uint32_t b) {
        if (a == b) return;
        PcbTrack t;
        t.start = center(a);
        t.end = center(b);
        t.width = w;
        t.layer = m_grid.LayerOf(a);
        t.netCode = job.code;
        t.autorouted = true;
        result.total_track_length += Distance(t.start, t.end);
        m_board.AddTrack(t);
    };
    auto addVia = [&](uint32_t cell) {
        if (!viaSites.insert({m_grid.XOf(cell), m_grid.YOf(cell)}).second) return;
        PcbVia v;
        v.pos = center(cell);
        v.diameter = job.rules.via_diameter;
        v.drill = job.rules.via_drill;
        v.startLayer = 0;
        v.endLayer = m_grid.Layers() - 1;
        v.netCode = job.code;
        v.autorouted = true;
        ++result.via_count;
        m_board.AddVia(v);
    };

    for (const auto& stub : job.usedStubs) {
        for (size_t i = 1; i < stub.points.size(); ++i) {
            if (Distance(stub.points[i - 1], stub.points[i]) < 1e-9) continue;
            PcbTrack t;
            t.start = stub.points[i - 1];
            t.end = stub.points[i];
            t.width = w;
            t.layer = stub.layer;
            t.netCode = job.code;
            t.autorouted = true;
            result.total_track_length += Distance(t.start, t.end);
            m_board.AddTrack(t);
        }
    }

    for (const auto& path : job.paths) {
        // Merge straight runs into single segments; layer changes become vias.
        size_t start = 0;
        int dirX = 0, dirY = 0;
        bool haveDir = false;
        for (size_t i = 1; i < path.size(); ++i) {
            const uint32_t a = path[i - 1], b = path[i];
            if (m_grid.LayerOf(a) != m_grid.LayerOf(b)) {
                addTrack(path[start], a);
                addVia(b);
                start = i;
                haveDir = false;
                continue;
            }
            const int dx = m_grid.XOf(b) - m_grid.XOf(a), dy = m_grid.YOf(b) - m_grid.YOf(a);
            if (haveDir && (dx != dirX || dy != dirY)) {
                addTrack(path[start], a);
                start = i - 1;
            }
            dirX = dx;
            dirY = dy;
            haveDir = true;
        }
        addTrack(path[start], path.back());
    }
}
