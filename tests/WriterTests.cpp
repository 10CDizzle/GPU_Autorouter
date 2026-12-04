// Writing routed boards back to .kicad_pcb: the result must re-read as the
// routed board, keep everything else of the original byte for byte, and use
// the file's own dialect.

#include "catch2/catch.hpp"
#include "TestBoards.h"
#include "core/AutorouterCore.h"
#include "core/BoardCheck.h"
#include "core/PcbParser.h"
#include "core/PcbWriter.h"
#include "kicad/SexpParser.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <tuple>

namespace {

std::string ReadFile(const std::string& utf8Path)
{
    std::ifstream in(std::filesystem::u8path(utf8Path), std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

using TrackKey = std::tuple<long long, long long, long long, long long, long long, int, std::string>;

/** Millimetres in 0.1 um steps: the file has 6 decimals, and grid coordinates can sit on half a um. */
long long Tenths(double mm) { return std::llround(mm * 10000.0); }

/** Tracks as order-free keys; nets by name so codes may differ between reads. */
std::vector<TrackKey> TrackKeys(const PcbData& board)
{
    std::vector<TrackKey> keys;
    for (const PcbTrack& t : board.GetTracks()) {
        // A segment is the same either way round.
        auto a = std::make_pair(Tenths(t.start.x), Tenths(t.start.y)), b = std::make_pair(Tenths(t.end.x), Tenths(t.end.y));
        if (b < a) std::swap(a, b);
        keys.emplace_back(a.first, a.second, b.first, b.second, Tenths(t.width), t.layer, board.GetNetName(t.netCode));
    }
    std::sort(keys.begin(), keys.end());
    return keys;
}

std::vector<std::tuple<long long, long long, long long, std::string>> ViaKeys(const PcbData& board)
{
    std::vector<std::tuple<long long, long long, long long, std::string>> keys;
    for (const PcbVia& v : board.GetVias()) {
        keys.emplace_back(Tenths(v.pos.x), Tenths(v.pos.y), Tenths(v.diameter), board.GetNetName(v.netCode));
    }
    std::sort(keys.begin(), keys.end());
    return keys;
}

/** Routes `text` (all routable nets, CPU), writes it back and checks the round trip. Returns the output. */
std::string RouteWriteAndCheck(const std::string& text)
{
    PcbParser parser;
    std::shared_ptr<PcbData> board = parser.parseString(text);
    INFO("Parser error: " << parser.GetLastError());
    REQUIRE(board != nullptr);
    AutorouterCore core;
    core.setPcbData(board);
    const std::vector<int> nets = board->GetRoutableNetCodes();
    RoutingSettings settings = AutorouterCore::DefaultSettingsFor(*board);
    settings.search_backend = SearchBackend::Cpu;
    const RoutingResult result = core.Route(settings, nets);

    std::string out, error;
    REQUIRE(WriteRoutedKicadPcb(text, *board, out, error));
    PcbParser reparser;
    std::shared_ptr<PcbData> back = reparser.parseString(out);
    INFO("Re-parse error: " << reparser.GetLastError());
    REQUIRE(back != nullptr);

    // The same board, with the new routing.
    CHECK(back->GetPads().size() == board->GetPads().size());
    CHECK(back->GetCopperLayerCount() == board->GetCopperLayerCount());
    {
        const auto want = TrackKeys(*board), got = TrackKeys(*back);
        std::vector<TrackKey> missing, extra;
        std::set_difference(want.begin(), want.end(), got.begin(), got.end(), std::back_inserter(missing));
        std::set_difference(got.begin(), got.end(), want.begin(), want.end(), std::back_inserter(extra));
        auto show = [](const std::vector<TrackKey>& v) {
            std::ostringstream s;
            for (size_t i = 0; i < std::min<size_t>(3, v.size()); ++i) {
                s << " [" << std::get<0>(v[i]) << "," << std::get<1>(v[i]) << " -> " << std::get<2>(v[i]) << ","
                  << std::get<3>(v[i]) << " w" << std::get<4>(v[i]) << " L" << std::get<5>(v[i]) << " "
                  << std::get<6>(v[i]) << "]";
            }
            return s.str();
        };
        INFO(want.size() << " tracks expected, " << got.size() << " read back; missing:" << show(missing)
                         << "; extra:" << show(extra));
        CHECK(missing.empty());
        CHECK(extra.empty());
    }
    {
        const auto want = ViaKeys(*board), got = ViaKeys(*back);
        INFO(want.size() << " vias expected, " << got.size() << " read back");
        CHECK(want == got);
    }
    for (int code : nets) {
        if (std::find(result.failed_nets.begin(), result.failed_nets.end(), code) != result.failed_nets.end()) continue;
        INFO("Net " << board->GetNetName(code));
        CHECK(IsNetConnected(*back, back->FindNetCode(board->GetNetName(code))));
    }

    // Every top-level item that was not replaced is still there, verbatim.
    const SexpNode root = SexpParser::parse(text);
    const auto& rerouted = board->GetReroutedNets();
    size_t kept = 0;
    for (const SexpNode& item : root.getList()) {
        if (!item.isList()) continue;
        const std::string& head = item.head();
        if (head == "segment" || head == "arc" || head == "via") continue; // checked through the keys above
        if (head == "zone" && item.find("attr")) continue;                  // teardrops: tested separately
        const std::string original = text.substr(item.begin, item.end - item.begin);
        INFO("Item: " << original.substr(0, 80));
        CHECK(out.find(original) != std::string::npos);
        ++kept;
    }
    CHECK(kept > 0);
    (void)rerouted;
    return out;
}

} // namespace

TEST_CASE("Writer: routed sample boards re-read as routed, in their own dialect", "[core][writer][boards]")
{
    SECTION("ecc83-pp (KiCad 9: net codes, quoted layers, uuid)")
    {
        const std::string out = RouteWriteAndCheck(ReadFile(PcbFilePath("simple_2layer/ecc83-pp.kicad_pcb")));
        CHECK(out.find("(layer \"F.Cu\") (net ") != std::string::npos);
        CHECK(out.find("(uuid \"") != std::string::npos);
    }
    SECTION("pic_programmer (KiCad 10: nets named on items)")
    {
        const std::string out = RouteWriteAndCheck(ReadFile(PcbFilePath("through_hole_heavy/pic_programmer.kicad_pcb")));
        CHECK(out.find("(net \"VCC\") (uuid") != std::string::npos);
    }
    SECTION("Thermal_Camera (KiCad 7: tstamp)")
    {
        const std::string out = RouteWriteAndCheck(ReadFile(PcbFilePath("high_density_smd/Thermal_Camera.kicad_pcb")));
        CHECK(out.find(") (tstamp ") != std::string::npos);
    }
    SECTION("unroutable (a failed net loses its old copper, the others are routed)")
    {
        RouteWriteAndCheck(ReadFile(PcbFilePath("unroutable/unroutable.kicad_pcb")));
    }
}

TEST_CASE("Writer: KiCad 5 boards get bare layer names and no ids", "[core][writer]")
{
    const std::string text = R"SX((kicad_pcb (version 20171130) (host pcbnew 5.1.9)
  (general (thickness 1.6))
  (layers (0 F.Cu signal) (31 B.Cu signal) (44 Edge.Cuts user))
  (net 0 "") (net 1 A) (net 2 B)
  (gr_line (start 0 0) (end 40 0) (layer Edge.Cuts) (width 0.1))
  (gr_line (start 40 0) (end 40 30) (layer Edge.Cuts) (width 0.1))
  (gr_line (start 40 30) (end 0 30) (layer Edge.Cuts) (width 0.1))
  (gr_line (start 0 30) (end 0 0) (layer Edge.Cuts) (width 0.1))
  (module R (layer F.Cu) (at 10 15) (pad 1 smd rect (at 0 0) (size 1 1) (layers F.Cu) (net 1 A)))
  (module R (layer F.Cu) (at 30 15) (pad 1 smd rect (at 0 0) (size 1 1) (layers F.Cu) (net 1 A)))
  (module R (layer F.Cu) (at 20 5) (pad 1 thru_hole circle (at 0 0) (size 1.6 1.6) (drill 0.8) (layers *.Cu) (net 2 B)))
  (module R (layer F.Cu) (at 20 25) (pad 1 thru_hole circle (at 0 0) (size 1.6 1.6) (drill 0.8) (layers *.Cu) (net 2 B)))
  (segment (start 10 15) (end 12 15) (width 0.25) (layer F.Cu) (net 1) (tstamp 5D3F0001))
))SX";
    const std::string out = RouteWriteAndCheck(text);
    CHECK(out.find("(segment (start 10 15) (end 12 15)") == std::string::npos); // replaced
    CHECK(out.find("(layer F.Cu) (net 1))") != std::string::npos);
    CHECK(out.find("tstamp") == std::string::npos);
    CHECK(out.find("uuid") == std::string::npos);
}

TEST_CASE("Writer: teardrops go with their net's old tracks; others stay", "[core][writer]")
{
    const std::string text = R"SX((kicad_pcb (version 20240108) (generator test)
  (layers (0 "F.Cu" signal) (31 "B.Cu" signal) (44 "Edge.Cuts" user))
  (net 0 "") (net 1 "A") (net 2 "KEEP")
  (gr_rect (start 0 0) (end 40 30) (stroke (width 0.1) (type default)) (layer "Edge.Cuts"))
  (footprint "P" (layer "F.Cu") (at 10 15) (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net 1 "A")))
  (footprint "P" (layer "F.Cu") (at 30 15) (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net 1 "A")))
  (footprint "P" (layer "F.Cu") (at 10 25) (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net 2 "KEEP")))
  (zone (net 1) (net_name "A") (layer "F.Cu") (name "$teardrop_padvia$") (attr (teardrop (type padvia)))
    (polygon (pts (xy 10.4 14.8) (xy 11 15) (xy 10.4 15.2))))
  (zone (net 2) (net_name "KEEP") (layer "F.Cu") (name "$teardrop_padvia$") (attr (teardrop (type padvia)))
    (polygon (pts (xy 10.4 24.8) (xy 11 25) (xy 10.4 25.2))))
))SX";
    PcbParser parser;
    auto board = parser.parseString(text);
    REQUIRE(board != nullptr);
    AutorouterCore core;
    core.setPcbData(board);
    RoutingSettings settings;
    settings.search_backend = SearchBackend::Cpu;
    REQUIRE(core.Route(settings, {1}).success);
    std::string out, error;
    REQUIRE(WriteRoutedKicadPcb(text, *board, out, error));
    CHECK(out.find("(net 1) (net_name \"A\") (layer \"F.Cu\") (name \"$teardrop_padvia$\")") == std::string::npos);
    CHECK(out.find("(net 2) (net_name \"KEEP\") (layer \"F.Cu\") (name \"$teardrop_padvia$\")") != std::string::npos);
    CHECK(out.find("(segment (start ") != std::string::npos);
}

TEST_CASE("Writer: saving copies the project file alongside", "[core][writer]")
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "gpu_autorouter_writer_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    auto cached = LoadBoardCached(PcbFilePath("simple_2layer/ecc83-pp.kicad_pcb"));
    REQUIRE(cached != nullptr);
    PcbData board(*cached); // unrouted: the output equals the input
    std::string error;
    const fs::path dest = dir / "copy.kicad_pcb";
    REQUIRE(SaveRoutedKicadPcb(PcbFilePath("simple_2layer/ecc83-pp.kicad_pcb"), board, dest.u8string(), error));
    CHECK(fs::exists(dir / "copy.kicad_pro"));
    CHECK(ReadFile(dest.u8string()) == ReadFile(PcbFilePath("simple_2layer/ecc83-pp.kicad_pcb")));
    fs::remove_all(dir);
}
