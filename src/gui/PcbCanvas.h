#pragma once

// Board view. Keeps its own view transform in double precision
// (screen = board_mm * scale + offset), draws with an anti-aliased
// wxGraphicsContext (Direct2D on Windows when available) and only the items
// that intersect the window. Click a pad, track or via to highlight its net.

#include "core/PcbData.h"
#include "gui/LayerColors.h"
#include <wx/wx.h>
#include <utility>
#include <vector>

/** View settings saved in a routing session file. */
struct SessionState
{
    bool loaded = false;
    double scale = 0.0; // pixels per mm; 0 = fit the board
    bool isNightMode = false;
};

// Sent to the parent when a zoom-to-area drag finishes.
wxDECLARE_EVENT(EVT_ZOOM_AREA_COMPLETE, wxCommandEvent);

class PcbCanvas : public wxPanel
{
public:
    explicit PcbCanvas(wxWindow* parent);

    /** The board to show (not owned; may be null). Keeps the view if the board's extent is similar. */
    void SetPcbData(const PcbData* data);
    /** Nets drawn as a dashed ratsnest (e.g. the router's failures). */
    void SetRatsnestNets(const std::vector<int>& nets);
    /** Highlights one net (dims the rest); kNoNet clears it. */
    void HighlightNet(int netCode);

    void ZoomIn();
    void ZoomOut();
    void ZoomToFit();
    void EnterZoomAreaMode();
    void SetNightMode(bool nightMode);
    LayerColors& GetLayerColors() { return m_layerColors; }

    // Routing session files (view state only, for now).
    void SaveFile(const wxString& path);
    SessionState LoadFile(const wxString& path);
    void ApplySessionState(const SessionState& state);

    /** Layer names shown in the layer panel: copper layers, then Edge.Cuts, Via, Hole. */
    static std::vector<wxString> GetDisplayLayerNames(const PcbData& board);

private:
    void OnPaint(wxPaintEvent& event);
    void OnSize(wxSizeEvent& event);
    void OnMouseDown(wxMouseEvent& event);
    void OnMouseMove(wxMouseEvent& event);
    void OnMouseUp(wxMouseEvent& event);
    void OnMouseWheel(wxMouseEvent& event);
    void OnKeyDown(wxKeyEvent& event);

    Vec2 ToBoard(const wxPoint& screen) const;
    wxPoint2DDouble ToScreen(Vec2 board) const;
    /** Zooms by `factor`, keeping the board point under `screen` fixed. */
    void ZoomAt(const wxPoint& screen, double factor);
    /** Net of the top-most visible copper item at a board position, or kNoNet. */
    int NetAt(Vec2 p) const;
    void SetStatus(const wxString& text, int field) const;

    const PcbData* m_board = nullptr;
    double m_scale = 10.0;      // pixels per mm
    wxPoint2DDouble m_offset;   // screen position of the board origin
    bool m_needsFit = true;     // fit on the first paint with a real size
    bool m_fitted = false;      // showing the fitted view: keep it fitted on resize

    // Mouse interaction.
    bool m_dragging = false;     // a press that moved far enough to pan or zoom-select
    wxPoint m_pressPos, m_lastPos;
    bool m_zoomAreaMode = false;
    bool m_zoomAreaActive = false;

    int m_highlightNet = kNoNet;
    std::vector<int> m_ratsnestNets;
    std::vector<std::pair<Vec2, Vec2>> m_ratsnest;

    // Theme.
    bool m_isNightMode = false;
    wxColour m_bgColour, m_textColour;
    LayerColors m_layerColors;
};
