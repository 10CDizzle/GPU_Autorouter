#include "core/PcbWriter.h"
#include "kicad/SexpParser.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <stdexcept>

namespace fs = std::filesystem;

namespace {

/** How this file writes items. */
struct Dialect {
    bool netNames = false;     // KiCad 10: (net "GND") - no net table
    bool quoteLayers = false;  // KiCad 6+: (layer "F.Cu")
    enum class Id { None, Tstamp, Uuid } id = Id::None;
    std::string indent = "  ";
};

/** Millimetres, locale-independent, without trailing zeros. */
std::string Mm(double v)
{
    char buffer[64];
    auto [end, ec] = std::to_chars(buffer, buffer + sizeof(buffer), v, std::chars_format::fixed, 6);
    std::string s(buffer, ec == std::errc() ? end : buffer);
    if (s.find('.') != std::string::npos) {
        while (!s.empty() && s.back() == '0') s.pop_back();
        if (!s.empty() && s.back() == '.') s.pop_back();
    }
    if (s == "-0") s = "0";
    return s;
}

std::string Quote(const std::string& s)
{
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    return out + "\"";
}

std::string NewUuid(std::mt19937_64& rng)
{
    std::uniform_int_distribution<uint64_t> dist;
    uint64_t hi = dist(rng), lo = dist(rng);
    hi = (hi & ~0xF000ull) | 0x4000ull;                  // version 4
    lo = (lo & ~(3ull << 62)) | (2ull << 62);            // variant 10
    char buffer[40];
    std::snprintf(buffer, sizeof(buffer), "%08x-%04x-%04x-%04x-%012llx", static_cast<unsigned>(hi >> 32),
                  static_cast<unsigned>((hi >> 16) & 0xFFFF), static_cast<unsigned>(hi & 0xFFFF),
                  static_cast<unsigned>(lo >> 48), static_cast<unsigned long long>(lo & 0xFFFFFFFFFFFFull));
    return buffer;
}

Dialect DetectDialect(const SexpNode& root, const std::string& text)
{
    Dialect d;
    long version = 0;
    if (const SexpNode* v = root.find("version")) {
        if (const std::string* a = v->atomAt(1)) version = std::strtol(a->c_str(), nullptr, 10);
    }
    // A net table means items refer to nets by code.
    bool netTable = false;
    for (const SexpNode& child : root.getList()) {
        if (child.head() == "net" && child.atomAt(1) && !child.atomAt(1)->empty() &&
            std::isdigit(static_cast<unsigned char>((*child.atomAt(1))[0]))) {
            netTable = true;
            break;
        }
    }
    d.netNames = !netTable && version >= 20250000;
    // Quoting: copy what the file does, else go by version (KiCad 6 quotes).
    const size_t layer = text.find("(layer ");
    d.quoteLayers = layer != std::string::npos ? text[layer + 7] == '"' : version >= 20210000;
    d.id = version >= 20231007 ? Dialect::Id::Uuid : version >= 20200000 ? Dialect::Id::Tstamp : Dialect::Id::None;
    // Indent like the file's top-level items.
    if (root.getList().size() > 1) {
        const size_t begin = root.getList()[1].begin;
        size_t lineStart = text.rfind('\n', begin);
        lineStart = lineStart == std::string::npos ? 0 : lineStart + 1;
        const std::string indent = text.substr(lineStart, begin - lineStart);
        if (!indent.empty() && indent.find_first_not_of(" \t") == std::string::npos) d.indent = indent;
    }
    return d;
}

} // namespace

bool WriteRoutedKicadPcb(const std::string& sourceText, const PcbData& board, std::string& out, std::string& error)
{
    SexpNode root;
    try {
        root = SexpParser::parse(sourceText);
    } catch (const std::exception& e) {
        error = e.what();
        return false;
    }
    if (!root.isList() || root.head() != "kicad_pcb") {
        error = "not a KiCad board file";
        return false;
    }
    const Dialect dialect = DetectDialect(root, sourceText);
    const std::vector<int>& rerouted = board.GetReroutedNets();
    auto isRerouted = [&](int code) { return std::binary_search(rerouted.begin(), rerouted.end(), code); };
    auto netOf = [&](const SexpNode& item) -> int {
        const SexpNode* net = item.find("net");
        const std::string* ref = net ? net->atomAt(1) : nullptr;
        if (!ref) return kNoNet;
        if (!ref->empty() && std::isdigit(static_cast<unsigned char>((*ref)[0])) && !dialect.netNames) {
            return static_cast<int>(std::strtol(ref->c_str(), nullptr, 10));
        }
        return board.FindNetCode(*ref);
    };

    // Cut out the replaced routing: whole lines, so the file stays tidy.
    std::vector<std::pair<size_t, size_t>> cuts;
    for (const SexpNode& item : root.getList()) {
        const std::string& head = item.head();
        bool cut = false;
        if (head == "segment" || head == "arc" || head == "via") {
            cut = isRerouted(netOf(item));
        } else if (head == "zone") {
            const SexpNode* attr = item.find("attr");
            cut = attr && attr->find("teardrop") && isRerouted(netOf(item));
        }
        if (!cut) continue;
        size_t b = item.begin, e = item.end;
        while (b > 0 && (sourceText[b - 1] == ' ' || sourceText[b - 1] == '\t')) --b;
        while (e < sourceText.size() && (sourceText[e] == ' ' || sourceText[e] == '\t')) ++e;
        if (e < sourceText.size() && sourceText[e] == '\r') ++e;
        if (e < sourceText.size() && sourceText[e] == '\n') ++e;
        cuts.emplace_back(b, e);
    }

    // The new routing, in the file's dialect.
    std::mt19937_64 rng(std::random_device{}());
    const auto& layerNames = board.GetCopperLayerNames();
    auto layer = [&](int l) { return dialect.quoteLayers ? Quote(layerNames[l]) : layerNames[l]; };
    auto net = [&](int code) {
        return dialect.netNames ? "(net " + Quote(board.GetNetName(code)) + ")" : "(net " + std::to_string(code) + ")";
    };
    auto id = [&]() -> std::string {
        switch (dialect.id) {
        case Dialect::Id::Uuid: return " (uuid " + Quote(NewUuid(rng)) + ")";
        case Dialect::Id::Tstamp: return " (tstamp " + NewUuid(rng) + ")";
        default: return "";
        }
    };
    std::ostringstream added;
    for (const PcbTrack& t : board.GetTracks()) {
        if (!t.autorouted) continue;
        added << dialect.indent << "(segment (start " << Mm(t.start.x) << " " << Mm(t.start.y) << ") (end "
              << Mm(t.end.x) << " " << Mm(t.end.y) << ") (width " << Mm(t.width) << ") (layer " << layer(t.layer)
              << ") " << net(t.netCode) << id() << ")\n";
    }
    for (const PcbVia& v : board.GetVias()) {
        if (!v.autorouted) continue;
        added << dialect.indent << "(via (at " << Mm(v.pos.x) << " " << Mm(v.pos.y) << ") (size "
              << Mm(v.diameter) << ") (drill " << Mm(v.drill) << ") (layers " << layer(v.startLayer) << " "
              << layer(v.endLayer) << ") " << net(v.netCode) << id() << ")\n";
    }

    // Assemble: the source minus the cuts, new items before the final ')'.
    std::sort(cuts.begin(), cuts.end());
    const size_t closing = root.end - 1; // the root's ')'
    out.clear();
    out.reserve(sourceText.size() + added.str().size());
    size_t pos = 0;
    for (const auto& [b, e] : cuts) {
        if (b < pos) continue; // nested or overlapping (should not happen)
        out.append(sourceText, pos, b - pos);
        pos = e;
    }
    out.append(sourceText, pos, closing - pos);
    if (!out.empty() && out.back() != '\n') out += '\n';
    out += added.str();
    out.append(sourceText, closing, std::string::npos);
    return true;
}

bool SaveRoutedKicadPcb(const std::string& sourcePath, const PcbData& board, const std::string& destPath,
                        std::string& error)
{
    const fs::path source = fs::u8path(sourcePath), dest = fs::u8path(destPath);
    std::ifstream in(source, std::ios::binary);
    if (!in) {
        error = "cannot read " + sourcePath;
        return false;
    }
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::string out;
    if (!WriteRoutedKicadPcb(text, board, out, error)) return false;
    {
        std::ofstream file(dest, std::ios::binary | std::ios::trunc);
        if (!file || !file.write(out.data(), static_cast<std::streamsize>(out.size()))) {
            error = "cannot write " + destPath;
            return false;
        }
    }
    // KiCad 6+ keeps net classes and design rules in the project file.
    std::error_code ec;
    fs::path project = source, destProject = dest;
    project.replace_extension(".kicad_pro");
    destProject.replace_extension(".kicad_pro");
    if (fs::exists(project, ec) && !fs::exists(destProject, ec)) {
        fs::copy_file(project, destProject, ec);
        if (ec) {
            error = "board written, but the project file could not be copied: " + ec.message();
            return false;
        }
    }
    return true;
}
