#ifndef AUTOROUTER_CORE_H
#define AUTOROUTER_CORE_H

#include <functional>
#include <memory>
#include <string>
#include <vector>

class PcbData;

struct RoutingSettings {
    int routing_passes = 10;
    // Track width, clearance, via sizes etc. will be added with the router.

    /** Optional progress reporting; called from the routing thread. */
    std::function<void(const std::string&)> progress_callback;
};

struct RoutingResult {
    bool success = false;
    std::string message;          // human-readable summary or error
    double time_ms = 0.0;
    int nets_total = 0;           // nets requested
    int nets_routed = 0;          // nets fully connected
    double total_track_length = 0.0; // mm of new track
    int via_count = 0;            // new vias
};

class AutorouterCore {
public:
    AutorouterCore();
    ~AutorouterCore();

    /**
     * @brief Loads a .kicad_pcb file, replacing any board already loaded.
     * @param utf8Path Path encoded as UTF-8.
     * @return true on success; otherwise getLastError() explains why.
     */
    bool loadPcbFile(const std::string& utf8Path);

    const std::string& getLastError() const { return m_lastError; }

    /** The loaded board, or nullptr if none is loaded. */
    std::shared_ptr<PcbData> getPcbData() const { return m_pcbData; }

    /** Uses an already-parsed board (from a cache, a test, or the GUI). */
    void setPcbData(std::shared_ptr<PcbData> board)
    {
        m_pcbData = std::move(board);
        m_lastError.clear();
    }

    /**
     * @brief Routes the given nets.
     * @param netCodes KiCad net codes (see PcbData::GetRoutableNetCodes()).
     */
    RoutingResult Route(const RoutingSettings& settings, const std::vector<int>& netCodes);

private:
    std::shared_ptr<PcbData> m_pcbData;
    std::string m_lastError;
};

#endif // AUTOROUTER_CORE_H
