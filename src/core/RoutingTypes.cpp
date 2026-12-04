#include "core/RoutingTypes.h"

NetRules RulesForNet(const PcbData& board, const RoutingSettings& settings, int netCode)
{
    NetRules rules{settings.track_width, settings.clearance, settings.via_diameter, settings.via_drill};
    if (settings.use_net_classes && netCode != kNoNet) {
        const int index = board.GetNetClassIndex(netCode);
        if (index > 0) {
            const DesignRules& r = board.GetNetClasses()[index].rules;
            rules = {r.trackWidth, r.clearance, r.viaDiameter, r.viaDrill};
        }
    }
    return rules;
}
