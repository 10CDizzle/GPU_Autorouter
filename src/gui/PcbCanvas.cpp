#include "gui/PcbCanvas.h"

#include <wx/dcbuffer.h>
#include <wx/graphics.h>
#include <wx/settings.h>
#include <wx/textfile.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>

wxDEFINE_EVENT(EVT_ZOOM_AREA_COMPLETE, wxCommandEvent);

namespace {
constexpr double kMinScale = 0.05;   // pixels per mm
constexpr double kMaxScale = 20000.0;
constexpr int kDragThreshold = 4;    // pixels before a press counts as a drag

bool Overlaps(const BBox& a, const BBox& b)
{
    return a.minX <= b.maxX && b.minX <= a.maxX && a.minY <= b.maxY && b.minY <= a.maxY;
}

BBox SegmentBox(Vec2 a, Vec2 b, double halfWidth)
{
    BBox box;
    box.Expand(a);
    box.Expand(b);
    box.Inflate(halfWidth);
    return box;
}

wxColour WithAlpha(const wxColour& c, unsigned char alpha)
{
    return wxColour(c.Red(), c.Green(), c.Blue(), alpha);
}
} // namespace

std::vector<wxString> PcbCanvas::GetDisplayLayerNames(const PcbData& board)
{
    std::vector<wxString> names;
    for (const auto& name : board.GetCopperLayerNames()) names.push_back(wxString::FromUTF8(name));
    names.push_back("Edge.Cuts");
    names.push_back("Via");
    names.push_back("Hole");
    return names;
}

PcbCanvas::PcbCanvas(wxWindow* parent)
    : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxWANTS_CHARS | wxFULL_REPAINT_ON_RESIZE)
{
    SetBackgroundStyle(wxBG_STYLE_PAINT);
    SetNightMode(false);
    Bind(wxEVT_PAINT, &PcbCanvas::OnPaint, this);
    Bind(wxEVT_SIZE, &PcbCanvas::OnSize, this);
    for (auto type : {wxEVT_LEFT_DOWN, wxEVT_MIDDLE_DOWN, wxEVT_RIGHT_DOWN}) Bind(type, &PcbCanvas::OnMouseDown, this);
    for (auto type : {wxEVT_LEFT_UP, wxEVT_MIDDLE_UP, wxEVT_RIGHT_UP}) Bind(type, &PcbCanvas::OnMouseUp, this);
    Bind(wxEVT_MOTION, &PcbCanvas::OnMouseMove, this);
    Bind(wxEVT_MOUSEWHEEL, &PcbCanvas::OnMouseWheel, this);
    Bind(wxEVT_KEY_DOWN, &PcbCanvas::OnKeyDown, this);
    Bind(wxEVT_MOUSE_CAPTURE_LOST, [this](wxMouseCaptureLostEvent&) { m_dragging = m_zoomAreaActive = false; });
    Bind(wxEVT_ENTER_WINDOW, [this](wxMouseEvent&) { SetCursor(wxCursor(wxCURSOR_CROSS)); });
}

// --- View transform ----------------------------------------------------------

Vec2 PcbCanvas::ToBoard(const wxPoint& screen) const
{
    return {(screen.x - m_offset.m_x) / m_scale, (screen.y - m_offset.m_y) / m_scale};
}

wxPoint2DDouble PcbCanvas::ToScreen(Vec2 board) const
{
    return {board.x * m_scale + m_offset.m_x, board.y * m_scale + m_offset.m_y};
}

void PcbCanvas::ZoomAt(const wxPoint& screen, double factor)
{
    const Vec2 anchor = ToBoard(screen);
    m_scale = std::clamp(m_scale * factor, kMinScale, kMaxScale);
    m_offset.m_x = screen.x - anchor.x * m_scale;
    m_offset.m_y = screen.y - anchor.y * m_scale;
    m_needsFit = m_fitted = false;
    Refresh(false);
}

void PcbCanvas::ZoomIn()
{
    const wxSize size = GetClientSize();
    ZoomAt(wxPoint(size.x / 2, size.y / 2), 1.25);
}

void PcbCanvas::ZoomOut()
{
    const wxSize size = GetClientSize();
    ZoomAt(wxPoint(size.x / 2, size.y / 2), 1.0 / 1.25);
}

void PcbCanvas::ZoomToFit()
{
    const wxSize size = GetClientSize();
    if (!m_board || size.x <= 0 || size.y <= 0) {
        m_needsFit = true; // once there is a window to fit into
        return;
    }
    BBox box = m_board->GetOutlineBoundingBox();
    if (!box.IsValid()) box = m_board->GetBoundingBox();
    if (!box.IsValid() || box.Width() <= 0 || box.Height() <= 0) return;
    box.Inflate(0.04 * std::max(box.Width(), box.Height()));
    m_scale = std::clamp(std::min(size.x / box.Width(), size.y / box.Height()), kMinScale, kMaxScale);
    const Vec2 c = box.Center();
    m_offset.m_x = size.x * 0.5 - c.x * m_scale;
    m_offset.m_y = size.y * 0.5 - c.y * m_scale;
    m_needsFit = false;
    m_fitted = true;
    Refresh(false);
}

void PcbCanvas::EnterZoomAreaMode()
{
    m_zoomAreaMode = true;
    SetStatus("Drag a rectangle to zoom into", 0);
}

// --- Content -----------------------------------------------------------------

void PcbCanvas::SetPcbData(const PcbData* data)
{
    const bool sameBoard = data && m_board && data->GetOutlineBoundingBox().Center() == m_board->GetOutlineBoundingBox().Center();
    m_board = data;
    m_highlightNet = kNoNet;
    if (!sameBoard) {
        m_ratsnestNets.clear();
        m_ratsnest.clear();
        m_needsFit = true;
        ZoomToFit();
    }
    Refresh(false);
}

void PcbCanvas::SetRatsnestNets(const std::vector<int>& nets)
{
    m_ratsnestNets = nets;
    m_ratsnest.clear();
    if (m_board) {
        std::map<int, std::vector<Vec2>> padsByNet;
        for (const PcbPad& pad : m_board->GetPads()) padsByNet[pad.netCode].push_back(pad.pos);
        for (int net : nets) {
            const auto edges = SpanningTreeEdges(padsByNet[net]);
            m_ratsnest.insert(m_ratsnest.end(), edges.begin(), edges.end());
        }
    }
    Refresh(false);
}

void PcbCanvas::HighlightNet(int netCode)
{
    m_highlightNet = netCode;
    if (m_board && netCode != kNoNet) {
        int pads = 0;
        for (const PcbPad& pad : m_board->GetPads()) pads += pad.netCode == netCode ? 1 : 0;
        SetStatus(wxString::Format("Net %s: %d pads%s", wxString::FromUTF8(m_board->GetNetName(netCode)), pads,
                                   std::count(m_ratsnestNets.begin(), m_ratsnestNets.end(), netCode)
                                       ? ", not fully routed"
                                       : ""),
                  0);
    }
    Refresh(false);
}

int PcbCanvas::NetAt(Vec2 p) const
{
    if (!m_board) return kNoNet;
    const auto& names = m_board->GetCopperLayerNames();
    auto visible = [&](int layer) { return m_layerColors.IsVisible(wxString::FromUTF8(names[layer])); };
    const double slop = 3.0 / m_scale; // a few pixels of tolerance
    // Top layer first, as drawn.
    for (int layer = 0; layer < m_board->GetCopperLayerCount(); ++layer) {
        if (!visible(layer)) continue;
        for (const PcbPad& pad : m_board->GetPads()) {
            if (pad.netCode != kNoNet && IsOnLayer(pad.layers, layer) && pad.Contains(p, slop)) return pad.netCode;
        }
        for (const PcbVia& via : m_board->GetVias()) {
            if (via.netCode != kNoNet && Distance(via.pos, p) <= via.diameter * 0.5 + slop) return via.netCode;
        }
        for (const PcbTrack& track : m_board->GetTracks()) {
            if (track.layer == layer && track.netCode != kNoNet &&
                DistancePointToSegment(p, track.start, track.end) <= track.width * 0.5 + slop) {
                return track.netCode;
            }
        }
    }
    return kNoNet;
}

// --- Drawing -----------------------------------------------------------------

void PcbCanvas::OnPaint(wxPaintEvent&)
{
    wxAutoBufferedPaintDC dc(this);
    dc.SetBackground(wxBrush(m_bgColour));
    dc.Clear();
    const wxSize size = GetClientSize();
    if (m_needsFit && m_board && size.x > 0 && size.y > 0) {
        ZoomToFit();
    }
    if (!m_board || (m_board->GetPads().empty() && m_board->GetTracks().empty() && m_board->GetOutline().empty())) {
        dc.SetTextForeground(m_textColour);
        dc.DrawText("Open a KiCad PCB file (File > Open) to view it.", 20, 20);
        return;
    }

    wxGraphicsRenderer* renderer = nullptr;
#if wxUSE_GRAPHICS_DIRECT2D
    renderer = wxGraphicsRenderer::GetDirect2DRenderer();
#endif
    if (!renderer) renderer = wxGraphicsRenderer::GetDefaultRenderer();
    std::unique_ptr<wxGraphicsContext> gc(renderer->CreateContextFromUnknownDC(dc));
    if (!gc) return;
    gc->SetAntialiasMode(wxANTIALIAS_DEFAULT);
    // Draw in board millimetres from here on.
    gc->Translate(m_offset.m_x, m_offset.m_y);
    gc->Scale(m_scale, m_scale);
    const double px = 1.0 / m_scale; // one pixel in mm

    // Only items touching the window are drawn.
    BBox view;
    view.Expand(ToBoard(wxPoint(0, 0)));
    view.Expand(ToBoard(wxPoint(size.x, size.y)));
    view.Inflate(2 * px);

    const PcbData& board = *m_board;
    const bool highlighting = m_highlightNet != kNoNet;
    auto alphaFor = [&](int net) -> unsigned char {
        if (!highlighting) return 255;
        return net == m_highlightNet ? 255 : 55;
    };

    // Copper, bottom layer first so F.Cu ends up on top. Within a layer, items
    // are batched into one path per (colour, width) to keep draw calls few.
    const auto& names = board.GetCopperLayerNames();
    for (int layer = board.GetCopperLayerCount() - 1; layer >= 0; --layer) {
        const wxString name = wxString::FromUTF8(names[layer]);
        if (!m_layerColors.IsVisible(name)) continue;
        const wxColour colour = m_layerColors.GetColour(name, m_isNightMode);

        // Zone outlines (pours and keepouts), dashed.
        gc->SetBrush(*wxTRANSPARENT_BRUSH);
        for (const PcbZone& zone : board.GetZones()) {
            if (!IsOnLayer(zone.layers, layer) || zone.outline.size() < 3) continue;
            gc->SetPen(gc->CreatePen(wxGraphicsPenInfo(WithAlpha(colour, zone.isKeepout ? 120 : alphaFor(zone.netCode) / 2))
                           .Width(1.2 * px)
                           .Style(wxPENSTYLE_SHORT_DASH)));
            wxGraphicsPath path = gc->CreatePath();
            path.MoveToPoint(zone.outline[0].x, zone.outline[0].y);
            for (size_t i = 1; i < zone.outline.size(); ++i) path.AddLineToPoint(zone.outline[i].x, zone.outline[i].y);
            path.CloseSubpath();
            gc->StrokePath(path);
        }

        // Tracks.
        std::map<std::pair<double, unsigned char>, wxGraphicsPath> tracks;
        for (const PcbTrack& track : board.GetTracks()) {
            if (track.layer != layer || !Overlaps(SegmentBox(track.start, track.end, track.width * 0.5), view)) continue;
            auto key = std::make_pair(track.width, alphaFor(track.netCode));
            auto it = tracks.find(key);
            if (it == tracks.end()) it = tracks.emplace(key, gc->CreatePath()).first;
            it->second.MoveToPoint(track.start.x, track.start.y);
            it->second.AddLineToPoint(track.end.x, track.end.y);
        }
        for (auto& [key, path] : tracks) {
            gc->SetPen(gc->CreatePen(wxGraphicsPenInfo(WithAlpha(colour, key.second)).Width(std::max(key.first, px)).Cap(wxCAP_ROUND).Join(wxJOIN_ROUND)));
            gc->StrokePath(path);
        }

        // Pads.
        std::map<unsigned char, wxGraphicsPath> pads;
        for (const PcbPad& pad : board.GetPads()) {
            if (pad.type == PadType::NpThroughHole || !IsOnLayer(pad.layers, layer)) continue;
            if (!Overlaps(pad.GetBoundingBox(), view)) continue;
            const auto poly = pad.GetPolygon();
            if (poly.size() < 3) continue;
            auto it = pads.find(alphaFor(pad.netCode));
            if (it == pads.end()) it = pads.emplace(alphaFor(pad.netCode), gc->CreatePath()).first;
            it->second.MoveToPoint(poly[0].x, poly[0].y);
            for (size_t i = 1; i < poly.size(); ++i) it->second.AddLineToPoint(poly[i].x, poly[i].y);
            it->second.CloseSubpath();
        }
        gc->SetPen(*wxTRANSPARENT_PEN);
        for (auto& [alpha, path] : pads) {
            gc->SetBrush(wxBrush(WithAlpha(colour, alpha)));
            gc->FillPath(path);
        }
    }

    // Vias, then drill holes.
    auto circles = [&](auto&& each) {
        std::map<unsigned char, wxGraphicsPath> paths;
        each([&](Vec2 c, double r, unsigned char alpha) {
            BBox box;
            box.Expand(c);
            box.Inflate(r);
            if (!Overlaps(box, view)) return;
            auto it = paths.find(alpha);
            if (it == paths.end()) it = paths.emplace(alpha, gc->CreatePath()).first;
            it->second.AddCircle(c.x, c.y, r);
        });
        return paths;
    };
    gc->SetPen(*wxTRANSPARENT_PEN);
    if (m_layerColors.IsVisible("Via")) {
        const wxColour colour = m_layerColors.GetColour("Via", m_isNightMode);
        auto paths = circles([&](auto add) {
            for (const PcbVia& via : board.GetVias()) add(via.pos, via.diameter * 0.5, alphaFor(via.netCode));
        });
        for (auto& [alpha, path] : paths) {
            gc->SetBrush(wxBrush(WithAlpha(colour, alpha)));
            gc->FillPath(path);
        }
    }
    if (m_layerColors.IsVisible("Hole")) {
        gc->SetBrush(wxBrush(m_layerColors.GetColour("Hole", m_isNightMode)));
        auto paths = circles([&](auto add) {
            for (const PcbPad& pad : board.GetPads()) {
                if (pad.HasHole()) add(pad.pos, std::min(pad.drill.x, pad.drill.y) * 0.5, 255);
            }
            for (const PcbVia& via : board.GetVias()) add(via.pos, via.drill * 0.5, 255);
        });
        for (auto& [alpha, path] : paths) gc->FillPath(path);
    }

    // Board outline.
    if (m_layerColors.IsVisible("Edge.Cuts")) {
        wxGraphicsPath path = gc->CreatePath();
        for (const PcbOutlineEdge& edge : board.GetOutline()) {
            path.MoveToPoint(edge.start.x, edge.start.y);
            path.AddLineToPoint(edge.end.x, edge.end.y);
        }
        gc->SetPen(gc->CreatePen(wxGraphicsPenInfo(m_layerColors.GetColour("Edge.Cuts", m_isNightMode)).Width(1.5 * px)));
        gc->StrokePath(path);
    }

    // Ratsnest of unrouted nets: dashed lines between their pads.
    if (!m_ratsnest.empty()) {
        wxGraphicsPath path = gc->CreatePath();
        for (const auto& [a, b] : m_ratsnest) {
            path.MoveToPoint(a.x, a.y);
            path.AddLineToPoint(b.x, b.y);
        }
        gc->SetPen(gc->CreatePen(wxGraphicsPenInfo(m_isNightMode ? wxColour(255, 255, 255, 220) : wxColour(0, 0, 0, 220))
                       .Width(1.5 * px)
                       .Style(wxPENSTYLE_LONG_DASH)));
        gc->StrokePath(path);
    }

    // Zoom-to-area rubber band, in screen pixels.
    if (m_zoomAreaActive) {
        gc->SetTransform(gc->CreateMatrix());
        gc->SetPen(gc->CreatePen(wxGraphicsPenInfo(m_textColour).Width(1).Style(wxPENSTYLE_DOT)));
        gc->SetBrush(wxBrush(wxColour(128, 128, 128, 40)));
        gc->DrawRectangle(std::min(m_pressPos.x, m_lastPos.x), std::min(m_pressPos.y, m_lastPos.y),
                          std::abs(m_lastPos.x - m_pressPos.x), std::abs(m_lastPos.y - m_pressPos.y));
    }
}

void PcbCanvas::OnSize(wxSizeEvent& event)
{
    if (m_needsFit || m_fitted) ZoomToFit();
    Refresh(false);
    event.Skip();
}

// --- Mouse and keyboard ------------------------------------------------------

void PcbCanvas::OnMouseDown(wxMouseEvent& event)
{
    SetFocus();
    m_pressPos = m_lastPos = event.GetPosition();
    m_dragging = false;
    m_zoomAreaActive = m_zoomAreaMode && event.LeftDown();
    if (!HasCapture()) CaptureMouse();
}

void PcbCanvas::OnMouseMove(wxMouseEvent& event)
{
    const wxPoint pos = event.GetPosition();
    if (HasCapture() && event.Dragging()) {
        if (!m_dragging && (std::abs(pos.x - m_pressPos.x) > kDragThreshold ||
                            std::abs(pos.y - m_pressPos.y) > kDragThreshold)) {
            m_dragging = true;
        }
        if (m_dragging && !m_zoomAreaActive) { // pan with any button
            m_offset.m_x += pos.x - m_lastPos.x;
            m_offset.m_y += pos.y - m_lastPos.y;
            m_needsFit = m_fitted = false;
        }
        m_lastPos = pos;
        Refresh(false);
    }
    const Vec2 p = ToBoard(pos);
    SetStatus(wxString::Format("X %.3f mm, Y %.3f mm | %.1f px/mm", p.x, p.y, m_scale), 1);
}

void PcbCanvas::OnMouseUp(wxMouseEvent& event)
{
    if (HasCapture()) ReleaseMouse();
    const wxPoint pos = event.GetPosition();
    if (m_zoomAreaActive) {
        m_zoomAreaActive = m_zoomAreaMode = false;
        const int w = std::abs(pos.x - m_pressPos.x), h = std::abs(pos.y - m_pressPos.y);
        const wxSize size = GetClientSize();
        if (w > kDragThreshold && h > kDragThreshold) {
            const Vec2 a = ToBoard(m_pressPos), b = ToBoard(pos);
            m_scale = std::clamp(0.95 * std::min(size.x / std::abs(b.x - a.x), size.y / std::abs(b.y - a.y)),
                                 kMinScale, kMaxScale);
            const Vec2 c = (a + b) * 0.5;
            m_offset.m_x = size.x * 0.5 - c.x * m_scale;
            m_offset.m_y = size.y * 0.5 - c.y * m_scale;
            m_needsFit = m_fitted = false;
        }
        SetStatus("", 0);
        Refresh(false);
        wxCommandEvent done(EVT_ZOOM_AREA_COMPLETE, GetId());
        done.SetEventObject(this);
        wxPostEvent(GetParent(), done);
        return;
    }
    // A left click (no drag) selects the net under the cursor, or clears the selection.
    if (event.LeftUp() && !m_dragging) {
        const int net = NetAt(ToBoard(pos));
        if (net == kNoNet) SetStatus("", 0);
        HighlightNet(net == m_highlightNet ? kNoNet : net);
    }
    m_dragging = false;
}

void PcbCanvas::OnMouseWheel(wxMouseEvent& event)
{
    const double steps = static_cast<double>(event.GetWheelRotation()) / std::max(1, event.GetWheelDelta());
    ZoomAt(event.GetPosition(), std::pow(1.15, steps));
}

void PcbCanvas::OnKeyDown(wxKeyEvent& event)
{
    const double step = 60.0;
    switch (event.GetKeyCode()) {
    case WXK_LEFT: m_offset.m_x += step; break;
    case WXK_RIGHT: m_offset.m_x -= step; break;
    case WXK_UP: m_offset.m_y += step; break;
    case WXK_DOWN: m_offset.m_y -= step; break;
    case '+':
    case '=':
    case WXK_NUMPAD_ADD: ZoomIn(); return;
    case '-':
    case WXK_NUMPAD_SUBTRACT: ZoomOut(); return;
    case WXK_HOME: ZoomToFit(); return;
    case WXK_ESCAPE:
        m_zoomAreaMode = m_zoomAreaActive = false;
        HighlightNet(kNoNet);
        SetStatus("", 0);
        event.Skip(); // the frame may also use Esc (cancel routing)
        return;
    default: event.Skip(); return;
    }
    m_needsFit = m_fitted = false;
    Refresh(false);
}

void PcbCanvas::SetStatus(const wxString& text, int field) const
{
    if (auto* frame = wxDynamicCast(wxGetTopLevelParent(const_cast<PcbCanvas*>(this)), wxFrame)) {
        if (frame->GetStatusBar() && field < frame->GetStatusBar()->GetFieldsCount()) frame->SetStatusText(text, field);
    }
}

// --- Theme and sessions ------------------------------------------------------

void PcbCanvas::SetNightMode(bool nightMode)
{
    m_isNightMode = nightMode;
    m_bgColour = nightMode ? wxColour(24, 26, 30) : wxColour(245, 245, 242);
    m_textColour = nightMode ? wxColour(210, 210, 210) : *wxBLACK;
    SetBackgroundColour(m_bgColour);
    Refresh(false);
}

void PcbCanvas::SaveFile(const wxString& path)
{
    wxTextFile file;
    if (!file.Create(path) && !file.Open(path)) {
        wxLogError("Failed to create or open session file '%s'.", path);
        return;
    }
    file.Clear();
    file.AddLine("// GPU_Autorouter routing session (view settings)");
    file.AddLine(wxString::Format("Scale=%.6f", m_scale));
    file.AddLine(wxString::Format("NightMode=%d", m_isNightMode ? 1 : 0));
    file.Write();
    file.Close();
    SetStatus("Session saved to " + path, 0);
}

SessionState PcbCanvas::LoadFile(const wxString& path)
{
    SessionState state;
    wxTextFile file(path);
    if (!file.Open()) {
        wxLogError("Failed to open session file '%s'.", path);
        return state;
    }
    for (size_t i = 0; i < file.GetLineCount(); ++i) {
        const wxString& line = file.GetLine(i);
        if (line.StartsWith("Scale=")) {
            line.AfterFirst('=').ToCDouble(&state.scale);
        } else if (line.StartsWith("NightMode=")) {
            long value = 0;
            line.AfterFirst('=').ToLong(&value);
            state.isNightMode = value == 1;
        }
    }
    state.loaded = true;
    return state;
}

void PcbCanvas::ApplySessionState(const SessionState& state)
{
    SetNightMode(state.isNightMode);
    if (state.scale > 0) {
        const wxSize size = GetClientSize();
        ZoomAt(wxPoint(size.x / 2, size.y / 2), state.scale / m_scale);
    }
}
