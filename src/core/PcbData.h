#ifndef PCB_DATA_H
#define PCB_DATA_H

// The canonical in-memory board model used by the router, the tests and the GUI.
// Plain C++ only: no wxWidgets types, so it can be shared with CUDA code.
//
// Conventions:
//  * Coordinates are absolute board millimetres (KiCad frame, Y down).
//  * Copper layers are indexed 0..N-1 from the top: 0 = F.Cu, then In1.Cu..,
//    and N-1 = B.Cu. Multi-layer items use a LayerMask (bit i = layer i).
//  * Nets are identified by their KiCad net code. Code 0 means "no net".

#include "core/Geometry.h"
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

using LayerMask = uint32_t;
constexpr int kMaxCopperLayers = 32; // KiCad's own limit
constexpr int kNoNet = 0;

inline LayerMask LayerBit(int layer) { return LayerMask(1) << layer; }
inline bool IsOnLayer(LayerMask mask, int layer) { return (mask & LayerBit(layer)) != 0; }

struct PcbNet {
    int code = kNoNet;
    std::string name;
};

/** A straight copper track segment. KiCad arc tracks are split into these. */
struct PcbTrack {
    Vec2 start;
    Vec2 end;
    double width = 0.0;
    int layer = 0;
    int netCode = kNoNet;
    bool autorouted = false; // created by the router (vs. loaded from the file)
};

struct PcbVia {
    Vec2 pos;
    double diameter = 0.0;
    double drill = 0.0;
    int startLayer = 0; // inclusive, startLayer <= endLayer
    int endLayer = 0;
    int netCode = kNoNet;
    bool autorouted = false;

    LayerMask Layers() const;
};

enum class PadType { Smd, ThroughHole, NpThroughHole, Connect };
enum class PadShape { Circle, Rect, Oval, RoundRect, Trapezoid, Custom };

struct PcbPad {
    std::string footprintRef; // e.g. "U3"
    std::string number;       // e.g. "1", "A7"
    PadType type = PadType::Smd;
    PadShape shape = PadShape::Rect;
    Vec2 pos;                 // absolute centre
    Vec2 size;                // width/height before rotation
    double rotation = 0.0;    // absolute orientation, degrees, KiCad convention
    double roundRectRatio = 0.25;
    Vec2 drill;               // hole size (x = y for round holes); zero if none
    LayerMask layers = 0;     // copper layers the pad exists on
    int netCode = kNoNet;

    bool HasHole() const { return drill.x > 0.0 || drill.y > 0.0; }

    /**
     * The pad outline as a polygon, grown outward by `inflate` mm. Every shape
     * is modelled as a rounded rectangle (circle, oval and rect are special
     * cases); trapezoid and custom pads use their bounding rectangle.
     */
    std::vector<Vec2> GetPolygon(double inflate = 0.0) const;

    /** True if p lies on the pad, grown by `inflate` mm. */
    bool Contains(Vec2 p, double inflate = 0.0) const;

    /** Bounding box of the (rotated) pad. */
    BBox GetBoundingBox() const;

private:
    double CornerRadius() const;
};

/** One island of a zone's copper fill on one layer, as stored in the file. */
struct ZoneFill {
    int layer = 0;
    /**
     * The island outline. KiCad stores fills "fractured": holes are joined to
     * the outline by zero-width slits, so the even-odd rule gives the area.
     */
    std::vector<Vec2> polygon;
    BBox box;
};

struct PcbZone {
    int netCode = kNoNet;
    LayerMask layers = 0;
    std::vector<Vec2> outline; // the zone boundary as drawn, not the fill
    bool isKeepout = false;
    bool keepoutTracks = false;
    bool keepoutVias = false;
    /** A teardrop (KiCad 7+): a fillet where a track meets a pad, stored as a zone. Not a pour. */
    bool isTeardrop = false;
    /**
     * The fill stored in the file (empty if never filled). It already keeps
     * clear of the copper that was there when it was filled; new copper of
     * other nets cuts it further when the pour is refilled.
     */
    std::vector<ZoneFill> fills;
    double clearance = 0.0;        // the zone's own clearance to other nets (0 = net class only)
    double minThickness = 0.2;     // narrowest copper a refill keeps (mm)
};

/**
 * True if the pad's copper touches the fill island (on a layer they share):
 * how pads connect to a pour, directly or through thermal-relief spokes.
 */
bool PadTouchesFill(const PcbPad& pad, const ZoneFill& fill);

/** The board's default net class rules (millimetres). */
struct DesignRules {
    double clearance = 0.2;
    double trackWidth = 0.25;
    double viaDiameter = 0.6;
    double viaDrill = 0.3;
    /** Where the values came from; empty if these are built-in defaults. */
    std::string source;
};

/** A named set of design rules that nets are assigned to. */
struct NetClass {
    std::string name;
    DesignRules rules;
};

/** One straight piece of the board outline (Edge.Cuts), arcs tessellated. */
struct PcbOutlineEdge {
    Vec2 start;
    Vec2 end;
    double width = 0.0;
};

class PcbData {
public:
    PcbData();

    void Clear();

    // --- Copper layers ---------------------------------------------------
    /** Copper layer names ordered top to bottom (F.Cu ... B.Cu). */
    void SetCopperLayers(std::vector<std::string> names);
    const std::vector<std::string>& GetCopperLayerNames() const { return m_copperLayers; }
    int GetCopperLayerCount() const { return static_cast<int>(m_copperLayers.size()); }
    /** Index of a copper layer by name, or -1. */
    int FindCopperLayer(const std::string& name) const;
    LayerMask GetAllCopperLayers() const;

    // --- Design rules and net classes ----------------------------------------
    // Class 0 is always "Default"; nets not assigned elsewhere use it.
    /** Rules of the Default net class. */
    void SetDesignRules(const DesignRules& rules) { m_netClasses[0].rules = rules; }
    const DesignRules& GetDesignRules() const { return m_netClasses[0].rules; }

    const std::vector<NetClass>& GetNetClasses() const { return m_netClasses; }
    /** Adds a class, or replaces the rules of an existing class of that name. Returns its index. */
    int AddNetClass(const NetClass& netClass);
    /** Index of a class by name (case-sensitive), or -1. */
    int FindNetClass(const std::string& name) const;
    void AssignNetClass(int netCode, int classIndex);
    /** Index of the net's class (0 = Default). */
    int GetNetClassIndex(int netCode) const;
    const DesignRules& GetRulesForNet(int netCode) const { return m_netClasses[GetNetClassIndex(netCode)].rules; }

    // --- Nets -------------------------------------------------------------
    /** Declares a net. Re-declaring a code replaces its name. */
    void AddNet(int code, const std::string& name);
    /** Nets in declaration order, including the no-net entry (code 0) if declared. */
    const std::vector<PcbNet>& GetNets() const { return m_nets; }
    const PcbNet* FindNet(int code) const;
    /** Net code for a name, or -1 if unknown. */
    int FindNetCode(const std::string& name) const;
    /** Net name for a code, or an empty string. */
    std::string GetNetName(int code) const;
    /** Codes of nets that have at least two pads, i.e. something to connect. */
    std::vector<int> GetRoutableNetCodes() const;

    // --- Items ------------------------------------------------------------
    void AddTrack(const PcbTrack& track);
    void AddVia(const PcbVia& via);
    void AddPad(const PcbPad& pad);
    void AddZone(const PcbZone& zone);
    void AddOutlineEdge(const PcbOutlineEdge& edge);

    /** Removes all tracks and vias belonging to the given nets. */
    void RemoveRouting(const std::vector<int>& netCodes);
    /** Nets whose original tracks and vias RemoveRouting has removed (sorted). */
    const std::vector<int>& GetReroutedNets() const { return m_reroutedNets; }

    const std::vector<PcbTrack>& GetTracks() const { return m_tracks; }
    const std::vector<PcbVia>& GetVias() const { return m_vias; }
    const std::vector<PcbPad>& GetPads() const { return m_pads; }
    const std::vector<PcbZone>& GetZones() const { return m_zones; }
    const std::vector<PcbOutlineEdge>& GetOutline() const { return m_outline; }

    /** Bounds of the board outline (invalid if the board has no outline). */
    const BBox& GetOutlineBoundingBox() const { return m_outlineBox; }
    /** Bounds of everything: outline, pads, tracks, vias and zones. */
    BBox GetBoundingBox() const;

private:
    std::vector<std::string> m_copperLayers;
    std::vector<NetClass> m_netClasses;               // [0] = Default
    std::unordered_map<int, int> m_netClassOfNet;     // net code -> class index
    std::vector<PcbNet> m_nets;
    std::unordered_map<int, size_t> m_netIndexByCode;

    std::vector<PcbTrack> m_tracks;
    std::vector<int> m_reroutedNets;
    std::vector<PcbVia> m_vias;
    std::vector<PcbPad> m_pads;
    std::vector<PcbZone> m_zones;
    std::vector<PcbOutlineEdge> m_outline;

    BBox m_outlineBox;
    BBox m_itemBox;
};

#endif // PCB_DATA_H
