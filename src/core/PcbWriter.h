#ifndef CORE_PCB_WRITER_H
#define CORE_PCB_WRITER_H

// Writes routing results back into KiCad's .kicad_pcb format.
//
// The writer edits a copy of the file the board was read from rather than
// regenerating it: the original tracks, arcs and vias of the nets whose
// routing was replaced (PcbData::GetReroutedNets) are cut out, together with
// those nets' teardrops (they belong to the old tracks), and every autorouted
// track and via is added at the end, in the file's own dialect (KiCad 4/5,
// 6/7 or 8+; net codes or, for KiCad 10, net names). Everything else - parts,
// pads, pours, graphics, settings, formatting - is kept byte for byte.
//
// Copper pours keep their stored fill: refill them in KiCad (press B) after
// opening the file, as after any routing change.

#include "core/PcbData.h"
#include <string>

/**
 * The routed board as .kicad_pcb text, made from the text of the file it was
 * read from. Returns false (with `error`) if that text does not parse.
 */
bool WriteRoutedKicadPcb(const std::string& sourceText, const PcbData& board, std::string& out, std::string& error);

/**
 * Reads `sourcePath`, writes the routed board to `destPath` (UTF-8 paths).
 * If the source has a .kicad_pro project file (net classes and design rules
 * in KiCad 6+) and the destination has none yet, it is copied alongside.
 */
bool SaveRoutedKicadPcb(const std::string& sourcePath, const PcbData& board, const std::string& destPath,
                        std::string& error);

#endif // CORE_PCB_WRITER_H
