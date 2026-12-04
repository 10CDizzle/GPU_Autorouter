#include "core/AutorouterCore.h"
#include "core/PcbData.h"
#include "core/PcbParser.h"
#include <chrono>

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

    report("Starting routing of " + std::to_string(result.nets_total) + " nets...");

    // TODO(router): build the routing grid from m_pcbData and route each net.
    result.success = false;
    result.message = "Routing is not implemented yet.";

    result.time_ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - startTime).count();
    report(result.message);
    return result;
}
