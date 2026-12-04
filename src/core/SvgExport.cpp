#include "core/SvgExport.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <sstream>

namespace {

// Copper colours, top layer first; inner layers cycle through the middle entries.
const char* LayerColour(int layer, int layerCount)
{
    static const char* inner[] = {"#e8a33d", "#4caf50", "#ab47bc", "#26a69a", "#8d6e63", "#ec407a"};
    if (layer == 0) return "#e53935";              // F.Cu
    if (layer == layerCount - 1) return "#3f7bf0"; // B.Cu
    return inner[(layer - 1) % 6];
}

std::string Escape(const std::string& text)
{
    std::string out;
    for (char c : text) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            default: out += c;
        }
    }
    return out;
}

// Height of the header strip, in pixels.
constexpr double kHeaderPx = 100.0;

BBox DrawingBounds(const PcbData& board, int widthPx)
{
    BBox box = board.GetOutlineBoundingBox();
    if (!box.IsValid()) box = board.GetBoundingBox();
    if (!box.IsValid()) box.Expand(Vec2{0, 0}, 10.0);
    box.Inflate(std::max(box.Width(), box.Height()) * 0.03 + 1.0);
    // Reserve a strip above the board for the title, subtitle and legend.
    box.minY -= kHeaderPx * box.Width() / widthPx;
    return box;
}

class Writer {
public:
    explicit Writer(std::ostringstream& out) : m_out(out) { m_out.precision(4); m_out << std::fixed; }

    void Polygon(const std::vector<Vec2>& pts, const char* fill, double opacity)
    {
        if (pts.size() < 3) return;
        m_out << "<polygon points=\"";
        for (const Vec2& p : pts) m_out << p.x << ',' << p.y << ' ';
        m_out << "\" fill=\"" << fill << "\" fill-opacity=\"" << opacity << "\"/>\n";
    }

private:
    std::ostringstream& m_out;
};

/** Minimum spanning tree over the pad centres of one net (Prim, O(n^2)). */
std::vector<std::pair<Vec2, Vec2>> Ratsnest(const std::vector<Vec2>& pts)
{
    std::vector<std::pair<Vec2, Vec2>> edges;
    const size_t n = pts.size();
    if (n < 2) return edges;
    std::vector<char> in(n, 0);
    std::vector<double> best(n, std::numeric_limits<double>::infinity());
    std::vector<size_t> from(n, 0);
    in[0] = 1;
    for (size_t i = 1; i < n; ++i) { best[i] = Distance(pts[0], pts[i]); from[i] = 0; }
    for (size_t k = 1; k < n; ++k) {
        size_t next = n;
        for (size_t i = 0; i < n; ++i) {
            if (!in[i] && (next == n || best[i] < best[next])) next = i;
        }
        in[next] = 1;
        edges.emplace_back(pts[from[next]], pts[next]);
        for (size_t i = 0; i < n; ++i) {
            const double d = Distance(pts[next], pts[i]);
            if (!in[i] && d < best[i]) { best[i] = d; from[i] = next; }
        }
    }
    return edges;
}

} // namespace

void SvgPixelSize(const PcbData& board, const SvgOptions& options, int& width, int& height)
{
    const BBox box = DrawingBounds(board, options.widthPx);
    width = options.widthPx;
    height = static_cast<int>(std::lround(options.widthPx * box.Height() / box.Width()));
}

std::string BoardToSvg(const PcbData& board, const SvgOptions& options)
{
    const BBox box = DrawingBounds(board, options.widthPx);
    int widthPx = 0, heightPx = 0;
    SvgPixelSize(board, options, widthPx, heightPx);
    const double mmPerPx = box.Width() / widthPx;
    const int layers = board.GetCopperLayerCount();

    std::ostringstream out;
    out.precision(4);
    out << std::fixed;
    out << "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"" << widthPx << "\" height=\"" << heightPx
        << "\" viewBox=\"" << box.minX << ' ' << box.minY << ' ' << box.Width() << ' ' << box.Height() << "\">\n";
    out << "<rect x=\"" << box.minX << "\" y=\"" << box.minY << "\" width=\"" << box.Width() << "\" height=\""
        << box.Height() << "\" fill=\"#0f1419\"/>\n";
    Writer w(out);

    // Zones (outlines only: pours are refilled around tracks).
    for (const auto& zone : board.GetZones()) {
        if (zone.outline.size() < 3) continue;
        out << "<polygon points=\"";
        for (const Vec2& p : zone.outline) out << p.x << ',' << p.y << ' ';
        out << "\" fill=\"" << (zone.isKeepout ? "#ff5252" : "#607d8b") << "\" fill-opacity=\"0.08\" stroke=\""
            << (zone.isKeepout ? "#ff5252" : "#607d8b") << "\" stroke-width=\"" << 1.5 * mmPerPx
            << "\" stroke-dasharray=\"" << 6 * mmPerPx << "\"/>\n";
    }

    // Tracks, bottom layer first so the top layer ends up on top.
    for (int layer = layers - 1; layer >= 0; --layer) {
        out << "<g stroke-linecap=\"round\" fill=\"none\">\n";
        for (const auto& t : board.GetTracks()) {
            if (t.layer != layer) continue;
            const bool dim = options.dimExistingCopper && !t.autorouted;
            out << "<line x1=\"" << t.start.x << "\" y1=\"" << t.start.y << "\" x2=\"" << t.end.x << "\" y2=\""
                << t.end.y << "\" stroke=\"" << (dim ? "#5f6b73" : LayerColour(layer, layers))
                << "\" stroke-opacity=\"" << (dim ? 0.55 : 0.85) << "\" stroke-width=\"" << t.width << "\"/>\n";
        }
        out << "</g>\n";
    }

    // Pads: copper gold, top-side pads slightly brighter; drilled holes dark.
    for (const auto& pad : board.GetPads()) {
        if (pad.type == PadType::NpThroughHole) continue;
        const bool top = IsOnLayer(pad.layers, 0);
        w.Polygon(pad.GetPolygon(), top ? "#d4a73c" : "#a8863a", 0.95);
    }
    for (const auto& pad : board.GetPads()) {
        if (!pad.HasHole()) continue;
        out << "<circle cx=\"" << pad.pos.x << "\" cy=\"" << pad.pos.y << "\" r=\""
            << std::min(pad.drill.x, pad.drill.y) * 0.5 << "\" fill=\"#0f1419\" stroke=\"#9e9e9e\" stroke-width=\""
            << mmPerPx << "\"/>\n";
    }

    // Vias.
    for (const auto& v : board.GetVias()) {
        const bool dim = options.dimExistingCopper && !v.autorouted;
        out << "<circle cx=\"" << v.pos.x << "\" cy=\"" << v.pos.y << "\" r=\"" << v.diameter * 0.5 << "\" fill=\""
            << (dim ? "#6d7a82" : "#e0e0e0") << "\"/>\n";
        out << "<circle cx=\"" << v.pos.x << "\" cy=\"" << v.pos.y << "\" r=\"" << v.drill * 0.5
            << "\" fill=\"#0f1419\"/>\n";
    }

    // Board outline.
    for (const auto& e : board.GetOutline()) {
        out << "<line x1=\"" << e.start.x << "\" y1=\"" << e.start.y << "\" x2=\"" << e.end.x << "\" y2=\"" << e.end.y
            << "\" stroke=\"#f2e94e\" stroke-width=\"" << std::max(e.width, 2 * mmPerPx)
            << "\" stroke-linecap=\"round\"/>\n";
    }

    // Ratsnest of unrouted nets.
    if (!options.ratsnestNets.empty()) {
        std::map<int, std::vector<Vec2>> padsByNet;
        for (const auto& pad : board.GetPads()) padsByNet[pad.netCode].push_back(pad.pos);
        out << "<g stroke=\"#ffffff\" stroke-opacity=\"0.85\" stroke-width=\"" << 1.5 * mmPerPx
            << "\" stroke-dasharray=\"" << 4 * mmPerPx << ',' << 3 * mmPerPx << "\">\n";
        for (int net : options.ratsnestNets) {
            for (const auto& [a, b] : Ratsnest(padsByNet[net])) {
                out << "<line x1=\"" << a.x << "\" y1=\"" << a.y << "\" x2=\"" << b.x << "\" y2=\"" << b.y << "\"/>\n";
            }
        }
        out << "</g>\n";
    }

    // Header and layer legend, sized in pixels.
    const double line = 18 * mmPerPx;
    double y = box.minY + 26 * mmPerPx;
    const double x = box.minX + 14 * mmPerPx;
    out << "<g font-family=\"Segoe UI, Helvetica, Arial, sans-serif\" fill=\"#eceff1\">\n";
    if (!options.title.empty()) {
        out << "<text x=\"" << x << "\" y=\"" << y << "\" font-size=\"" << 20 * mmPerPx << "\" font-weight=\"600\">"
            << Escape(options.title) << "</text>\n";
        y += line * 1.3;
    }
    for (const auto& text : options.subtitle) {
        out << "<text x=\"" << x << "\" y=\"" << y << "\" font-size=\"" << 13 * mmPerPx << "\" fill=\"#b0bec5\">"
            << Escape(text) << "</text>\n";
        y += line;
    }
    double lx = x;
    y += line * 0.3;
    for (int layer = 0; layer < layers; ++layer) {
        out << "<rect x=\"" << lx << "\" y=\"" << y - 10 * mmPerPx << "\" width=\"" << 12 * mmPerPx << "\" height=\""
            << 12 * mmPerPx << "\" fill=\"" << LayerColour(layer, layers) << "\"/>\n";
        out << "<text x=\"" << lx + 16 * mmPerPx << "\" y=\"" << y << "\" font-size=\"" << 12 * mmPerPx << "\">"
            << Escape(board.GetCopperLayerNames()[layer]) << "</text>\n";
        lx += (24 + 8 * board.GetCopperLayerNames()[layer].size()) * mmPerPx;
    }
    if (options.dimExistingCopper) {
        out << "<rect x=\"" << lx << "\" y=\"" << y - 10 * mmPerPx << "\" width=\"" << 12 * mmPerPx << "\" height=\""
            << 12 * mmPerPx << "\" fill=\"#5f6b73\"/>\n";
        out << "<text x=\"" << lx + 16 * mmPerPx << "\" y=\"" << y << "\" font-size=\"" << 12 * mmPerPx
            << "\">kept (not rerouted)</text>\n";
        lx += 150 * mmPerPx;
    }
    if (!options.ratsnestNets.empty()) {
        out << "<line x1=\"" << lx << "\" y1=\"" << y - 4 * mmPerPx << "\" x2=\"" << lx + 14 * mmPerPx << "\" y2=\""
            << y - 4 * mmPerPx << "\" stroke=\"#ffffff\" stroke-width=\"" << 1.5 * mmPerPx << "\" stroke-dasharray=\""
            << 4 * mmPerPx << ',' << 3 * mmPerPx << "\"/>\n";
        out << "<text x=\"" << lx + 18 * mmPerPx << "\" y=\"" << y << "\" font-size=\"" << 12 * mmPerPx
            << "\">unrouted</text>\n";
    }
    out << "</g>\n</svg>\n";
    return out.str();
}

bool WriteBoardSvg(const PcbData& board, const std::string& utf8Path, const SvgOptions& options)
{
    std::ofstream file(std::filesystem::u8path(utf8Path), std::ios::binary);
    if (!file) return false;
    file << BoardToSvg(board, options);
    return static_cast<bool>(file);
}
