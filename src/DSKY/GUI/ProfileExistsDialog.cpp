///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include "ProfileExistsDialog.hpp"

#include <wx/button.h>
#include <wx/checkbox.h>
#include <wx/dialog.h>
#include <wx/sizer.h>
#include <wx/stattext.h>

#include "GUI_App.hpp"
#include "GuiTestHooks.hpp" // PREFLIGHT_DOOR_NAME: the names the test hooks reach the window's controls by
#include "I18N.hpp"
#include "format.hpp"

namespace DSKY
{

ProfileClashAnswer ask_profile_exists(wxWindow *parent, const std::string &existing_name)
{
    enum
    {
        ID_REPLACE = wxID_HIGHEST + 1,
        ID_KEEP_BOTH,
        ID_SKIP
    };

    wxDialog dialog(parent, wxID_ANY, _L("Profile Already Exists"), wxDefaultPosition, wxDefaultSize,
                    wxDEFAULT_DIALOG_STYLE);
    wxBoxSizer *sizer = new wxBoxSizer(wxVERTICAL);

    // TRN: Asked when a profile being imported has the name of one of the user's profiles. %1% is that name.
    const wxString sentence = format_wxstr(_L("A profile named \"%1%\" already exists."), existing_name);
    sizer->Add(new wxStaticText(&dialog, wxID_ANY, wxControl::EscapeMnemonics(sentence)), 0, wxALL, 15);

    wxCheckBox *every = new wxCheckBox(&dialog, wxID_ANY, _L("Do this for every profile that already exists"));
    PREFLIGHT_DOOR_NAME(every, "door.profile_exists.every");
    sizer->Add(every, 0, wxLEFT | wxRIGHT | wxBOTTOM, 15);

    wxBoxSizer *buttons = new wxBoxSizer(wxHORIZONTAL);
    buttons->AddStretchSpacer();
    auto add_button = [&](wxWindowID id, const wxString &label, [[maybe_unused]] const char *door_name)
    {
        wxButton *button = new wxButton(&dialog, id, label);
        PREFLIGHT_DOOR_NAME(button, door_name);
        button->Bind(wxEVT_BUTTON, [&dialog, id](wxCommandEvent &) { dialog.EndModal(id); });
        buttons->Add(button, 0, wxLEFT, 5);
        return button;
    };
    wxButton *replace = add_button(ID_REPLACE, _L("Replace"), "door.profile_exists.replace");
    add_button(ID_KEEP_BOTH, _L("Keep Both"), "door.profile_exists.keep_both");
    add_button(ID_SKIP, _L("Skip"), "door.profile_exists.skip");
    replace->SetDefault();
    replace->SetFocus();
    sizer->Add(buttons, 0, wxEXPAND | wxALL, 10);

    dialog.SetSizerAndFit(sizer);
    wxGetApp().UpdateDlgDarkUI(&dialog);
    dialog.CenterOnParent();

    ProfileClashAnswer answer;
    switch (dialog.ShowModal())
    {
    case ID_REPLACE:
        answer.choice = ProfileClashChoice::Replace;
        answer.for_every_profile = every->GetValue();
        break;
    case ID_KEEP_BOTH:
        answer.choice = ProfileClashChoice::KeepBoth;
        answer.for_every_profile = every->GetValue();
        break;
    case ID_SKIP:
        answer.choice = ProfileClashChoice::Skip;
        answer.for_every_profile = every->GetValue();
        break;
    default:
        // The window was closed: Skip for this profile alone
        break;
    }
    return answer;
}

} // namespace DSKY
