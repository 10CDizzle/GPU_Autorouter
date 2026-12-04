#ifndef KICAD_PCB_H
#define KICAD_PCB_H

#include "kicad/Sexp.h"
#include <string>

// Reads a .kicad_pcb file into an S-expression tree. Interpreting the tree
// (footprints, pads, tracks...) is done by PcbParser in the core library.
class KicadPcb
{
public:
    /**
     * @brief Loads and parses a KiCad PCB file.
     * @param utf8Path Path encoded as UTF-8 (works with non-ASCII paths on Windows).
     * @return true on success; on failure getError() describes the problem.
     */
    bool loadFromFile(const std::string& utf8Path);

    /** @brief Parses board contents already held in memory. */
    bool loadFromString(const std::string& contents);

    const SexpNode& getRootNode() const { return m_rootNode; }
    const std::string& getError() const { return m_error; }

private:
    SexpNode m_rootNode;
    std::string m_error;
};

#endif // KICAD_PCB_H
