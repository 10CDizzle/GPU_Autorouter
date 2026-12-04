#pragma once

#include "core/RoutingTypes.h"
#include <wx/wx.h>
#include <wx/notebook.h>
#include <wx/checklst.h>
#include <wx/spinctrl.h>
#include <vector>

/**
 * Lets the user pick the nets to route, the design rules and the copper
 * layers. Returns plain RoutingSettings for the core library.
 */
class AutorouterDialog : public wxDialog
{
public:
    AutorouterDialog(wxWindow* parent, const wxArrayString& netNames,
                     const std::vector<wxString>& copperLayerNames, const RoutingSettings& defaults);

    /** Positions (in netNames) of the checked nets. */
    wxArrayInt GetSelectedNets() const;

    /** The defaults passed in, updated with the user's choices. */
    RoutingSettings GetSettings() const;

private:
    void OnSelectAll(wxCommandEvent& event);
    void OnSelectNone(wxCommandEvent& event);
    void OnOk(wxCommandEvent& event);
    wxSpinCtrlDouble* AddMillimetres(wxWindow* parent, wxFlexGridSizer* grid, const wxString& label,
                                     double value, double min, double max, double step);

    RoutingSettings m_defaults;
    wxNotebook* m_notebook;
    wxCheckListBox* m_netListBox;
    wxSpinCtrl* m_routingPassesCtrl;
    wxSpinCtrlDouble* m_trackWidthCtrl;
    wxSpinCtrlDouble* m_clearanceCtrl;
    wxSpinCtrlDouble* m_viaDiameterCtrl;
    wxSpinCtrlDouble* m_viaDrillCtrl;
    wxSpinCtrlDouble* m_gridPitchCtrl;
    wxSpinCtrlDouble* m_viaCostCtrl;
    wxSpinCtrlDouble* m_bendCostCtrl;
    wxCheckBox* m_netClassesCheck;
    wxCheckBox* m_directionsCheck;
    wxCheckBox* m_gpuCheck;
    wxCheckBox* m_poursCheck;
    wxCheckBox* m_keepRoutingCheck;
    wxCheckListBox* m_layerListBox;
};
