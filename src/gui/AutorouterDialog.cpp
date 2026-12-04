#include "gui/AutorouterDialog.h"
#include "core/PathSearch.h"
#include <wx/sizer.h>
#include <wx/stattext.h>

AutorouterDialog::AutorouterDialog(wxWindow* parent, const wxArrayString& netNames,
                                   const std::vector<wxString>& copperLayerNames, const RoutingSettings& defaults)
    : wxDialog(parent, wxID_ANY, "Autorouter Settings", wxDefaultPosition, wxSize(600, 500),
               wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER),
      m_defaults(defaults)
{
    wxBoxSizer* mainSizer = new wxBoxSizer(wxVERTICAL);
    m_notebook = new wxNotebook(this, wxID_ANY);

    // --- General: nets and passes ---
    wxPanel* generalPanel = new wxPanel(m_notebook);
    wxBoxSizer* generalSizer = new wxBoxSizer(wxVERTICAL);

    wxStaticBoxSizer* targetSizer = new wxStaticBoxSizer(wxVERTICAL, generalPanel, "Nets to route");
    generalSizer->Add(targetSizer, 1, wxEXPAND | wxALL, 5);
    m_netListBox = new wxCheckListBox(targetSizer->GetStaticBox(), wxID_ANY, wxDefaultPosition, wxDefaultSize, netNames);
    for (unsigned int i = 0; i < m_netListBox->GetCount(); ++i) m_netListBox->Check(i, true);
    targetSizer->Add(m_netListBox, 1, wxEXPAND | wxALL, 5);

    wxBoxSizer* buttonSizer = new wxBoxSizer(wxHORIZONTAL);
    wxButton* selectAllButton = new wxButton(targetSizer->GetStaticBox(), wxID_ANY, "Select All");
    wxButton* selectNoneButton = new wxButton(targetSizer->GetStaticBox(), wxID_ANY, "Select None");
    buttonSizer->Add(selectAllButton, 0, wxRIGHT, 5);
    buttonSizer->Add(selectNoneButton, 0);
    targetSizer->Add(buttonSizer, 0, wxALIGN_LEFT | wxLEFT | wxBOTTOM, 5);

    wxStaticBoxSizer* passSizer = new wxStaticBoxSizer(wxVERTICAL, generalPanel, "Rip-up and reroute");
    wxFlexGridSizer* passGrid = new wxFlexGridSizer(2, 10, 10);
    passGrid->Add(new wxStaticText(passSizer->GetStaticBox(), wxID_ANY, "Routing passes:"), 0, wxALIGN_CENTER_VERTICAL);
    m_routingPassesCtrl = new wxSpinCtrl(passSizer->GetStaticBox(), wxID_ANY, wxEmptyString, wxDefaultPosition,
                                         wxDefaultSize, wxSP_ARROW_KEYS, 1, 100, defaults.routing_passes);
    passGrid->Add(m_routingPassesCtrl, 0);
    passSizer->Add(passGrid, 0, wxALL, 5);
    generalSizer->Add(passSizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 5);
    generalPanel->SetSizer(generalSizer);
    m_notebook->AddPage(generalPanel, "General");

    // --- Sizes & Clearances ---
    wxPanel* sizesPanel = new wxPanel(m_notebook);
    wxFlexGridSizer* sizesGrid = new wxFlexGridSizer(2, 8, 10);
    m_trackWidthCtrl = AddMillimetres(sizesPanel, sizesGrid, "Track width (mm):", defaults.track_width, 0.05, 5.0, 0.01);
    m_clearanceCtrl = AddMillimetres(sizesPanel, sizesGrid, "Clearance (mm):", defaults.clearance, 0.0, 5.0, 0.01);
    m_viaDiameterCtrl = AddMillimetres(sizesPanel, sizesGrid, "Via diameter (mm):", defaults.via_diameter, 0.1, 5.0, 0.05);
    m_viaDrillCtrl = AddMillimetres(sizesPanel, sizesGrid, "Via drill (mm):", defaults.via_drill, 0.05, 4.0, 0.05);
    wxBoxSizer* sizesSizer = new wxBoxSizer(wxVERTICAL);
    sizesSizer->Add(new wxStaticText(sizesPanel, wxID_ANY, "Rules for nets in the Default net class:"), 0,
                    wxLEFT | wxRIGHT | wxTOP, 10);
    sizesSizer->Add(sizesGrid, 0, wxALL, 10);
    m_netClassesCheck = new wxCheckBox(sizesPanel, wxID_ANY, "Nets in the board's other net classes use those classes' rules");
    m_netClassesCheck->SetValue(defaults.use_net_classes);
    sizesSizer->Add(m_netClassesCheck, 0, wxLEFT | wxRIGHT | wxBOTTOM, 10);
    m_poursCheck = new wxCheckBox(sizesPanel, wxID_ANY,
                                  "Use copper pours: they connect their net's pads and are refilled around new tracks");
    m_poursCheck->SetValue(defaults.use_copper_pours);
    sizesSizer->Add(m_poursCheck, 0, wxLEFT | wxRIGHT | wxBOTTOM, 10);
    m_keepRoutingCheck = new wxCheckBox(sizesPanel, wxID_ANY,
                                        "Keep the nets' existing tracks and vias; route only what they leave open");
    m_keepRoutingCheck->SetValue(!defaults.remove_existing_routing);
    sizesSizer->Add(m_keepRoutingCheck, 0, wxLEFT | wxRIGHT | wxBOTTOM, 10);
    sizesPanel->SetSizer(sizesSizer);
    m_notebook->AddPage(sizesPanel, "Sizes && Clearances"); // && : a single & would mark a shortcut key

    // --- Layers ---
    wxPanel* layersPanel = new wxPanel(m_notebook);
    wxBoxSizer* layersSizer = new wxBoxSizer(wxVERTICAL);
    layersSizer->Add(new wxStaticText(layersPanel, wxID_ANY, "Copper layers the router may use:"), 0, wxALL, 5);
    m_layerListBox = new wxCheckListBox(layersPanel, wxID_ANY);
    for (size_t i = 0; i < copperLayerNames.size(); ++i) {
        const int index = m_layerListBox->Append(copperLayerNames[i]);
        m_layerListBox->Check(index, IsOnLayer(defaults.allowed_layers, static_cast<int>(i)));
    }
    layersSizer->Add(m_layerListBox, 1, wxEXPAND | wxALL, 5);
    layersPanel->SetSizer(layersSizer);
    m_notebook->AddPage(layersPanel, "Layers");

    // --- Advanced ---
    wxPanel* advancedPanel = new wxPanel(m_notebook);
    wxFlexGridSizer* advancedGrid = new wxFlexGridSizer(2, 8, 10);
    m_gridPitchCtrl = AddMillimetres(advancedPanel, advancedGrid, "Grid pitch (mm):", defaults.grid_pitch, 0.02, 1.0, 0.01);
    m_viaCostCtrl = AddMillimetres(advancedPanel, advancedGrid, "Via cost (mm of track):", defaults.via_cost, 0.0, 50.0, 0.5);
    m_bendCostCtrl = AddMillimetres(advancedPanel, advancedGrid, "Bend cost per 45 degrees (mm of track):", defaults.bend_cost, 0.0, 10.0, 0.05);
    wxBoxSizer* advancedSizer = new wxBoxSizer(wxVERTICAL);
    advancedSizer->Add(advancedGrid, 0, wxALL, 10);
    m_directionsCheck = new wxCheckBox(advancedPanel, wxID_ANY, "Preferred layer directions (experimental)");
    m_directionsCheck->SetValue(defaults.preferred_directions);
    advancedSizer->Add(m_directionsCheck, 0, wxLEFT | wxRIGHT | wxBOTTOM, 10);
    std::string gpuName;
    const bool gpuAvailable = CudaSearchAvailable(&gpuName);
    m_gpuCheck = new wxCheckBox(advancedPanel, wxID_ANY,
                                gpuAvailable ? wxString::FromUTF8("Search on the GPU (" + gpuName + ")")
                                             : wxString::FromUTF8("Search on the GPU (unavailable: " + gpuName + ")"));
    m_gpuCheck->SetValue(gpuAvailable && defaults.search_backend != SearchBackend::Cpu);
    m_gpuCheck->Enable(gpuAvailable);
    advancedSizer->Add(m_gpuCheck, 0, wxLEFT | wxRIGHT | wxBOTTOM, 10);
    advancedSizer->Add(new wxStaticText(advancedPanel, wxID_ANY,
                                        "A finer grid fits more routes but uses more memory and time."),
                       0, wxLEFT | wxRIGHT, 10);
    advancedPanel->SetSizer(advancedSizer);
    m_notebook->AddPage(advancedPanel, "Advanced");

    mainSizer->Add(m_notebook, 1, wxEXPAND | wxALL, 5);
    mainSizer->Add(CreateStdDialogButtonSizer(wxOK | wxCANCEL), wxSizerFlags().Expand().Border(wxALL, 5));
    SetSizerAndFit(mainSizer);
    CentreOnParent();

    selectAllButton->Bind(wxEVT_BUTTON, &AutorouterDialog::OnSelectAll, this);
    selectNoneButton->Bind(wxEVT_BUTTON, &AutorouterDialog::OnSelectNone, this);
    Bind(wxEVT_BUTTON, &AutorouterDialog::OnOk, this, wxID_OK);
}

wxSpinCtrlDouble* AutorouterDialog::AddMillimetres(wxWindow* parent, wxFlexGridSizer* grid, const wxString& label,
                                                   double value, double min, double max, double step)
{
    grid->Add(new wxStaticText(parent, wxID_ANY, label), 0, wxALIGN_CENTER_VERTICAL);
    auto* ctrl = new wxSpinCtrlDouble(parent, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize,
                                      wxSP_ARROW_KEYS, min, max, value, step);
    ctrl->SetDigits(3);
    grid->Add(ctrl, 0);
    return ctrl;
}

void AutorouterDialog::OnSelectAll(wxCommandEvent&)
{
    for (unsigned int i = 0; i < m_netListBox->GetCount(); ++i) m_netListBox->Check(i, true);
}

void AutorouterDialog::OnSelectNone(wxCommandEvent&)
{
    for (unsigned int i = 0; i < m_netListBox->GetCount(); ++i) m_netListBox->Check(i, false);
}

void AutorouterDialog::OnOk(wxCommandEvent& event)
{
    wxArrayInt layers;
    m_layerListBox->GetCheckedItems(layers);
    if (layers.IsEmpty()) {
        wxMessageBox("Enable at least one copper layer.", "Autorouter", wxOK | wxICON_WARNING, this);
        return;
    }
    if (m_viaDrillCtrl->GetValue() >= m_viaDiameterCtrl->GetValue()) {
        wxMessageBox("The via drill must be smaller than the via diameter.", "Autorouter", wxOK | wxICON_WARNING, this);
        return;
    }
    event.Skip(); // let the dialog close
}

wxArrayInt AutorouterDialog::GetSelectedNets() const
{
    wxArrayInt selections;
    m_netListBox->GetCheckedItems(selections);
    return selections;
}

RoutingSettings AutorouterDialog::GetSettings() const
{
    RoutingSettings s = m_defaults;
    s.routing_passes = m_routingPassesCtrl->GetValue();
    s.track_width = m_trackWidthCtrl->GetValue();
    s.clearance = m_clearanceCtrl->GetValue();
    s.via_diameter = m_viaDiameterCtrl->GetValue();
    s.via_drill = m_viaDrillCtrl->GetValue();
    s.grid_pitch = m_gridPitchCtrl->GetValue();
    s.via_cost = m_viaCostCtrl->GetValue();
    s.bend_cost = m_bendCostCtrl->GetValue();
    s.use_net_classes = m_netClassesCheck->GetValue();
    s.use_copper_pours = m_poursCheck->GetValue();
    s.remove_existing_routing = !m_keepRoutingCheck->GetValue();
    s.preferred_directions = m_directionsCheck->GetValue();
    s.search_backend = m_gpuCheck->GetValue() ? SearchBackend::Cuda : SearchBackend::Cpu;

    wxArrayInt layers;
    m_layerListBox->GetCheckedItems(layers);
    s.allowed_layers = 0;
    for (int layer : layers) s.allowed_layers |= LayerBit(layer);
    return s;
}
