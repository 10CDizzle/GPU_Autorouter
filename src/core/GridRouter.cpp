#include "core/GridRouter.h"
#include "core/BoardCheck.h"
#include "core/PcbData.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <map>
#include <set>
#include <unordered_set>

namespace {
constexpr float kInitialPresentFactor = 0.5f;
constexpr float kPresentGrowth = 1.8f;
constexpr float kHistoryIncrement = 0.4f;
// A pad whose reachable neighbourhood is smaller than this many cells gets escape stubs.
constexpr size_t kHemmedInCells = 200;
// How far beyond the pad edge an escape stub may reach (mm).
constexpr double kEscapeMaxLength = 2.0;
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

    std::string error;
    Report("Building routing grid...");
    if (!m_grid.Build(m_board, m_settings, error)) {
        result.message = error;
        result.failed_nets = netCodes;
        return result;
    }
    Report("Grid " + std::to_string(m_grid.Width()) + " x " + std::to_string(m_grid.Height()) + " x " +
           std::to_string(m_grid.Layers()) + " cells.");

    const size_t cells = m_grid.CellCount();
    m_usage.assign(cells, 0);
    m_viaUsage.assign(static_cast<size_t>(m_grid.Width()) * m_grid.Height(), 0);
    m_history.assign(cells, 0.0f);
    m_haloStamp.assign(cells, 0);
    m_planarStamp.assign(m_viaUsage.size(), 0);
    m_search = std::make_unique<AStarSearch>(m_grid, m_settings);

    const double pitch = m_grid.Pitch();
    const double w = m_settings.track_width, c = m_settings.clearance;
    const double viaR = m_settings.via_diameter * 0.5;
    const double margin = kDynamicMarginPitches * pitch;
    m_trackHalo = DiskOffsets(w + c + margin, pitch);
    m_viaHalo = DiskOffsets(viaR + c + w * 0.5 + margin, pitch);
    m_trackViaBlock = m_viaHalo;
    m_viaViaBlock = DiskOffsets(2.0 * viaR + c + margin, pitch);

    PrepareJobs(netCodes);

    // --- Negotiated passes -------------------------------------------------
    m_presentFactor = kInitialPresentFactor;
    const int passes = std::max(1, m_settings.routing_passes);
    std::vector<NetJob*> toRoute;
    for (auto& job : m_jobs) toRoute.push_back(&job);

    for (int pass = 0; pass < passes && !toRoute.empty(); ++pass) {
        result.passes_used = pass + 1;
        size_t done = 0;
        for (NetJob* job : toRoute) {
            if (Cancelled()) break;
            RipUp(*job);
            RouteNet(*job, /*strict=*/false);
            ClaimHalo(*job);
            if (++done % 50 == 0) {
                Report("Pass " + std::to_string(pass + 1) + ": routed " + std::to_string(done) + " of " +
                       std::to_string(toRoute.size()) + " nets");
            }
        }
        if (Cancelled()) break;

        toRoute.clear();
        for (auto& job : m_jobs) {
            const auto conflicts = ConflictCells(job);
            if (conflicts.empty()) continue;
            toRoute.push_back(&job);
            for (uint32_t cell : conflicts) m_history[cell] += kHistoryIncrement;
        }
        Report("Pass " + std::to_string(pass + 1) + ": " + std::to_string(toRoute.size()) +
               " nets in conflict");
        m_presentFactor *= kPresentGrowth;
    }

    // --- Legalise: reroute remaining conflicts with halos as hard obstacles --
    std::vector<NetJob*> conflicted;
    for (auto& job : m_jobs) {
        if (!ConflictCells(job).empty()) conflicted.push_back(&job);
    }
    if (!conflicted.empty() && !Cancelled()) {
        Report("Final pass: rerouting " + std::to_string(conflicted.size()) + " conflicting nets strictly");
        for (NetJob* job : conflicted) RipUp(*job);
        for (NetJob* job : conflicted) {
            RouteNet(*job, /*strict=*/true);
            ClaimHalo(*job);
        }
    }

    // --- Emit geometry -----------------------------------------------------
    for (const auto& job : m_jobs) {
        Emit(job, result);
        if (job.complete) {
            ++result.nets_routed;
        } else {
            result.failed_nets.push_back(job.code);
        }
    }
    result.success = !Cancelled() && result.nets_routed == result.nets_total;

    char summary[160];
    std::snprintf(summary, sizeof(summary), "Routed %d of %d nets: %.1f mm of track, %d vias, %d pass%s.%s",
                  result.nets_routed, result.nets_total, result.total_track_length, result.via_count,
                  result.passes_used, result.passes_used == 1 ? "" : "es", Cancelled() ? " (cancelled)" : "");
    result.message = summary;
    return result;
}

void GridRouter::PrepareJobs(const std::vector<int>& netCodes)
{
    std::map<int, std::vector<const PcbPad*>> padsByNet;
    for (const PcbPad& pad : m_board.GetPads()) {
        if (pad.netCode != kNoNet) padsByNet[pad.netCode].push_back(&pad);
    }

    std::unique_ptr<CopperIndex> copper; // built on first need
    size_t escaped = 0;

    m_jobs.clear();
    for (int code : netCodes) {
        NetJob job;
        job.code = code;
        BBox box;
        for (const PcbPad* pad : padsByNet[code]) {
            std::vector<uint32_t> terminals = m_grid.TerminalCells(*pad);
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
            if (!terminals.empty() && IsHemmedIn(code, terminals)) {
                if (!copper) copper = std::make_unique<CopperIndex>(m_board);
                const size_t before = job.escapes.size();
                AddEscapes(*pad, *copper, job, terminals);
                if (job.escapes.size() > before) ++escaped;
            }
            job.terminals.push_back(std::move(terminals));
            job.padCenters.push_back(pad->pos);
            box.Expand(pad->pos);
        }
        job.span = box.Width() + box.Height();
        m_jobs.push_back(std::move(job));
    }
    if (escaped > 0) Report("Added off-grid escapes for " + std::to_string(escaped) + " hemmed-in pads.");

    // Short nets first: they have the fewest alternatives.
    std::stable_sort(m_jobs.begin(), m_jobs.end(),
                     [](const NetJob& a, const NetJob& b) { return a.span < b.span; });
}

bool GridRouter::IsHemmedIn(int net, const std::vector<uint32_t>& cells) const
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
                if (m_grid.TrackPassable(net, n) && seen.insert(n).second) frontier.push_back(n);
            }
        }
    }
    return true;
}

void GridRouter::AddEscapes(const PcbPad& pad, const CopperIndex& copper, NetJob& job,
                            std::vector<uint32_t>& terminals)
{
    const double pitch = m_grid.Pitch();
    const double halfWidth = m_settings.track_width * 0.5;
    const double required = m_settings.clearance + 1e-3;
    const double search = m_settings.clearance + m_settings.track_width;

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
                if (!m_grid.TrackPassable(job.code, cell) || m_grid.PadNet()[cell] == job.code) continue;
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

void GridRouter::RouteNet(NetJob& job, bool strict)
{
    job.paths.clear();
    job.usedStubs.clear();
    const size_t n = job.terminals.size();
    if (n < 2) {
        job.complete = true;
        return;
    }

    SearchCosts costs;
    costs.usage = m_usage.data();
    costs.viaUsage = m_viaUsage.data();
    costs.history = m_history.data();
    costs.presentFactor = m_presentFactor;
    costs.strict = strict;

    // Pads with no usable cell (e.g. only on disabled layers) can never connect.
    std::vector<char> connected(n, 0), failed(n, 0);
    for (size_t i = 0; i < n; ++i) failed[i] = job.terminals[i].empty() ? 1 : 0;

    const size_t root = std::find(failed.begin(), failed.end(), 0) - failed.begin();
    if (root == n) {
        job.complete = false;
        return;
    }
    connected[root] = 1;
    std::vector<uint32_t> tree = job.terminals[root];

    std::vector<uint32_t> path;
    while (true) {
        // Nearest unconnected pad to any connected pad.
        size_t next = n;
        double best = std::numeric_limits<double>::infinity();
        for (size_t j = 0; j < n; ++j) {
            if (connected[j] || failed[j]) continue;
            for (size_t i = 0; i < n; ++i) {
                if (!connected[i]) continue;
                const double d = Distance(job.padCenters[i], job.padCenters[j]);
                if (d < best) { best = d; next = j; }
            }
        }
        if (next == n) break;

        if (!m_search->FindPath(job.code, tree, job.terminals[next], costs, path)) {
            failed[next] = 1;
            continue;
        }
        tree.insert(tree.end(), path.begin(), path.end());
        tree.insert(tree.end(), job.terminals[next].begin(), job.terminals[next].end());
        connected[next] = 1;
        // Paths that start or end on an escape cell need that pad's stub.
        UseStubAt(job, path.front());
        UseStubAt(job, path.back());
        if (path.size() > 1) job.paths.push_back(path);
    }

    job.complete = std::all_of(connected.begin(), connected.end(), [](char c) { return c != 0; });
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
    if (++m_haloGeneration == 0) {
        std::fill(m_haloStamp.begin(), m_haloStamp.end(), 0);
        m_haloGeneration = 1;
    }
    const uint32_t gen = m_haloGeneration;
    const int nx = m_grid.Width(), ny = m_grid.Height(), nl = m_grid.Layers();

    auto claimDisk = [&](int x, int y, int layer, const std::vector<std::pair<int, int>>& disk) {
        for (const auto& [dx, dy] : disk) {
            const int cx = x + dx, cy = y + dy;
            if (cx < 0 || cy < 0 || cx >= nx || cy >= ny) continue;
            const uint32_t cell = m_grid.Index(cx, cy, layer);
            if (m_haloStamp[cell] == gen) continue;
            m_haloStamp[cell] = gen;
            job.halo.push_back(cell);
            if (m_usage[cell] < std::numeric_limits<uint16_t>::max()) ++m_usage[cell];
        }
    };
    auto claimViaDisk = [&](int x, int y, const std::vector<std::pair<int, int>>& disk) {
        for (const auto& [dx, dy] : disk) {
            const int cx = x + dx, cy = y + dy;
            if (cx < 0 || cy < 0 || cx >= nx || cy >= ny) continue;
            const uint32_t cell = m_grid.PlanarIndex(cx, cy);
            if (m_planarStamp[cell] == gen) continue;
            m_planarStamp[cell] = gen;
            job.viaHalo.push_back(cell);
            if (m_viaUsage[cell] < std::numeric_limits<uint16_t>::max()) ++m_viaUsage[cell];
        }
    };

    for (const auto& path : job.paths) {
        for (size_t i = 0; i < path.size(); ++i) {
            const int x = m_grid.XOf(path[i]), y = m_grid.YOf(path[i]);
            if (IsViaCell(path, i)) {
                for (int l = 0; l < nl; ++l) claimDisk(x, y, l, m_viaHalo);
                claimViaDisk(x, y, m_viaViaBlock);
            } else {
                claimDisk(x, y, m_grid.LayerOf(path[i]), m_trackHalo);
                claimViaDisk(x, y, m_trackViaBlock);
            }
        }
    }
    for (const auto& stub : job.usedStubs) {
        for (uint32_t cell : stub.cells) {
            const int x = m_grid.XOf(cell), y = m_grid.YOf(cell);
            claimDisk(x, y, stub.layer, m_trackHalo);
            claimViaDisk(x, y, m_trackViaBlock);
        }
    }
}

void GridRouter::RipUp(NetJob& job)
{
    for (uint32_t cell : job.halo) {
        if (m_usage[cell] > 0) --m_usage[cell];
    }
    for (uint32_t cell : job.viaHalo) {
        if (m_viaUsage[cell] > 0) --m_viaUsage[cell];
    }
    job.halo.clear();
    job.viaHalo.clear();
    job.usedStubs.clear();
    job.paths.clear();
    job.complete = false;
}

std::vector<uint32_t> GridRouter::ConflictCells(const NetJob& job) const
{
    // A net's own keep-outs cover its own path, so a count >= 2 means
    // another net's keep-out reaches this track cell or via site.
    std::vector<uint32_t> cells;
    for (const auto& path : job.paths) {
        for (size_t i = 0; i < path.size(); ++i) {
            const bool contested = IsViaCell(path, i)
                ? m_viaUsage[m_grid.PlanarIndex(m_grid.XOf(path[i]), m_grid.YOf(path[i]))] >= 2
                : m_usage[path[i]] >= 2;
            if (contested) cells.push_back(path[i]);
        }
    }
    for (const auto& stub : job.usedStubs) {
        for (uint32_t cell : stub.cells) {
            if (m_usage[cell] >= 2) cells.push_back(cell);
        }
    }
    return cells;
}

void GridRouter::Emit(const NetJob& job, RoutingResult& result)
{
    const double w = m_settings.track_width;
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
        v.diameter = m_settings.via_diameter;
        v.drill = m_settings.via_drill;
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
