// Contract tests for AutorouterCore::Route(). They check plausible results
// rather than exact routes, so they stay valid as the router improves.

#include "catch2/catch.hpp"
#include "TestBoards.h"
#include "core/AutorouterCore.h"

namespace {

/** A core holding a private copy of a cached board (routing may modify it). */
void LoadInto(AutorouterCore& core, const std::string& path)
{
    std::string error;
    auto board = LoadBoardCached(path, &error);
    INFO("Load error: " << error);
    REQUIRE(board != nullptr);
    core.setPcbData(std::make_shared<PcbData>(*board));
}

void CheckPlausible(const RoutingResult& result, int netsRequested)
{
    INFO("Routed " << result.nets_routed << "/" << result.nets_total << " nets in " << result.time_ms
                   << " ms, " << result.total_track_length << " mm, " << result.via_count
                   << " vias. " << result.message);
    CHECK(result.nets_total == netsRequested);
    CHECK(result.nets_routed >= 0);
    CHECK(result.nets_routed <= result.nets_total);
    CHECK(result.total_track_length >= 0.0);
    CHECK(result.via_count >= 0);
    CHECK(result.time_ms >= 0.0);
    if (result.nets_routed > 0) {
        CHECK(result.total_track_length > 0.0);
    } else {
        CHECK(result.total_track_length == 0.0);
    }
}

} // namespace

TEST_CASE("Route: refuses to run without a board", "[core][routing]")
{
    AutorouterCore core;
    RoutingResult result = core.Route(RoutingSettings{}, {1, 2});
    CHECK_FALSE(result.success);
    CHECK(result.nets_routed == 0);
    CHECK_FALSE(result.message.empty());
}

TEST_CASE("Route: rejects unknown net codes", "[core][routing]")
{
    AutorouterCore core;
    LoadInto(core, PcbFilePath("high_density_smd/Thermal_Camera.kicad_pcb"));
    RoutingResult result = core.Route(RoutingSettings{}, {99999});
    CHECK_FALSE(result.success);
    CHECK_THAT(result.message, Catch::Contains("99999"));
}

TEST_CASE("Route: loading reports errors", "[core][routing]")
{
    AutorouterCore core;
    CHECK_FALSE(core.loadPcbFile(PcbFilePath("does_not_exist.kicad_pcb")));
    CHECK_FALSE(core.getLastError().empty());
    CHECK(core.getPcbData() == nullptr);
}

TEST_CASE("Route: all routable nets on every board", "[core][routing]")
{
    for (const auto& path : DiscoverPcbFiles()) {
        SECTION(BoardTestName(path))
        {
            AutorouterCore core;
            LoadInto(core, path);
            const std::vector<int> nets = core.getPcbData()->GetRoutableNetCodes();

            std::vector<std::string> progress;
            RoutingSettings settings;
            settings.progress_callback = [&](const std::string& msg) { progress.push_back(msg); };

            RoutingResult result = core.Route(settings, nets);
            CheckPlausible(result, static_cast<int>(nets.size()));
            CHECK_FALSE(progress.empty());
        }
    }
}

TEST_CASE("Route: each net on its own", "[core][routing][per-net]")
{
    for (const auto& path : DiscoverPcbFiles()) {
        auto board = LoadBoardCached(path);
        REQUIRE(board != nullptr);
        for (int code : board->GetRoutableNetCodes()) {
            SECTION(BoardTestName(path) + " / net " + std::to_string(code) + " " + board->GetNetName(code))
            {
                AutorouterCore core;
                LoadInto(core, path);
                CheckPlausible(core.Route(RoutingSettings{}, {code}), 1);
            }
        }
    }
}
