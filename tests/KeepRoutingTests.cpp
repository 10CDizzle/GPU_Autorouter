// Keeping pre-routed copper (RoutingSettings::remove_existing_routing off):
// the router must leave every existing track and via in place, treat pads
// they already join as connected, finish only what is open, and stay
// clearance-clean around the kept copper.

#include "catch2/catch.hpp"
#include "TestBoards.h"
#include "core/AutorouterCore.h"
#include "core/BoardCheck.h"
#include "core/PcbParser.h"
#include "core/PcbWriter.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <set>
#include <tuple>

namespace {

/**
 * A copy of a sample board with part of its routing: every other track and
 * via of each net (nets routed part way), or all routing of every other net
 * (nets routed by hand, the rest left to the router).
 */
enum class Keep { AlternateSegments, AlternateNets };
std::shared_ptr<PcbData> PartlyRouted(const std::string& relative, Keep keep, size_t& keptTracks, size_t& keptVias)
{
    auto cached = LoadBoardCached(PcbFilePath(relative));
    REQUIRE(cached != nullptr);
    auto board = std::make_shared<PcbData>(*cached);
    const std::vector<int> nets = board->GetRoutableNetCodes();
    const std::set<int> routable(nets.begin(), nets.end());
    auto kept = [&](int net, size_t i) {
        if (!routable.count(net)) return false;
        if (keep == Keep::AlternateSegments) return i % 2 == 0;
        return (std::find(nets.begin(), nets.end(), net) - nets.begin()) % 2 == 0;
    };
    std::vector<PcbTrack> tracks;
    std::vector<PcbVia> vias;
    for (size_t i = 0; i < cached->GetTracks().size(); ++i) {
        if (kept(cached->GetTracks()[i].netCode, i)) tracks.push_back(cached->GetTracks()[i]);
    }
    for (size_t i = 0; i < cached->GetVias().size(); ++i) {
        if (kept(cached->GetVias()[i].netCode, i)) vias.push_back(cached->GetVias()[i]);
    }
    board->RemoveRouting(nets);
    for (const PcbTrack& t : tracks) board->AddTrack(t);
    for (const PcbVia& v : vias) board->AddVia(v);
    keptTracks = tracks.size();
    keptVias = vias.size();
    return board;
}

RoutingSettings KeepSettings(const PcbData& board)
{
    RoutingSettings settings = AutorouterCore::DefaultSettingsFor(board);
    settings.search_backend = SearchBackend::Cpu;
    settings.remove_existing_routing = false;
    return settings;
}

void CheckCleanAndConnected(const PcbData& board, const RoutingSettings& settings, const RoutingResult& result)
{
    auto clearanceOf = [&](int net) { return RulesForNet(board, settings, net).clearance; };
    for (const auto& v : CheckRoutedClearances(board, clearanceOf)) {
        if (v.atPadEntry) continue;
        INFO(v.description << " at (" << v.location.x << ", " << v.location.y << "), gap " << v.gap << " < "
                           << v.required);
        CHECK(false); // a clearance violation
    }
    for (int code : board.GetRoutableNetCodes()) {
        if (std::find(result.failed_nets.begin(), result.failed_nets.end(), code) != result.failed_nets.end()) continue;
        INFO("net " << board.GetNetName(code));
        CHECK(IsNetConnected(board, code));
    }
}

std::string ReadFile(const std::string& utf8Path)
{
    std::ifstream in(std::filesystem::u8path(utf8Path), std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

} // namespace

TEST_CASE("Keep routing: the net's copper pieces as the connectivity check sees them", "[core][routing]")
{
    auto board = LoadBoardCached(PcbFilePath("simple_2layer/ecc83-pp.kicad_pcb"));
    REQUIRE(board != nullptr);
    for (int code : board->GetRoutableNetCodes()) {
        const NetCopperPieces pieces = ConnectedCopper(*board, code);
        std::set<int> padPieces;
        for (const auto& [pad, piece] : pieces.pads) padPieces.insert(piece);
        INFO("net " << board->GetNetName(code));
        CHECK(pieces.count >= 1);
        // One piece holding every pad exactly when the check calls it connected.
        CHECK((padPieces.size() == 1) == IsNetConnected(*board, code));
    }
}

TEST_CASE("Keep routing: a partly routed board is finished around its kept copper", "[core][routing][boards]")
{
    // Nets routed part way on a through-hole board; on the fine-pitch one, half
    // the nets routed whole. (Every other segment of every net there scatters
    // dangling copper that walls in a third of the nets.) StickHub cannot be
    // finished: the D+ of each USB pair whose D- is kept would have to run
    // beside it at the pair's spacing, closer than the grid allows.
    struct Case {
        const char* relative;
        Keep keep;
        int minRouted;
    };
    const Case cases[] = {
        {"through_hole_heavy/pic_programmer.kicad_pcb", Keep::AlternateSegments, 34},
        {"fine_pitch_smd/StickHub.kicad_pcb", Keep::AlternateNets, 36},
    };
    for (const auto& [relative, keep, minRouted] : cases) {
        DYNAMIC_SECTION(relative)
        {
            size_t keptTracks = 0, keptVias = 0;
            auto board = PartlyRouted(relative, keep, keptTracks, keptVias);
            REQUIRE(keptTracks > 0);
            const std::vector<PcbTrack> before = board->GetTracks();
            const std::vector<PcbVia> viasBefore = board->GetVias();

            AutorouterCore core;
            core.setPcbData(board);
            const std::vector<int> nets = board->GetRoutableNetCodes();
            const RoutingSettings settings = KeepSettings(*board);
            const RoutingResult result = core.Route(settings, nets);
            INFO(result.message);
            CHECK(result.nets_routed >= minRouted);

            // Every kept track and via is still there, unchanged, ahead of the new ones.
            const PcbData& routed = *core.getPcbData();
            REQUIRE(routed.GetTracks().size() >= before.size());
            for (size_t i = 0; i < before.size(); ++i) {
                const PcbTrack& t = routed.GetTracks()[i];
                CHECK_FALSE(t.autorouted);
                CHECK(t.netCode == before[i].netCode);
                CHECK(t.start.x == before[i].start.x);
                CHECK(t.end.y == before[i].end.y);
            }
            REQUIRE(routed.GetVias().size() >= viasBefore.size());
            for (size_t i = 0; i < viasBefore.size(); ++i) CHECK_FALSE(routed.GetVias()[i].autorouted);
            CheckCleanAndConnected(routed, settings, result);

            // Finishing half a route takes less new copper than routing from scratch.
            AutorouterCore scratch;
            scratch.setPcbData(std::make_shared<PcbData>(*board));
            RoutingSettings fresh = settings;
            fresh.remove_existing_routing = true;
            const RoutingResult full = scratch.Route(fresh, nets);
            INFO("kept: " << result.total_track_length << " mm new, from scratch: " << full.total_track_length << " mm");
            CHECK(result.total_track_length < full.total_track_length);
        }
    }
}

TEST_CASE("Keep routing: nets already connected by their tracks get nothing new", "[core][routing][boards]")
{
    auto cached = LoadBoardCached(PcbFilePath("through_hole_heavy/pic_programmer.kicad_pcb"));
    REQUIRE(cached != nullptr);
    std::set<int> connected;
    for (int code : cached->GetRoutableNetCodes()) {
        if (IsNetConnected(*cached, code)) connected.insert(code);
    }
    REQUIRE(connected.size() > 10);

    AutorouterCore core;
    core.setPcbData(std::make_shared<PcbData>(*cached));
    const RoutingSettings settings = KeepSettings(*cached);
    const RoutingResult result = core.Route(settings, cached->GetRoutableNetCodes());
    CHECK(result.success);
    for (const PcbTrack& t : core.getPcbData()->GetTracks()) {
        if (t.autorouted) CHECK(connected.count(t.netCode) == 0);
    }
    for (const PcbVia& v : core.getPcbData()->GetVias()) {
        if (v.autorouted) CHECK(connected.count(v.netCode) == 0);
    }
    CheckCleanAndConnected(*core.getPcbData(), settings, result);
}

TEST_CASE("Keep routing: the saved board keeps the file's tracks and adds the new ones", "[core][routing][writer]")
{
    const std::string path = PcbFilePath("simple_2layer/ecc83-pp.kicad_pcb");
    const std::string text = ReadFile(path);
    PcbParser parser;
    std::shared_ptr<PcbData> board = parser.parseString(text);
    REQUIRE(board != nullptr);
    const size_t originalTracks = board->GetTracks().size();

    AutorouterCore core;
    core.setPcbData(board);
    const RoutingResult result = core.Route(KeepSettings(*board), board->GetRoutableNetCodes());
    CHECK(result.success);
    size_t added = 0;
    for (const PcbTrack& t : board->GetTracks()) added += t.autorouted ? 1 : 0;
    REQUIRE(added > 0); // GND is joined by its pour in the file; with pours off it needs tracks

    std::string out, error;
    REQUIRE(WriteRoutedKicadPcb(text, *board, out, error));
    PcbParser reparser;
    std::shared_ptr<PcbData> back = reparser.parseString(out);
    REQUIRE(back != nullptr);
    CHECK(back->GetTracks().size() == originalTracks + added);
}
