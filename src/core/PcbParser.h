#ifndef PCB_PARSER_H
#define PCB_PARSER_H

#include <memory>
#include <string>

class PcbData;

/**
 * Converts a .kicad_pcb file into PcbData. Supports the s-expression formats
 * written by KiCad 4/5 ("module", "(net 5)") and KiCad 6+ ("footprint",
 * quoted strings, "(stroke (width ..))", three-point arcs).
 *
 * Footprint-relative pad and graphic coordinates are converted to absolute
 * board coordinates here, so nothing downstream needs to know about footprints.
 */
class PcbParser {
public:
    /** @return the board, or nullptr on failure (see GetLastError()). */
    std::shared_ptr<PcbData> parseFile(const std::string& utf8Path);
    std::shared_ptr<PcbData> parseString(const std::string& contents);

    const std::string& GetLastError() const { return m_lastError; }

    /**
     * Applies the net classes and net-class assignments of a KiCad 6+ project
     * file (.kicad_pro JSON) to a parsed board: explicit assignments, KiCad 6
     * per-class net lists, and wildcard netclass_patterns. parseFile() does
     * this automatically for the .kicad_pro next to the board.
     */
    static bool ApplyProjectFile(PcbData& board, const std::string& projectJson, const std::string& sourceName,
                                 std::string* error = nullptr);

private:
    std::string m_lastError;
};

#endif // PCB_PARSER_H
