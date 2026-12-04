// For compilers that support precompilation, includes "wx/wx.h".
#include <wx/wxprec.h>
#ifndef WX_PRECOMP
    #include <wx/wx.h>
#endif
#include <wx/aboutdlg.h>
#include <wx/cmdline.h>
#include <wx/artprov.h>
#include <wx/filename.h>

#include "gui/LayerControlPanel.h"
#include "gui/PcbCanvas.h"
#include "gui/AutorouterDialog.h"
#include "core/AutorouterCore.h"
#include "core/PcbData.h"
#include "core/PcbWriter.h"
#include <atomic>
#include <memory>
#include <thread>
#include <vector>

enum
{
    ID_ToggleNightMode = wxID_HIGHEST + 1,
    ID_OpenRoutingSession,
    ID_Autorouter,
    ID_ZoomToArea,
    ID_LayerVisibilityChanged,
    ID_ZoomAreaComplete,
    ID_CancelRouting,
    ID_SaveRoutedBoard
};

// Define a new application type, derived from wxApp
class MyApp : public wxApp
{
public:
    // This is the equivalent of main() in a wxWidgets program.
    virtual bool OnInit();

private:
    bool RunHeadlessTest(const wxString& pcbFile);
};

// Define a new frame type, derived from wxFrame
class MyFrame : public wxFrame
{
public:
    MyFrame();

private:
    // A pointer to our custom drawing canvas
    std::unique_ptr<AutorouterCore> m_core;
    PcbCanvas* m_canvas;
    wxToolBar* m_toolBar;
    LayerControlPanel* m_layerPanel;
    bool m_isNightMode;
    RoutingSettings m_routingSettings; // last settings used, offered again next time

    // Routing runs on a worker thread against a copy of the board; the copy
    // replaces the shown board when it finishes (unless cancelled).
    std::thread m_worker;
    std::atomic<bool> m_cancelRouting{false};
    bool m_routing = false;

    // Path for the current session file
    wxString m_sessionFilePath;
    wxString m_boardPath; // the .kicad_pcb the board was loaded from
    wxMenuItem* m_saveMenuItem;
    wxMenuItem* m_saveAsMenuItem;

    // Event handlers
    void OnOpenKicad(wxCommandEvent& event);
    void OnOpenRoutingSession(wxCommandEvent& event);
    void OnOpenSes(wxCommandEvent& event);
    void OnSave(wxCommandEvent& event);
    void OnSaveAs(wxCommandEvent& event);
    void OnSaveRoutedBoard(wxCommandEvent& event);
    void OnToggleNightMode(wxCommandEvent& event);
    void OnExit(wxCommandEvent& event);
    void OnAutorouter(wxCommandEvent& event);
    void OnZoomIn(wxCommandEvent& event);
    void OnZoomOut(wxCommandEvent& event);
    void OnZoomToFit(wxCommandEvent& event);
    void OnZoomToArea(wxCommandEvent& event);
    void OnLayerVisibilityChanged(wxCommandEvent& event);
    void OnAbout(wxCommandEvent& event);
    void OnCancelRouting(wxCommandEvent& event);
    void OnClose(wxCloseEvent& event);
    void OnRoutingDone(std::shared_ptr<PcbData> routed, const RoutingResult& result);
    /** Enables the commands that must wait while routing runs. */
    void UpdateRoutingCommands();

public:
    void SetNightMode(bool nightMode);
    /** Loads a .kicad_pcb and shows it; reports errors in a message box. */
    bool OpenBoard(const wxString& path);
};

// The macro that creates the application's main() function.
wxIMPLEMENT_APP(MyApp);

// 'Main program' equivalent: the program execution "starts" here
bool MyApp::OnInit()
{
    // Command line: -t/--test-mode -p/--pcb <file> routes a board headlessly
    // and prints JSON results. Parsed once here; a bad command line in GUI
    // mode is ignored.
    wxCmdLineParser parser(argc, argv);
    parser.AddSwitch("t", "test-mode", "Run in command-line test mode");
    parser.AddOption("p", "pcb", "Path to KiCad PCB file for testing", wxCMD_LINE_VAL_STRING);
    parser.AddParam("board.kicad_pcb", wxCMD_LINE_VAL_STRING, wxCMD_LINE_PARAM_OPTIONAL);
    parser.Parse(false);

    if (parser.Found("t"))
    {
        wxString pcbFile;
        if (!parser.Found("p", &pcbFile)) {
            wxFprintf(stderr, "Error: --pcb <file> is required in test mode.\n");
            return false;
        }
        // Returning false from OnInit exits without starting the GUI event loop.
        return RunHeadlessTest(pcbFile);
    }

    MyFrame *frame = new MyFrame();

    // Check for night mode based on time (e.g., after 6 PM or before 6 AM)
    // wxDateTime now = wxDateTime::Now();
    // int hour = now.GetHour();
    // if (hour >= 18 || hour < 6)
    // {
    //     frame->SetNightMode(true);
    // }

    frame->Show(true);
    if (parser.GetParamCount() > 0) frame->OpenBoard(parser.GetParam(0));
    return true;
}

bool MyApp::RunHeadlessTest(const wxString& pcbFile)
{
    AutorouterCore core;
    if (!core.loadPcbFile(pcbFile.utf8_string())) {
        wxFprintf(stderr, "Error: %s\n", wxString::FromUTF8(core.getLastError()));
        return false;
    }

    const RoutingSettings settings = AutorouterCore::DefaultSettingsFor(*core.getPcbData());
    const std::vector<int> netsToRoute = core.getPcbData()->GetRoutableNetCodes();
    RoutingResult result = core.Route(settings, netsToRoute);

    // Print results to stdout in JSON format
    wxPrintf("{\n");
    wxPrintf("  \"success\": %s,\n", result.success ? "true" : "false");
    wxPrintf("  \"message\": \"%s\",\n", wxString::FromUTF8(result.message));
    wxPrintf("  \"routing_time_ms\": %.2f,\n", result.time_ms);
    wxPrintf("  \"nets_total\": %d,\n", result.nets_total);
    wxPrintf("  \"nets_routed\": %d,\n", result.nets_routed);
    if (result.nets_total > 0)
        wxPrintf("  \"completion_rate_pct\": %.2f,\n", (double)result.nets_routed / result.nets_total * 100.0);
    else
        wxPrintf("  \"completion_rate_pct\": 0.0,\n");
    wxPrintf("  \"total_track_length_mm\": %.2f,\n", result.total_track_length);
    wxPrintf("  \"via_count\": %d\n", result.via_count);
    wxPrintf("}\n");

    // returning false from OnInit prevents the main loop
    return false;
}

// MyFrame constructor
MyFrame::MyFrame()
    : wxFrame(NULL, wxID_ANY, "GPU Autorouter")
{
    m_core = std::make_unique<AutorouterCore>();
    m_isNightMode = false; // Default to light mode

    // --- 1. Create the Menubar ---
    wxMenu *menuFile = new wxMenu;
    menuFile->Append(wxID_OPEN, "&Open KiCad PCB...\tCtrl-O");
    menuFile->Append(wxID_ADD, "Open &SES File..."); // Using a different ID for a separate handler
    menuFile->Append(ID_OpenRoutingSession, "Open &Routing Session...\tCtrl-R");
    menuFile->AppendSeparator();
    m_saveMenuItem = menuFile->Append(wxID_SAVE, "&Save\tCtrl-S");
    m_saveAsMenuItem = menuFile->Append(wxID_SAVEAS, "Save &As...");
    menuFile->Append(ID_SaveRoutedBoard, "Save Routed &Board As...\tCtrl-Shift-S",
                     "Write the board with its new routing as a .kicad_pcb file");
    menuFile->AppendSeparator();
    menuFile->Append(wxID_EXIT); // Use a standard ID for the Exit item

    wxMenu *menuHelp = new wxMenu;
    menuHelp->Append(wxID_ABOUT);

    wxMenu* menuView = new wxMenu;
    menuView->AppendCheckItem(ID_ToggleNightMode, "&Night Mode\tCtrl-N");

    wxMenu* menuTools = new wxMenu;
    menuTools->Append(ID_Autorouter, "&Autorouter...\tCtrl-Alt-R");
    menuTools->Append(ID_CancelRouting, "&Cancel Routing\tCtrl-.");

    wxMenuBar *menuBar = new wxMenuBar;
    menuBar->Append(menuFile, "&File");
    menuBar->Append(menuView, "&View");
    menuBar->Append(menuTools, "&Tools");
    menuBar->Append(menuHelp, "&Help");

    SetMenuBar(menuBar);

    // --- Create Toolbar ---
    m_toolBar = CreateToolBar(wxTB_HORIZONTAL | wxTB_TEXT);
    m_toolBar->AddTool(wxID_ZOOM_IN, "Zoom In", wxArtProvider::GetBitmap(wxART_PLUS, wxART_TOOLBAR), "Zoom In");
    m_toolBar->AddTool(wxID_ZOOM_OUT, "Zoom Out", wxArtProvider::GetBitmap(wxART_MINUS, wxART_TOOLBAR), "Zoom Out");
    m_toolBar->AddTool(wxID_ZOOM_FIT, "Zoom To Fit", wxArtProvider::GetBitmap(wxART_FULL_SCREEN, wxART_TOOLBAR), "Zoom To Fit");
    m_toolBar->AddSeparator();
    m_toolBar->AddTool(ID_ZoomToArea, "Zoom To Area", wxArtProvider::GetBitmap(wxART_FIND, wxART_TOOLBAR), "Zoom To Area", wxITEM_CHECK);
    m_toolBar->AddSeparator();
    m_toolBar->AddTool(ID_Autorouter, "Route", wxArtProvider::GetBitmap(wxART_GO_FORWARD, wxART_TOOLBAR), "Autoroute...");
    m_toolBar->AddTool(ID_CancelRouting, "Cancel", wxArtProvider::GetBitmap(wxART_CROSS_MARK, wxART_TOOLBAR), "Cancel routing");
    m_toolBar->Realize();


    m_saveMenuItem->Enable(false);
    m_saveAsMenuItem->Enable(false);

    // --- 2. Create the Status Bar ---
    CreateStatusBar(2); // Create a status bar with 2 fields
    SetStatusText("Welcome to the GPU PCB Autorouter!", 0);

    // --- 3. Create the Central Drawing Area ---
    // This panel will eventually be a custom widget for displaying the PCB.
    m_layerPanel = new LayerControlPanel(this);
    m_canvas = new PcbCanvas(this);

    // --- 4. Use a Sizer to Arrange Components ---
    // The sizer will manage the layout, allowing the drawingCanvas to expand
    // and fill the available space in the frame.
    wxBoxSizer* sizer = new wxBoxSizer(wxHORIZONTAL);
    // Add the layer panel with a fixed initial width, but allow it to grow vertically
    sizer->Add(m_layerPanel, 0, wxEXPAND | wxALL, 5);
    // The canvas is the expanding part
    sizer->Add(m_canvas, 1, wxEXPAND); // The '1' makes it the expanding "stretchable" part

    this->SetSizerAndFit(sizer);
    this->SetMinSize(wxSize(800, 600)); // Set a more reasonable default size

    // Center the frame on the screen
    Centre();

    // --- 5. Connect Events to Handlers ---
    Bind(wxEVT_MENU, &MyFrame::OnOpenKicad, this, wxID_OPEN);
    Bind(wxEVT_MENU, &MyFrame::OnOpenRoutingSession, this, ID_OpenRoutingSession);
    Bind(wxEVT_MENU, &MyFrame::OnOpenSes, this, wxID_ADD);
    Bind(wxEVT_MENU, &MyFrame::OnSave, this, wxID_SAVE);
    Bind(wxEVT_MENU, &MyFrame::OnSaveAs, this, wxID_SAVEAS);
    Bind(wxEVT_MENU, &MyFrame::OnSaveRoutedBoard, this, ID_SaveRoutedBoard);
    Bind(wxEVT_MENU, &MyFrame::OnToggleNightMode, this, ID_ToggleNightMode);
    Bind(wxEVT_MENU, &MyFrame::OnAutorouter, this, ID_Autorouter);
    Bind(wxEVT_MENU, &MyFrame::OnCancelRouting, this, ID_CancelRouting);
    Bind(wxEVT_CLOSE_WINDOW, &MyFrame::OnClose, this);
    Bind(wxEVT_TOOL, &MyFrame::OnZoomIn, this, wxID_ZOOM_IN);
    Bind(wxEVT_TOOL, &MyFrame::OnZoomOut, this, wxID_ZOOM_OUT);
    Bind(wxEVT_TOOL, &MyFrame::OnZoomToFit, this, wxID_ZOOM_FIT);
    Bind(wxEVT_TOOL, &MyFrame::OnZoomToArea, this, ID_ZoomToArea);
    Bind(EVT_LAYER_VISIBILITY_CHANGED, &MyFrame::OnLayerVisibilityChanged, this);
    Bind(EVT_ZOOM_AREA_COMPLETE, [this](wxCommandEvent&) { m_toolBar->ToggleTool(ID_ZoomToArea, false); });
    Bind(wxEVT_MENU, &MyFrame::OnAbout, this, wxID_ABOUT);
    Bind(wxEVT_MENU, &MyFrame::OnExit, this, wxID_EXIT);
    UpdateRoutingCommands();
}

void MyFrame::UpdateRoutingCommands()
{
    wxMenuBar* bar = GetMenuBar();
    for (int id : {static_cast<int>(wxID_OPEN), static_cast<int>(ID_OpenRoutingSession), static_cast<int>(ID_Autorouter)}) {
        if (bar->FindItem(id)) bar->Enable(id, !m_routing);
        m_toolBar->EnableTool(id, !m_routing);
    }
    bar->Enable(ID_SaveRoutedBoard, !m_routing && !m_boardPath.IsEmpty());
    bar->Enable(ID_CancelRouting, m_routing);
    m_toolBar->EnableTool(ID_CancelRouting, m_routing);
}

void MyFrame::OnOpenKicad(wxCommandEvent& event)
{
    wxFileDialog openFileDialog(this, "Open KiCad PCB file", "", "",
                               "KiCad PCB files (*.kicad_pcb)|*.kicad_pcb",
                               wxFD_OPEN | wxFD_FILE_MUST_EXIST);

    if (openFileDialog.ShowModal() == wxID_CANCEL)
        return; // The user cancelled
    OpenBoard(openFileDialog.GetPath());
}

bool MyFrame::OpenBoard(const wxString& path)
{
    if (!m_core->loadPcbFile(path.utf8_string()))
    {
        wxMessageBox(wxString::FromUTF8(m_core->getLastError()), "Could not open PCB", wxOK | wxICON_ERROR, this);
        return false;
    }

    // Layer colours first: the canvas draws only layers it knows.
    auto layerNames = PcbCanvas::GetDisplayLayerNames(*m_core->getPcbData());
    m_layerPanel->PopulateLayers(layerNames);
    m_canvas->GetLayerColors().PopulateFromLayers(layerNames);
    m_canvas->SetPcbData(m_core->getPcbData().get());
    m_canvas->ZoomToFit();
    // Start from the board's own design rules.
    m_routingSettings = AutorouterCore::DefaultSettingsFor(*m_core->getPcbData());

    m_boardPath = path;
    UpdateRoutingCommands();
    // A new design is loaded, so any previous session file path is invalid
    m_sessionFilePath.clear();
    m_saveMenuItem->Enable(true);
    m_saveAsMenuItem->Enable(true);
    SetTitle(wxString::Format("GPU Autorouter - %s", path));
    SetStatusText(wxString::Format("%zu routable nets. Click copper to highlight its net; Tools > Autorouter to route.",
                                   m_core->getPcbData()->GetRoutableNetCodes().size()), 0);
    return true;
}

void MyFrame::OnOpenRoutingSession(wxCommandEvent& event)
{
    wxFileDialog openFileDialog(this, "Open routing session file", "", "",
        "PCB Route files (*.pcbroute)|*.pcbroute",
        wxFD_OPEN | wxFD_FILE_MUST_EXIST);

    if (openFileDialog.ShowModal() == wxID_CANCEL)
        return;

    m_sessionFilePath = openFileDialog.GetPath();
    SessionState state = m_canvas->LoadFile(m_sessionFilePath);

    if (state.loaded)
    {
        m_canvas->ApplySessionState(state);
        SetNightMode(state.isNightMode); // Apply night mode from session
        SetTitle(wxString::Format("PCB Autorouter - %s", m_sessionFilePath));
        m_saveMenuItem->Enable(true);
        m_saveAsMenuItem->Enable(true);
    }
}

void MyFrame::OnOpenSes(wxCommandEvent& event)
{
    wxFileDialog openFileDialog(this, "Open SES file", "", "",
                               "Spectra Session files (*.ses)|*.ses",
                               wxFD_OPEN | wxFD_FILE_MUST_EXIST);

    if (openFileDialog.ShowModal() == wxID_CANCEL)
        return;

    // wxString designPath = openFileDialog.GetPath();
    // m_canvas->LoadSesFile(designPath); // This needs to be moved to core as well

    // // A new design is loaded, so any previous session file path is invalid
    // m_sessionFilePath.clear();
    // m_saveMenuItem->Enable(true);
    // m_saveAsMenuItem->Enable(true);
    // SetTitle(wxString::Format("PCB Autorouter - %s", designPath));
    wxMessageBox("Loading .ses files is not yet implemented in the new core.", "Not Implemented", wxOK | wxICON_INFORMATION, this);
}

void MyFrame::OnSave(wxCommandEvent& event)
{
    if (m_sessionFilePath.IsEmpty())
    {
        // If no path is set, behave like "Save As..."
        OnSaveAs(event);
    }
    else
    {
        m_canvas->SaveFile(m_sessionFilePath);
    }
}

void MyFrame::OnSaveAs(wxCommandEvent& event)
{
    wxFileDialog saveFileDialog(this, "Save routing session file", "", "",
                               "PCB Route files (*.pcbroute)|*.pcbroute",
                               wxFD_SAVE | wxFD_OVERWRITE_PROMPT);

    if (saveFileDialog.ShowModal() == wxID_CANCEL)
        return;

    m_sessionFilePath = saveFileDialog.GetPath();
    m_canvas->SaveFile(m_sessionFilePath);
    SetTitle(wxString::Format("PCB Autorouter - %s", m_sessionFilePath));
}

void MyFrame::OnSaveRoutedBoard(wxCommandEvent&)
{
    if (m_boardPath.IsEmpty() || !m_core->getPcbData()) return;
    wxFileName suggested(m_boardPath);
    suggested.SetName(suggested.GetName() + "_routed");
    wxFileDialog dialog(this, "Save routed board", suggested.GetPath(), suggested.GetFullName(),
                        "KiCad PCB files (*.kicad_pcb)|*.kicad_pcb", wxFD_SAVE | wxFD_OVERWRITE_PROMPT);
    if (dialog.ShowModal() == wxID_CANCEL) return;
    std::string error;
    if (!SaveRoutedKicadPcb(m_boardPath.utf8_string(), *m_core->getPcbData(), dialog.GetPath().utf8_string(), error)) {
        wxMessageBox(wxString::FromUTF8(error), "Could not save the board", wxOK | wxICON_ERROR, this);
        return;
    }
    SetStatusText("Saved " + dialog.GetPath() + " - refill its pours in KiCad (B) after opening.", 0);
}

void MyFrame::OnToggleNightMode(wxCommandEvent& event)
{
    SetNightMode(event.IsChecked());
}

void MyFrame::OnAutorouter(wxCommandEvent& event)
{
    const auto board = m_core->getPcbData();
    const std::vector<int> netCodes = board ? board->GetRoutableNetCodes() : std::vector<int>{};
    if (netCodes.empty())
    {
        wxMessageBox("Please open a KiCad PCB file with nets to route first.", "No Nets Loaded", wxOK | wxICON_INFORMATION, this);
        return;
    }

    wxArrayString netNames;
    netNames.reserve(netCodes.size());
    for (int code : netCodes) {
        netNames.Add(wxString::FromUTF8(board->GetNetName(code)));
    }

    std::vector<wxString> layerNames;
    for (const auto& name : board->GetCopperLayerNames()) {
        layerNames.push_back(wxString::FromUTF8(name));
    }

    AutorouterDialog dlg(this, netNames, layerNames, m_routingSettings);
    if (dlg.ShowModal() == wxID_OK)
    {
        // The dialog lists routable nets in order; map list positions back to net codes.
        std::vector<int> selectedCodes;
        for (int index : dlg.GetSelectedNets()) {
            selectedCodes.push_back(netCodes[index]);
        }
        m_routingSettings = dlg.GetSettings();

        // Route a copy on a worker thread; the UI stays live. Progress and the
        // result come back to the UI thread through CallAfter.
        auto copy = std::make_shared<PcbData>(*board);
        RoutingSettings settings = m_routingSettings;
        settings.progress_callback = [this](const std::string& msg) {
            CallAfter([this, msg] { SetStatusText(wxString::FromUTF8(msg), 0); });
        };
        settings.cancel_requested = [this] { return m_cancelRouting.load(); };
        m_cancelRouting = false;
        m_routing = true;
        UpdateRoutingCommands();
        SetStatusText(wxString::Format("Routing %zu nets...", selectedCodes.size()), 0);
        m_worker = std::thread([this, copy, settings, selectedCodes] {
            AutorouterCore core;
            core.setPcbData(copy);
            const RoutingResult result = core.Route(settings, selectedCodes);
            CallAfter([this, copy, result] { OnRoutingDone(copy, result); });
        });
    }
}

void MyFrame::OnRoutingDone(std::shared_ptr<PcbData> routed, const RoutingResult& result)
{
    if (m_worker.joinable()) m_worker.join();
    m_routing = false;
    UpdateRoutingCommands();
    if (m_cancelRouting) {
        SetStatusText("Routing cancelled; the board is unchanged.", 0);
        return;
    }
    m_core->setPcbData(routed);
    m_canvas->SetPcbData(m_core->getPcbData().get());
    m_canvas->SetRatsnestNets(result.failed_nets);
    SetStatusText(wxString::Format("%s (%.1f s)%s", wxString::FromUTF8(result.message), result.time_ms / 1000.0,
                                   result.failed_nets.empty() ? "" : " Dashed lines: unrouted connections."),
                  0);
}

void MyFrame::OnCancelRouting(wxCommandEvent&)
{
    if (!m_routing) return;
    m_cancelRouting = true;
    SetStatusText("Cancelling...", 0);
}

void MyFrame::OnClose(wxCloseEvent& event)
{
    // The worker reports progress to this frame: stop it before the frame goes.
    if (m_worker.joinable()) {
        m_cancelRouting = true;
        m_worker.join();
    }
    event.Skip();
}

void MyFrame::OnZoomIn(wxCommandEvent& event)
{
    m_canvas->ZoomIn();
}

void MyFrame::OnZoomOut(wxCommandEvent& event)
{
    m_canvas->ZoomOut();
}

void MyFrame::OnZoomToFit(wxCommandEvent& event)
{
    m_canvas->ZoomToFit();
}

void MyFrame::OnZoomToArea(wxCommandEvent& event)
{
    m_canvas->EnterZoomAreaMode();
}

void MyFrame::OnLayerVisibilityChanged(wxCommandEvent& event)
{
    wxString layerName = event.GetString();
    bool isVisible = (event.GetInt() != 0);

    m_canvas->GetLayerColors().SetVisibility(layerName, isVisible);
    m_canvas->Refresh();
}

void MyFrame::SetNightMode(bool nightMode)
{
    m_isNightMode = nightMode;
    GetMenuBar()->Check(ID_ToggleNightMode, m_isNightMode);

    wxColour bgColour = nightMode ? wxColour(30, 30, 30) : wxSystemSettings::GetColour(wxSYS_COLOUR_APPWORKSPACE);
    wxColour fgColour = nightMode ? wxColour(220, 220, 220) : wxSystemSettings::GetColour(wxSYS_COLOUR_WINDOWTEXT);

    // Update frame itself
    SetBackgroundColour(bgColour);

    // Update canvas
    if (m_canvas)
    {
        m_canvas->SetNightMode(nightMode);
    }

    // Update status bar
    wxStatusBar* statusBar = GetStatusBar();
    if (statusBar)
    {
        statusBar->SetBackgroundColour(bgColour);
        statusBar->SetForegroundColour(fgColour);
    }

    Refresh();
}

void MyFrame::OnAbout(wxCommandEvent& event)
{
    wxAboutDialogInfo aboutInfo;
    aboutInfo.SetName("GPU PCB Autorouter");
    aboutInfo.SetVersion("0.1.0");
    aboutInfo.SetDescription(_("A hardware-accelerated autorouter for printed circuit boards."));
    aboutInfo.SetCopyright("(C) 2025-2026 Chris");
    aboutInfo.SetLicence("MIT licence - see the LICENSE file.");
    aboutInfo.SetWebSite("https://github.com/Chris-plus-plus/GPU_Autorouter", "Project GitHub Page");
    aboutInfo.AddDeveloper("Chris");
    // You can add more info like license, etc.

    wxAboutBox(aboutInfo, this);
}

void MyFrame::OnExit(wxCommandEvent& event)
{
    Close(true);
}