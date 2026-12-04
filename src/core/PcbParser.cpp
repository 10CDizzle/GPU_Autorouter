#include "core/PcbParser.h"
#include "core/Json.h"
#include "core/PcbData.h"
#include "kicad/KicadPcb.h"
#include "kicad/Sexp.h"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <unordered_map>
#include <sstream>

namespace {

// --- Number helpers (locale-independent, never throw) ----------------------

std::optional<double> toDouble(const std::string* s)
{
    if (!s || s->empty()) return std::nullopt;
    double value = 0.0;
    const char* first = s->data();
    const char* last = first + s->size();
    if (*first == '+') ++first; // from_chars rejects a leading '+'
    auto [ptr, ec] = std::from_chars(first, last, value);
    if (ec != std::errc() || ptr != last) return std::nullopt;
    return value;
}

std::optional<int> toInt(const std::string* s)
{
    if (!s || s->empty()) return std::nullopt;
    int value = 0;
    auto [ptr, ec] = std::from_chars(s->data(), s->data() + s->size(), value);
    if (ec != std::errc() || ptr != s->data() + s->size()) return std::nullopt;
    return value;
}

/** Reads (key x y ...) into a point. */
std::optional<Vec2> readXY(const SexpNode* node)
{
    if (!node) return std::nullopt;
    auto x = toDouble(node->atomAt(1));
    auto y = toDouble(node->atomAt(2));
    if (!x || !y) return std::nullopt;
    return Vec2{*x, *y};
}

std::optional<Vec2> readXY(const SexpNode& parent, const char* key)
{
    return readXY(parent.find(key));
}

/** Reads (key value) as a double. */
std::optional<double> readScalar(const SexpNode& parent, const char* key)
{
    const SexpNode* node = parent.find(key);
    return node ? toDouble(node->atomAt(1)) : std::nullopt;
}

/** Line width: KiCad <= 6 writes (width w), KiCad 7+ writes (stroke (width w) ...). */
double readStrokeWidth(const SexpNode& node, double fallback = 0.1)
{
    if (auto w = readScalar(node, "width")) return *w;
    if (const SexpNode* stroke = node.find("stroke")) {
        if (auto w = readScalar(*stroke, "width")) return *w;
    }
    return fallback;
}

/** Layer name from (layer NAME). */
std::string readLayerName(const SexpNode& node)
{
    const SexpNode* layer = node.find("layer");
    const std::string* name = layer ? layer->atomAt(1) : nullptr;
    return name ? *name : std::string();
}

/** Rigid transform from footprint-local to board coordinates. */
struct Transform {
    Vec2 origin;
    double rotation = 0.0;
    Vec2 Apply(Vec2 p) const { return origin + RotateKicad(p, rotation); }
};

// --- Parser state ------------------------------------------------------------

class BoardReader {
public:
    explicit BoardReader(PcbData& out) : m_out(out) {}

    void Read(const SexpNode& root)
    {
        // Declarations first so items can refer to layers and nets regardless
        // of where they appear in the file.
        for (const auto& child : root.getList()) {
            if (child.head() == "layers") ReadLayerTable(child);
        }
        for (const auto& child : root.getList()) {
            if (child.head() == "net") ReadNetDeclaration(child);
            else if (child.head() == "net_class") ReadNetClass(child);
        }

        const Transform identity;
        for (const auto& child : root.getList()) {
            const std::string& h = child.head();
            if (h == "footprint" || h == "module") ReadFootprint(child);
            else if (h == "segment") ReadSegment(child);
            else if (h == "arc") ReadArcTrack(child);
            else if (h == "via") ReadVia(child);
            else if (h == "zone") ReadZone(child);
            else if (h.rfind("gr_", 0) == 0) ReadOutlineGraphic(child, h.substr(3), identity);
        }
    }

private:
    // (layers (0 "F.Cu" signal) (1 "In1.Cu" signal) ... (31 "B.Cu" signal) (44 "Edge.Cuts" user) ...)
    void ReadLayerTable(const SexpNode& node)
    {
        std::vector<std::string> inner;
        bool hasFront = false, hasBack = false;
        for (const auto& entry : node.getList()) {
            const std::string* name = entry.atomAt(1);
            if (!entry.isList() || !name) continue;
            if (*name == "F.Cu") hasFront = true;
            else if (*name == "B.Cu") hasBack = true;
            else if (name->size() > 5 && name->rfind("In", 0) == 0 &&
                     name->compare(name->size() - 3, 3, ".Cu") == 0) inner.push_back(*name);
        }
        // Order inner layers numerically: In2.Cu before In10.Cu.
        std::sort(inner.begin(), inner.end(), [](const std::string& a, const std::string& b) {
            return std::atoi(a.c_str() + 2) < std::atoi(b.c_str() + 2);
        });
        std::vector<std::string> layers;
        if (hasFront) layers.push_back("F.Cu");
        layers.insert(layers.end(), inner.begin(), inner.end());
        if (hasBack) layers.push_back("B.Cu");
        if (!layers.empty()) m_out.SetCopperLayers(layers);
    }

    // (net 3 "GND") at board level.
    void ReadNetDeclaration(const SexpNode& node)
    {
        auto code = toInt(node.atomAt(1));
        if (!code) return;
        const std::string* name = node.atomAt(2);
        m_out.AddNet(*code, name ? *name : std::string());
    }

    // KiCad 4/5: (net_class NAME "desc" (clearance c) (trace_width w) (via_dia d) (via_drill h)
    //                       (add_net A) (add_net B) ...)
    void ReadNetClass(const SexpNode& node)
    {
        const std::string* name = node.atomAt(1);
        if (!name) return;
        NetClass netClass;
        netClass.name = *name;
        netClass.rules = m_out.GetDesignRules(); // unspecified values follow Default
        if (auto v = readScalar(node, "clearance")) netClass.rules.clearance = *v;
        if (auto v = readScalar(node, "trace_width")) netClass.rules.trackWidth = *v;
        if (auto v = readScalar(node, "via_dia")) netClass.rules.viaDiameter = *v;
        if (auto v = readScalar(node, "via_drill")) netClass.rules.viaDrill = *v;
        netClass.rules.source = "net_class " + *name;
        const int index = m_out.AddNetClass(netClass);
        for (const SexpNode* add : node.findAll("add_net")) {
            const int code = add->atomAt(1) ? m_out.FindNetCode(*add->atomAt(1)) : -1;
            if (code >= 0) m_out.AssignNetClass(code, index);
        }
    }

    // Net reference on an item: (net 3), (net 3 "GND"), or by name (net "GND").
    // KiCad 10 drops the board-level net table and names nets on each item:
    // such nets get codes in order of first appearance.
    int ReadNetRef(const SexpNode& node)
    {
        const SexpNode* net = node.find("net");
        if (!net) return kNoNet;
        if (auto code = toInt(net->atomAt(1))) return *code;
        const std::string* name = net->atomAt(1);
        if (!name || name->empty()) return kNoNet;
        const int code = m_out.FindNetCode(*name);
        if (code >= 0) return code;
        int next = 1;
        for (const auto& declared : m_out.GetNets()) next = std::max(next, declared.code + 1);
        m_out.AddNet(next, *name);
        return next;
    }

    /** Copper mask from layer names; understands "*.Cu" and "F&B.Cu". */
    LayerMask CopperMaskFromNames(const SexpNode& node) const
    {
        LayerMask mask = 0;
        for (size_t i = 1; i < node.size(); ++i) {
            const std::string* name = node.atomAt(i);
            if (!name) continue;
            if (*name == "*.Cu") {
                mask |= m_out.GetAllCopperLayers();
            } else if (*name == "F&B.Cu") {
                mask |= LayerBit(0) | LayerBit(m_out.GetCopperLayerCount() - 1);
            } else {
                const int layer = m_out.FindCopperLayer(*name);
                if (layer >= 0) mask |= LayerBit(layer);
            }
        }
        return mask;
    }

    /** Copper mask from (layer X) or (layers X Y ...). */
    LayerMask ReadCopperMask(const SexpNode& node) const
    {
        if (const SexpNode* layers = node.find("layers")) return CopperMaskFromNames(*layers);
        if (const SexpNode* layer = node.find("layer")) return CopperMaskFromNames(*layer);
        return 0;
    }

    void ReadFootprint(const SexpNode& fp)
    {
        Transform xf;
        if (const SexpNode* at = fp.find("at")) {
            if (auto p = readXY(at)) xf.origin = *p;
            if (auto r = toDouble(at->atomAt(3))) xf.rotation = *r;
        }

        std::string reference;
        for (const auto& child : fp.getList()) {
            const std::string& h = child.head();
            // KiCad <= 7: (fp_text reference "R1" ...); KiCad 8+: (property "Reference" "R1" ...)
            if ((h == "fp_text" && child.atomAt(1) && *child.atomAt(1) == "reference") ||
                (h == "property" && child.atomAt(1) && *child.atomAt(1) == "Reference")) {
                if (const std::string* ref = child.atomAt(2)) reference = *ref;
            }
        }

        for (const auto& child : fp.getList()) {
            const std::string& h = child.head();
            if (h == "pad") ReadPad(child, xf, reference);
            else if (h.rfind("fp_", 0) == 0) ReadOutlineGraphic(child, h.substr(3), xf);
        }
    }

    // (pad "1" smd roundrect (at x y [angle]) (size w h) (drill ...) (layers ...) (net ...) ...)
    void ReadPad(const SexpNode& node, const Transform& xf, const std::string& reference)
    {
        const std::string* number = node.atomAt(1);
        const std::string* type = node.atomAt(2);
        const std::string* shape = node.atomAt(3);
        const SexpNode* at = node.find("at");
        auto local = readXY(at);
        auto size = readXY(node, "size");
        if (!type || !shape || !local || !size) return;

        PcbPad pad;
        pad.footprintRef = reference;
        pad.number = number ? *number : std::string();

        if (*type == "smd") pad.type = PadType::Smd;
        else if (*type == "thru_hole") pad.type = PadType::ThroughHole;
        else if (*type == "np_thru_hole") pad.type = PadType::NpThroughHole;
        else if (*type == "connect") pad.type = PadType::Connect;
        else return;

        if (*shape == "circle") pad.shape = PadShape::Circle;
        else if (*shape == "rect") pad.shape = PadShape::Rect;
        else if (*shape == "oval") pad.shape = PadShape::Oval;
        else if (*shape == "roundrect") pad.shape = PadShape::RoundRect;
        else if (*shape == "trapezoid") pad.shape = PadShape::Trapezoid;
        else pad.shape = PadShape::Custom;

        // Position is footprint-relative; the stored angle is already absolute.
        pad.pos = xf.Apply(*local);
        pad.rotation = toDouble(at->atomAt(3)).value_or(0.0);
        pad.size = *size;
        if (auto ratio = readScalar(node, "roundrect_rratio")) pad.roundRectRatio = *ratio;

        // (drill d) | (drill oval w h) | (drill d (offset x y))
        if (const SexpNode* drill = node.find("drill")) {
            size_t i = 1;
            const bool oval = drill->atomAt(1) && *drill->atomAt(1) == "oval";
            if (oval) i = 2;
            auto w = toDouble(drill->atomAt(i));
            auto h = toDouble(drill->atomAt(i + 1));
            if (w) pad.drill = {*w, (oval && h) ? *h : *w};
        }

        pad.layers = ReadCopperMask(node);
        // A hole cuts every copper layer even when the pad has no copper.
        if (pad.HasHole() && pad.type != PadType::Smd && pad.type != PadType::Connect) {
            pad.layers |= m_out.GetAllCopperLayers();
        }
        // Paste- or mask-only apertures have no copper and nothing to route to.
        if (pad.layers == 0) return;
        pad.netCode = ReadNetRef(node);
        m_out.AddPad(pad);
    }

    // (segment (start x y) (end x y) (width w) (layer L) (net n))
    void ReadSegment(const SexpNode& node)
    {
        auto start = readXY(node, "start");
        auto end = readXY(node, "end");
        auto width = readScalar(node, "width");
        const int layer = m_out.FindCopperLayer(readLayerName(node));
        if (!start || !end || !width || layer < 0) return;
        m_out.AddTrack({*start, *end, *width, layer, ReadNetRef(node)});
    }

    // KiCad 6+ curved track: (arc (start) (mid) (end) (width) (layer) (net))
    void ReadArcTrack(const SexpNode& node)
    {
        auto start = readXY(node, "start");
        auto mid = readXY(node, "mid");
        auto end = readXY(node, "end");
        auto width = readScalar(node, "width");
        const int layer = m_out.FindCopperLayer(readLayerName(node));
        if (!start || !mid || !end || !width || layer < 0) return;
        const int net = ReadNetRef(node);
        const auto pts = TessellateArc3(*start, *mid, *end);
        for (size_t i = 1; i < pts.size(); ++i) {
            m_out.AddTrack({pts[i - 1], pts[i], *width, layer, net});
        }
    }

    // (via [blind|micro] (at x y) (size d) (drill d) (layers A B) (net n))
    void ReadVia(const SexpNode& node)
    {
        auto pos = readXY(node, "at");
        auto size = readScalar(node, "size");
        if (!pos || !size) return;

        PcbVia via;
        via.pos = *pos;
        via.diameter = *size;
        via.drill = readScalar(node, "drill").value_or(*size * 0.5);
        via.startLayer = 0;
        via.endLayer = m_out.GetCopperLayerCount() - 1;
        if (const SexpNode* layers = node.find("layers")) {
            const int a = m_out.FindCopperLayer(layers->atomAt(1) ? *layers->atomAt(1) : "");
            const int b = m_out.FindCopperLayer(layers->atomAt(2) ? *layers->atomAt(2) : "");
            if (a >= 0 && b >= 0) {
                via.startLayer = std::min(a, b);
                via.endLayer = std::max(a, b);
            }
        }
        via.netCode = ReadNetRef(node);
        m_out.AddVia(via);
    }

    void ReadZone(const SexpNode& node)
    {
        PcbZone zone;
        zone.netCode = ReadNetRef(node);
        zone.layers = ReadCopperMask(node);
        if (const SexpNode* keepout = node.find("keepout")) {
            zone.isKeepout = true;
            auto notAllowed = [&](const char* key) {
                const SexpNode* item = keepout->find(key);
                return item && item->atomAt(1) && *item->atomAt(1) == "not_allowed";
            };
            zone.keepoutTracks = notAllowed("tracks");
            zone.keepoutVias = notAllowed("vias");
        }

        // (connect_pads [mode] (clearance c)), (fill ... (thermal_gap g))
        if (const SexpNode* connect = node.find("connect_pads")) {
            if (auto c = readScalar(*connect, "clearance")) zone.clearance = *c;
        }
        if (auto t = readScalar(node, "min_thickness")) zone.minThickness = *t;

        const SexpNode* polygon = node.find("polygon");
        const SexpNode* pts = polygon ? polygon->find("pts") : nullptr;
        if (!pts) return;
        ReadPoints(*pts, Transform{}, zone.outline);

        // Teardrops are stored as zones: (attr (teardrop (type padvia))). They
        // belong to the old routing and are regenerated by KiCad: not pours.
        if (const SexpNode* attr = node.find("attr")) zone.isTeardrop = attr->find("teardrop") != nullptr;

        // The current fill: (filled_polygon [(layer L)] (pts ...)) per island.
        // KiCad 4/5 single-layer zones omit the layer: it is the zone's.
        if (!zone.isKeepout && !zone.isTeardrop) {
            int zoneLayer = -1;
            for (int l = 0; l < kMaxCopperLayers; ++l) {
                if (IsOnLayer(zone.layers, l)) {
                    zoneLayer = l;
                    break;
                }
            }
            for (const SexpNode* filled : node.findAll("filled_polygon")) {
                ZoneFill fill;
                fill.layer = filled->find("layer") ? m_out.FindCopperLayer(readLayerName(*filled)) : zoneLayer;
                const SexpNode* fillPts = filled->find("pts");
                if (fill.layer < 0 || !fillPts) continue;
                ReadPoints(*fillPts, Transform{}, fill.polygon);
                if (fill.polygon.size() < 3) continue;
                for (const Vec2& p : fill.polygon) fill.box.Expand(p);
                zone.fills.push_back(std::move(fill));
            }
        }
        if (zone.layers != 0 && zone.outline.size() >= 3) {
            m_out.AddZone(zone);
        }
    }

    /** Reads (pts (xy x y) ... [(arc (start) (mid) (end))]) as a polyline. */
    void ReadPoints(const SexpNode& pts, const Transform& xf, std::vector<Vec2>& out) const
    {
        for (const auto& item : pts.getList()) {
            if (item.head() == "xy") {
                if (auto p = readXY(&item)) out.push_back(xf.Apply(*p));
            } else if (item.head() == "arc") {
                auto s = readXY(item, "start");
                auto m = readXY(item, "mid");
                auto e = readXY(item, "end");
                if (s && m && e) {
                    for (const Vec2& p : TessellateArc3(*s, *m, *e)) out.push_back(xf.Apply(p));
                }
            }
        }
    }

    /**
     * Board outline pieces on Edge.Cuts. `kind` is the graphic type without its
     * gr_/fp_ prefix: line, arc, circle, rect or poly.
     */
    void ReadOutlineGraphic(const SexpNode& node, const std::string& kind, const Transform& xf)
    {
        if (readLayerName(node) != "Edge.Cuts") return;
        const double width = readStrokeWidth(node);

        std::vector<Vec2> pts; // local coordinates, polyline
        bool closed = false;
        if (kind == "line") {
            auto s = readXY(node, "start");
            auto e = readXY(node, "end");
            if (s && e) pts = {*s, *e};
        } else if (kind == "rect") {
            auto s = readXY(node, "start");
            auto e = readXY(node, "end");
            if (s && e) pts = {*s, {e->x, s->y}, *e, {s->x, e->y}};
            closed = true;
        } else if (kind == "circle") {
            auto c = readXY(node, "center");
            auto e = readXY(node, "end");
            if (c && e) pts = TessellateCircle(*c, Distance(*c, *e));
            closed = true;
        } else if (kind == "arc") {
            auto s = readXY(node, "start");
            auto e = readXY(node, "end");
            if (auto m = readXY(node, "mid")) {
                if (s && e) pts = TessellateArc3(*s, *m, *e);   // KiCad 6+
            } else if (auto angle = readScalar(node, "angle")) {
                if (s && e) pts = TessellateArc(*s, *e, *angle); // KiCad <= 5: start = centre
            }
        } else if (kind == "poly") {
            if (const SexpNode* p = node.find("pts")) ReadPoints(*p, Transform{}, pts);
            closed = true;
        }

        if (pts.size() < 2) return;
        if (closed) pts.push_back(pts.front());
        for (size_t i = 1; i < pts.size(); ++i) {
            m_out.AddOutlineEdge({xf.Apply(pts[i - 1]), xf.Apply(pts[i]), width});
        }
    }

    PcbData& m_out;
};

/** KiCad-style wildcard match ('*' and '?'), whole string, ASCII case-insensitive. */
bool WildcardMatch(const std::string& pattern, const std::string& text)
{
    auto lower = [](char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; };
    size_t p = 0, t = 0, star = std::string::npos, mark = 0;
    while (t < text.size()) {
        if (p < pattern.size() && (pattern[p] == '?' || lower(pattern[p]) == lower(text[t]))) {
            ++p;
            ++t;
        } else if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            mark = t;
        } else if (star != std::string::npos) {
            p = star + 1;
            t = ++mark;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') ++p;
    return p == pattern.size();
}

std::shared_ptr<PcbData> BuildBoard(const KicadPcb& file, bool loaded, std::string& error)
{
    if (!loaded) {
        error = file.getError();
        return nullptr;
    }
    if (file.getRootNode().head() != "kicad_pcb") {
        error = "Not a KiCad PCB file (missing kicad_pcb root)";
        return nullptr;
    }
    auto data = std::make_shared<PcbData>();
    BoardReader(*data).Read(file.getRootNode());
    error.clear();
    return data;
}

} // namespace

bool PcbParser::ApplyProjectFile(PcbData& board, const std::string& projectJson, const std::string& sourceName,
                                 std::string* error)
{
    JsonValue root;
    std::string parseError;
    if (!ParseJson(projectJson, root, parseError)) {
        if (error) *error = parseError;
        return false;
    }
    const JsonValue* settings = root.Find("net_settings");
    const JsonValue* classes = settings ? settings->Find("classes") : nullptr;
    if (!classes || !classes->IsArray()) return true; // nothing to apply

    // Classes. Values a class leaves out follow Default.
    std::vector<std::pair<int, std::string>> explicitNets; // (class, net name) from KiCad 6 "nets" lists
    const JsonValue* defaultClass = nullptr;
    for (const JsonValue& c : classes->array) {
        if (c.StringOr("name", "") == "Default") defaultClass = &c;
    }
    auto rulesFrom = [&](const JsonValue& c, const DesignRules& base) {
        DesignRules r = base;
        r.clearance = c.NumberOr("clearance", r.clearance);
        r.trackWidth = c.NumberOr("track_width", r.trackWidth);
        r.viaDiameter = c.NumberOr("via_diameter", r.viaDiameter);
        r.viaDrill = c.NumberOr("via_drill", r.viaDrill);
        r.source = sourceName;
        return r;
    };
    if (defaultClass) board.SetDesignRules(rulesFrom(*defaultClass, board.GetDesignRules()));
    for (const JsonValue& c : classes->array) {
        const std::string name = c.StringOr("name", "");
        if (name.empty()) continue;
        const int index = name == "Default" ? 0 : board.AddNetClass({name, rulesFrom(c, board.GetDesignRules())});
        if (const JsonValue* nets = c.Find("nets"); nets && nets->IsArray()) {
            for (const JsonValue& n : nets->array) {
                if (n.IsString()) explicitNets.emplace_back(index, n.string);
            }
        }
    }

    // Assignments: explicit ones first, then the first matching pattern.
    std::unordered_map<std::string, int> assigned;
    for (const auto& [index, name] : explicitNets) assigned.emplace(name, index);
    if (const JsonValue* map = settings->Find("netclass_assignments"); map && map->IsObject()) {
        for (const auto& [net, value] : map->object) {
            // KiCad 7: "net": "Class"; KiCad 8+: "net": ["Class", ...] (first wins).
            const JsonValue* first = value.IsArray() ? (value.array.empty() ? nullptr : &value.array[0]) : &value;
            if (!first || !first->IsString()) continue;
            const int index = board.FindNetClass(first->string);
            if (index >= 0) assigned.emplace(net, index);
        }
    }
    std::vector<std::pair<std::string, int>> patterns;
    if (const JsonValue* list = settings->Find("netclass_patterns"); list && list->IsArray()) {
        for (const JsonValue& entry : list->array) {
            const int index = board.FindNetClass(entry.StringOr("netclass", ""));
            const std::string pattern = entry.StringOr("pattern", "");
            if (index >= 0 && !pattern.empty()) patterns.emplace_back(pattern, index);
        }
    }
    for (const PcbNet& net : board.GetNets()) {
        if (net.code == kNoNet) continue;
        auto it = assigned.find(net.name);
        if (it != assigned.end()) {
            board.AssignNetClass(net.code, it->second);
            continue;
        }
        for (const auto& [pattern, index] : patterns) {
            if (WildcardMatch(pattern, net.name)) {
                board.AssignNetClass(net.code, index);
                break;
            }
        }
    }
    return true;
}

std::shared_ptr<PcbData> PcbParser::parseFile(const std::string& utf8Path)
{
    KicadPcb file;
    const bool loaded = file.loadFromFile(utf8Path);
    auto board = BuildBoard(file, loaded, m_lastError);
    if (board) {
        // KiCad 6+ projects keep the net classes next to the board.
        auto project = std::filesystem::u8path(utf8Path);
        project.replace_extension(".kicad_pro");
        std::ifstream in(project, std::ios::binary);
        if (in) {
            std::ostringstream text;
            text << in.rdbuf();
            std::string projectError;
            if (!ApplyProjectFile(*board, text.str(), project.filename().u8string(), &projectError)) {
                m_lastError = "Ignored " + project.filename().u8string() + ": " + projectError;
            }
        }
    }
    return board;
}

std::shared_ptr<PcbData> PcbParser::parseString(const std::string& contents)
{
    KicadPcb file;
    const bool loaded = file.loadFromString(contents);
    return BuildBoard(file, loaded, m_lastError);
}
