#include "gui/PcbCanvas.h"
#include <wx/dcbuffer.h> // For wxBufferedPaintDC
#include <wx/textfile.h> // For wxTextFile
#include <wx/settings.h> // For wxSystemSettings
#include <algorithm>

std::vector<wxString> PcbCanvas::GetDisplayLayerNames(const PcbData& board)
{
    std::vector<wxString> names;
    for (const auto& name : board.GetCopperLayerNames()) {
        names.push_back(wxString::FromUTF8(name));
    }
    names.push_back("Edge.Cuts");
    names.push_back("Via");
    names.push_back("Hole");
    return names;
}

// Define the custom event type
wxDEFINE_EVENT(EVT_ZOOM_AREA_COMPLETE, wxCommandEvent);

PcbCanvas::PcbCanvas(wxWindow* parent)
    : wxScrolled<wxPanel>(parent, wxID_ANY)
{
    m_pcbDataPtr = nullptr;
    m_isNightMode = false;
    m_isZoomingArea = false;
    SetBackgroundStyle(wxBG_STYLE_PAINT); // Use custom paint handler to reduce flicker.

    SetNightMode(false); // Initialize with light mode colors
    m_scale = 1.0;

    // Set up scrolling. The virtual size is the total area we can scroll over.
    // We'll update this when a PCB is loaded. For now, a large default.
    SetVirtualSize(2000, 2000);
    SetScrollRate(1, 1); // 1 pixel per scroll unit for easier calculations.

    // Bind events to their handlers
    Bind(wxEVT_PAINT, &PcbCanvas::OnPaint, this);
    Bind(wxEVT_LEFT_DOWN, &PcbCanvas::OnMouseDown, this);
    Bind(wxEVT_LEFT_UP, &PcbCanvas::OnMouseUp, this);
    Bind(wxEVT_MOTION, &PcbCanvas::OnMouseMove, this);
    Bind(wxEVT_MOUSEWHEEL, &PcbCanvas::OnMouseWheel, this);
    Bind(wxEVT_KEY_DOWN, &PcbCanvas::OnKeyDown, this);
    Bind(wxEVT_ENTER_WINDOW, &PcbCanvas::OnEnterWindow, this);
    Bind(wxEVT_LEAVE_WINDOW, &PcbCanvas::OnLeaveWindow, this);
}

void PcbCanvas::LoadSesFile(const wxString& path)
{
    // Placeholder for actual SES file parsing logic.
    wxFrame* parentFrame = wxDynamicCast(GetParent(), wxFrame);
    if (parentFrame)
    {
        parentFrame->SetStatusText("Loaded SES file: " + path);
    }
    Refresh();
}

void PcbCanvas::SaveFile(const wxString& path)
{
    // In a real implementation, you would serialize your PCB data
    // (layers, tracks, pads, nets, etc.) into your neutral format.
    wxTextFile file;
    if (!file.Create(path) && !file.Open(path))
    {
        wxLogError("Failed to create or open session file '%s'.", path);
        return;
    }

    file.AddLine("// Placeholder for neutral PCB routing session data");
    file.AddLine(wxString::Format("Scale=%.4f", m_scale));

    // Check if night mode is active by comparing background color
    bool isNightMode = (m_bgColour == wxColour(50, 50, 50));
    file.AddLine(wxString::Format("NightMode=%d", isNightMode));

    file.Write();
    file.Close();

    wxFrame* parentFrame = wxDynamicCast(GetParent(), wxFrame);
    if (parentFrame)
    {
        parentFrame->SetStatusText("Session saved to: " + path, 0);
    }
}

SessionState PcbCanvas::LoadFile(const wxString& path)
{
    SessionState state;
    wxTextFile file(path);
    if (!file.Open())
    {
        wxLogError("Failed to open session file '%s'.", path);
        return state;
    }

    for (size_t i = 0; i < file.GetLineCount(); ++i)
    {
        const wxString& line = file.GetLine(i);
        if (line.StartsWith("Scale="))
        {
            line.AfterFirst('=').ToDouble(&state.scale);
        }
        else if (line.StartsWith("NightMode="))
        {
            long nightModeVal = 0;
            line.AfterFirst('=').ToLong(&nightModeVal);
            state.isNightMode = (nightModeVal == 1);
        }
    }

    state.loaded = true;
    return state;
}

void PcbCanvas::ApplySessionState(const SessionState& state)
{
    m_scale = state.scale;
    SetNightMode(state.isNightMode);
    Refresh();
}

void PcbCanvas::SetNightMode(bool nightMode)
{
    m_isNightMode = nightMode;
    if (nightMode)
    {
        m_bgColour = wxColour(50, 50, 50);
        m_gridColour = wxColour(80, 80, 80);
        m_textColour = wxColour(200, 200, 200);
    }
    else
    {
        m_bgColour = wxSystemSettings::GetColour(wxSYS_COLOUR_APPWORKSPACE);
        m_gridColour = wxColour(192, 192, 192); // Standard grey
        m_textColour = *wxBLACK;
    }
    SetBackgroundColour(m_bgColour);
    Refresh();
}

void PcbCanvas::ZoomIn()
{
    double zoomFactor = 1.25;
    wxSize clientSize = GetClientSize();
    // Zoom towards the center of the current view
    wxPoint mousePos = wxPoint(clientSize.x / 2, clientSize.y / 2);

    wxPoint logicalPos = CalcUnscrolledPosition(mousePos);
    wxPoint viewStart = GetViewStart();
    double oldScale = m_scale;
    m_scale *= zoomFactor;

    wxPoint newViewStart;
    newViewStart.x = logicalPos.x - (mousePos.x / m_scale);
    newViewStart.y = logicalPos.y - (mousePos.y / m_scale);

    Scroll(newViewStart);
    Refresh(false);
}

void PcbCanvas::ZoomOut()
{
    double zoomFactor = 1.25;
    wxSize clientSize = GetClientSize();
    wxPoint mousePos = wxPoint(clientSize.x / 2, clientSize.y / 2);

    wxPoint logicalPos = CalcUnscrolledPosition(mousePos);
    wxPoint viewStart = GetViewStart();
    double oldScale = m_scale;
    m_scale /= zoomFactor;

    wxPoint newViewStart;
    newViewStart.x = logicalPos.x - (mousePos.x / m_scale);
    newViewStart.y = logicalPos.y - (mousePos.y / m_scale);

    Scroll(newViewStart);
    Refresh(false);
}

void PcbCanvas::EnterZoomAreaMode()
{
    m_isZoomingArea = true;
    SetCursor(wxCursor(wxCURSOR_CROSS));
}

void PcbCanvas::OnPaint(wxPaintEvent& event)
{
    // Use a buffered DC to reduce flicker, especially on Windows.
    wxBufferedPaintDC dc(this);

    // Explicitly clear the buffer with our background color first.
    // This prevents "ghosting" when panning or zooming because the
    // buffer is not automatically cleared on all platforms.
    dc.SetBackground(wxBrush(m_bgColour));
    dc.Clear();

    OnDraw(dc);
}

void PcbCanvas::OnDraw(wxDC& dc)
{
    // This is our main drawing method.
    // It's vital to prepare the DC for the current scroll position.
    DoPrepareDC(dc);

    // Apply the zoom scale to the device context.
    dc.SetUserScale(m_scale, m_scale);

    const double pcb_scale = 10.0; // Scale factor: 10 pixels per mm
    auto toDev = [pcb_scale](Vec2 p) {
        return wxPoint(wxRound(p.x * pcb_scale), wxRound(p.y * pcb_scale));
    };
    auto drawPolygon = [&](const std::vector<Vec2>& poly) {
        if (poly.size() < 3) return;
        std::vector<wxPoint> points;
        points.reserve(poly.size());
        for (const Vec2& p : poly) points.push_back(toDev(p));
        dc.DrawPolygon(static_cast<int>(points.size()), points.data());
    };

    const PcbData* board = m_pcbDataPtr;
    if (!board || (board->GetTracks().empty() && board->GetPads().empty() &&
                   board->GetVias().empty() && board->GetOutline().empty()))
    {
        // Draw placeholder text if no file is loaded
        dc.SetFont(*wxNORMAL_FONT);
        dc.SetTextForeground(m_textColour);
        dc.DrawText("Open a KiCad PCB file to view.", 20, 20);
    }
    else
    {
        wxBrush oldBrush = dc.GetBrush();
        wxPen oldPen = dc.GetPen();

        // --- 1. Copper, drawn from the bottom layer up so F.Cu ends on top ---
        const auto& layerNames = board->GetCopperLayerNames();
        for (int layer = board->GetCopperLayerCount() - 1; layer >= 0; --layer)
        {
            const wxString layerName = wxString::FromUTF8(layerNames[layer]);
            if (!m_layerColors.IsVisible(layerName)) continue;
            const wxColour colour = m_layerColors.GetColour(layerName, m_isNightMode);

            // Zone outlines (pour areas), lightened so tracks stay readable.
            dc.SetPen(wxPen(colour, 1, wxPENSTYLE_SHORT_DASH));
            dc.SetBrush(*wxTRANSPARENT_BRUSH);
            for (const auto& zone : board->GetZones()) {
                if (IsOnLayer(zone.layers, layer)) drawPolygon(zone.outline);
            }

            for (const auto& track : board->GetTracks()) {
                if (track.layer != layer) continue;
                wxPen pen(colour, std::max(1, wxRound(track.width * pcb_scale)), wxPENSTYLE_SOLID);
                pen.SetCap(wxCAP_ROUND);
                dc.SetPen(pen);
                dc.DrawLine(toDev(track.start), toDev(track.end));
            }

            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.SetBrush(wxBrush(colour));
            for (const auto& pad : board->GetPads()) {
                if (pad.type == PadType::NpThroughHole || !IsOnLayer(pad.layers, layer)) continue;
                drawPolygon(pad.GetPolygon());
            }
        }

        // --- 2. Vias ---
        if (m_layerColors.IsVisible("Via")) {
            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.SetBrush(wxBrush(m_layerColors.GetColour("Via", m_isNightMode)));
            for (const auto& via : board->GetVias()) {
                dc.DrawCircle(toDev(via.pos), wxRound(via.diameter * 0.5 * pcb_scale));
            }
        }

        // --- 3. Drill holes (pads and vias) ---
        if (m_layerColors.IsVisible("Hole")) {
            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.SetBrush(wxBrush(m_layerColors.GetColour("Hole", m_isNightMode)));
            for (const auto& pad : board->GetPads()) {
                if (pad.HasHole()) {
                    dc.DrawCircle(toDev(pad.pos), wxRound(std::min(pad.drill.x, pad.drill.y) * 0.5 * pcb_scale));
                }
            }
            for (const auto& via : board->GetVias()) {
                dc.DrawCircle(toDev(via.pos), wxRound(via.drill * 0.5 * pcb_scale));
            }
        }

        // --- 4. Board outline (last, so it's on top of everything) ---
        if (m_layerColors.IsVisible("Edge.Cuts")) {
            dc.SetPen(wxPen(m_layerColors.GetColour("Edge.Cuts", m_isNightMode), std::max(1, wxRound(2 / m_scale))));
            for (const auto& edge : board->GetOutline()) {
                dc.DrawLine(toDev(edge.start), toDev(edge.end));
            }
        }
        dc.SetBrush(oldBrush);
        dc.SetPen(oldPen);

        // --- 6. Draw Zoom-to-Area rubber band overlay ---
        if (m_isZoomingArea && (m_zoomAreaRect.width != 0 || m_zoomAreaRect.height != 0))
        {
            // The rubber band rect is in screen coordinates. We need to draw it on the DC
            // which is scrolled and scaled. We can convert the screen rect to logical coordinates.
            wxPoint scroll = GetViewStart();
            wxRect logicalRect;
            logicalRect.x = (m_zoomAreaRect.x + scroll.x) / m_scale;
            logicalRect.y = (m_zoomAreaRect.y + scroll.y) / m_scale;
            logicalRect.width = m_zoomAreaRect.width / m_scale;
            logicalRect.height = m_zoomAreaRect.height / m_scale;

            dc.SetPen(wxPen(*wxWHITE, 2 / m_scale, wxPENSTYLE_DOT));
            dc.DrawRectangle(logicalRect);
        }
    }
}

void PcbCanvas::SetPcbData(const PcbData* data)
{
    m_pcbDataPtr = data;
    UpdateVirtualSize();
    Refresh();
}

void PcbCanvas::ZoomToFit()
{
    if (!m_pcbDataPtr || !m_pcbDataPtr->GetBoundingBox().IsValid()) return;

    BBox bbox = m_pcbDataPtr->GetBoundingBox();
    wxSize clientSize = GetClientSize();

    // Add some padding
    bbox.Inflate(std::max(bbox.Width(), bbox.Height()) * 0.05);

    if (bbox.Width() <= 0 || bbox.Height() <= 0 || clientSize.x <= 0 || clientSize.y <= 0) return;

    const double pcb_to_pixels = 10.0;
    double scaleX = clientSize.x / (bbox.Width() * pcb_to_pixels);
    double scaleY = clientSize.y / (bbox.Height() * pcb_to_pixels);

    m_scale = std::min(scaleX, scaleY);

    // Center the view on the bounding box
    const Vec2 bboxCenter = bbox.Center();
    wxPoint scrollTarget = wxPoint(bboxCenter.x * pcb_to_pixels * m_scale - clientSize.x / 2,
                                   bboxCenter.y * pcb_to_pixels * m_scale - clientSize.y / 2);
    Scroll(scrollTarget);
    Refresh();
}

void PcbCanvas::UpdateVirtualSize()
{
    if (!m_pcbDataPtr) return;

    const double pcb_scale = 10.0; // Scale factor: 10 pixels per mm
    BBox bbox = m_pcbDataPtr->GetBoundingBox();
    if (!bbox.IsValid()) return;
    bbox.Inflate(10.0);
    SetVirtualSize(wxRound(bbox.maxX * pcb_scale), wxRound(bbox.maxY * pcb_scale));
}

void PcbCanvas::OnMouseDown(wxMouseEvent& event)
{
    SetFocus(); // Capture keyboard focus on click.
    if (m_isZoomingArea)
    {
        m_zoomAreaStart = event.GetPosition();
        m_zoomAreaRect.SetPosition(m_zoomAreaStart);
        m_zoomAreaRect.SetSize(wxSize(0, 0));
        CaptureMouse();
    }
    else
    {
        m_panStartPos = event.GetPosition();
        CaptureMouse();
    }
}

void PcbCanvas::OnMouseUp(wxMouseEvent& event)
{
    if (HasCapture()) ReleaseMouse();

    if (m_isZoomingArea)
    {
        // Manually normalize the rectangle to ensure width/height are positive.
        // The Normalize() method can be problematic with some compiler setups.
        wxRect screenRect = m_zoomAreaRect;
        if (screenRect.width < 0) {
            screenRect.x += screenRect.width;
            screenRect.width = -screenRect.width;
        }
        if (screenRect.height < 0) {
            screenRect.y += screenRect.height;
            screenRect.height = -screenRect.height;
        }

        if (screenRect.width > 5 && screenRect.height > 5)
        {
            // Convert screen rect to logical rect (in mm * pcb_scale units)
            wxPoint scroll = GetViewStart();
            wxPoint2DDouble logicalTopLeft((screenRect.GetLeft() + scroll.x) / m_scale, (screenRect.GetTop() + scroll.y) / m_scale);
            wxPoint2DDouble logicalBottomRight((screenRect.GetRight() + scroll.x) / m_scale, (screenRect.GetBottom() + scroll.y) / m_scale);
            wxRect2DDouble logicalRect(logicalTopLeft.m_x, logicalTopLeft.m_y, logicalBottomRight.m_x - logicalTopLeft.m_x, logicalBottomRight.m_y - logicalTopLeft.m_y);

            // Zoom to this logical rect
            wxSize clientSize = GetClientSize();
            double scaleX = clientSize.x / logicalRect.m_width;
            double scaleY = clientSize.y / logicalRect.m_height;
            m_scale = std::min(scaleX, scaleY) * 0.95; // 5% padding

            wxPoint2DDouble rectCenter(logicalRect.m_x + logicalRect.m_width / 2.0, logicalRect.m_y + logicalRect.m_height / 2.0);
            wxPoint scrollTarget = wxPoint(rectCenter.m_x * m_scale - clientSize.x / 2,
                                           rectCenter.m_y * m_scale - clientSize.y / 2);
            Scroll(scrollTarget);
        }

        m_isZoomingArea = false;
        m_zoomAreaRect = wxRect();
        SetCursor(wxCURSOR_CROSS);
        Refresh();

        // Notify the parent frame to untoggle the button
        wxCommandEvent zoomCompleteEvent(EVT_ZOOM_AREA_COMPLETE, GetId());
        zoomCompleteEvent.SetEventObject(this);
        wxPostEvent(GetParent(), zoomCompleteEvent);
    }
}

void PcbCanvas::OnMouseMove(wxMouseEvent& event)
{
    // Update logical mouse position for status bar
    m_mouseLogicalPos = CalcUnscrolledPosition(event.GetPosition());

    // Panning logic
    if (event.Dragging() && event.LeftIsDown()) {
        wxPoint delta = event.GetPosition() - m_panStartPos;
        Scroll(GetViewStart().x - delta.x, GetViewStart().y - delta.y);
    }

    if (m_isZoomingArea && event.Dragging() && event.LeftIsDown())
    {
        m_zoomAreaRect.SetBottomRight(event.GetPosition());
        Refresh();
    }

    // Update status bar with coordinates
    wxFrame* parentFrame = wxDynamicCast(GetParent(), wxFrame);
    if (parentFrame)
    {
        wxString coords;
        coords.Printf("X: %d, Y: %d | Zoom: %.2f%%", m_mouseLogicalPos.x, m_mouseLogicalPos.y, m_scale * 100);
        parentFrame->SetStatusText(coords, 1); // Set text for the second field
    }
}

void PcbCanvas::OnMouseWheel(wxMouseEvent& event)
{
    double zoomFactor = 1.1;
    wxPoint mousePos = event.GetPosition();

    // If we are in zoom-to-area mode, cancel it on wheel zoom
    if (m_isZoomingArea) {
        m_isZoomingArea = false;
        SetCursor(wxCURSOR_CROSS);
    }

    // The logical position on the virtual canvas that is under the mouse
    wxPoint logicalPos = CalcUnscrolledPosition(mousePos);
    wxPoint viewStart = GetViewStart();

    double oldScale = m_scale;

    if (event.GetWheelRotation() > 0)
    {
        m_scale *= zoomFactor;
    }
    else
    {
        m_scale /= zoomFactor;
    }

    // Calculate the new view start to keep the point under the mouse stationary
    wxPoint newViewStart;
    newViewStart.x = logicalPos.x + (viewStart.x - logicalPos.x) * (oldScale / m_scale);
    newViewStart.y = logicalPos.y + (viewStart.y - logicalPos.y) * (oldScale / m_scale);

    Scroll(newViewStart);
    Refresh(false); // Redraw the canvas with the new scale
}

void PcbCanvas::OnKeyDown(wxKeyEvent& event)
{
    int step = 10; // pixels to scroll
    wxPoint pt = GetViewStart();

    switch (event.GetKeyCode())
    {
        case WXK_LEFT:  pt.x -= step; break;
        case WXK_RIGHT: pt.x += step; break;
        case WXK_UP:    pt.y -= step; break;
        case WXK_DOWN:  pt.y += step; break;
        default:
            event.Skip(); // Allow other handlers to process the event
            return;
    }

    Scroll(pt);
}

void PcbCanvas::OnEnterWindow(wxMouseEvent& event)
{
    SetCursor(wxCursor(wxCURSOR_CROSS));
}

void PcbCanvas::OnLeaveWindow(wxMouseEvent& event)
{
    SetCursor(wxNullCursor);
}