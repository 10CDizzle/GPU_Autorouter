#ifndef CORE_SVG_EXPORT_H
#define CORE_SVG_EXPORT_H

// Renders a board to a standalone SVG image (no dependencies), mainly to look
// at router output: copper by layer, routed copper highlighted, and the
// unrouted connections of failed nets drawn as a dashed ratsnest.

#include "core/PcbData.h"
#include <string>
#include <vector>

struct SvgOptions {
    std::string title;                 // drawn in the top-left corner
    std::vector<std::string> subtitle; // extra lines under the title
    int widthPx = 1600;                // image width; height follows the board's aspect ratio
    /** Draw copper that was not autorouted in grey, so new routing stands out. */
    bool dimExistingCopper = false;
    /** Nets whose pads are joined by straight dashed lines (unrouted connections). */
    std::vector<int> ratsnestNets;
};

/** Writes the SVG; returns false if the file cannot be written. */
bool WriteBoardSvg(const PcbData& board, const std::string& utf8Path, const SvgOptions& options = {});

/** The SVG document as a string. */
std::string BoardToSvg(const PcbData& board, const SvgOptions& options = {});

/** Pixel size WriteBoardSvg will use for this board. */
void SvgPixelSize(const PcbData& board, const SvgOptions& options, int& width, int& height);

#endif // CORE_SVG_EXPORT_H
