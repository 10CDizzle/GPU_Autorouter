#ifndef AUTOROUTER_CORE_H
#define AUTOROUTER_CORE_H

#include "core/RoutingTypes.h"
#include <memory>
#include <string>
#include <vector>

class PcbData;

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
     * @brief Routing settings matching the board's own default net class, with
     * a grid pitch fine enough for its track width and clearance.
     */
    static RoutingSettings DefaultSettingsFor(const PcbData& board);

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
