#include "core/AutorouterCore.h"
#include "core/GridRouter.h"
#include "core/PcbData.h"
#include "core/PcbParser.h"
#include <algorithm>
#include <chrono>
#include <cmath>

AutorouterCore::AutorouterCore() = default;
AutorouterCore::~AutorouterCore() = default;

bool AutorouterCore::loadPcbFile(const std::string& utf8Path)
{
    PcbParser parser;
    auto data = parser.parseFile(utf8Path);
    if (!data) {
        m_lastError = parser.GetLastError();
        return false;
    }
    m_pcbData = std::move(data);
    m_lastError.clear();
    return true;
}

RoutingSettings AutorouterCore::DefaultSettingsFor(const PcbData& board)
{
    RoutingSettings settings;
    const DesignRules& rules = board.GetDesignRules();
    settings.track_width = rules.trackWidth;
    settings.clearance = rules.clearance;
    settings.via_diameter = rules.viaDiameter;
    settings.via_drill = rules.viaDrill;
    // About 2.5 cells per track-plus-gap, never coarser than 0.1 mm, in 5 um steps.
    const double pitch = std::clamp((rules.trackWidth + rules.clearance) / 2.5, 0.02, 0.1);
    settings.grid_pitch = std::floor(pitch / 0.005 + 1e-9) * 0.005;
    return settings;
}

RoutingResult AutorouterCore::Route(const RoutingSettings& settings, const std::vector<int>& netCodes)
{
    const auto startTime = std::chrono::steady_clock::now();
    RoutingResult result;
    result.nets_total = static_cast<int>(netCodes.size());

    auto report = [&](const std::string& msg) {
        if (settings.progress_callback) settings.progress_callback(msg);
    };

    if (!m_pcbData) {
        result.message = "No board loaded.";
        return result;
    }
    for (int code : netCodes) {
        if (!m_pcbData->FindNet(code)) {
            result.message = "Unknown net code " + std::to_string(code) + ".";
            return result;
        }
    }

    // Each net once, in the order given.
    std::vector<int> nets;
    for (int code : netCodes) {
        if (std::find(nets.begin(), nets.end(), code) == nets.end()) nets.push_back(code);
    }

    report("Starting routing of " + std::to_string(nets.size()) + " nets...");
    if (settings.remove_existing_routing) {
        m_pcbData->RemoveRouting(nets);
    }

    GridRouter router(*m_pcbData, settings);
    result = router.Run(nets);

    result.time_ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - startTime).count();
    report(result.message);
    return result;
}
