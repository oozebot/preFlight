///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include "BitmapToggleButton.hpp"
#include "../GUI_App.hpp"

#include <wx/settings.h>
#include <wx/button.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/setup.h>

#include "wx/window.h"

#ifdef __WXGTK3__
// DPI scaling helper, used only by the GTK3 label sizing below
static int GetScaledLabelPadding()
{
    return DSKY::wxGetApp().em_unit() * 2; // 20px at 100%
}
#endif

BitmapToggleButton::BitmapToggleButton(wxWindow *parent, const wxString &label, wxWindowID id)
{
    const long style = wxBORDER_NONE | wxBU_EXACTFIT | wxBU_LEFT;
    if (label.IsEmpty())
        wxBitmapToggleButton::Create(parent, id, wxNullBitmap, wxDefaultPosition, wxDefaultSize, style);
    else
    {
#ifdef __WXGTK3__
        wxSize label_size = parent->GetTextExtent(label);
        wxSize def_size = wxSize(label_size.GetX() + GetScaledLabelPadding(), label_size.GetY());
#else
        wxSize def_size = wxDefaultSize;
#endif
        // Call Create() from wxToggleButton instead of wxBitmapToggleButton to allow add Label text under Linux
        wxToggleButton::Create(parent, id, label, wxDefaultPosition, def_size, style);
    }

#ifdef __WXMSW__
    // Make button background transparent so it inherits parent's warm background
    SetBackgroundStyle(wxBG_STYLE_TRANSPARENT);
    if (parent)
    {
        SetForegroundColour(parent->GetForegroundColour());
    }
#elif __WXGTK3__
    SetBackgroundColour(DSKY::wxGetApp().get_window_default_clr());
#endif

    Bind(wxEVT_TOGGLEBUTTON,
         [this](auto &e)
         {
             update();

             wxCommandEvent evt(wxEVT_CHECKBOX);
             evt.SetInt(int(GetValue()));
             wxPostEvent(this, evt);

             e.Skip();
         });
}

void BitmapToggleButton::update_size()
{
#ifndef __WXGTK3__
    wxSize best_sz = GetBestSize();
    SetSize(best_sz);
#ifdef __WXOSX__
    // Lock the button to its content size so sizers with wxEXPAND can't stretch it.
    // Cocoa's NSButton centers the title and uses its accent color in the extra space.
    SetMinSize(best_sz);
    SetMaxSize(best_sz);
#endif
#endif
}
