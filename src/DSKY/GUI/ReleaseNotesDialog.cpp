///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include "ReleaseNotesDialog.hpp"

#include <algorithm>
#include <string>

#include <wx/arrstr.h>
#include <wx/dcclient.h>
#include <wx/sizer.h>
#include <wx/stattext.h>

#include "luminary/core/Prelude.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "Widgets/ScrollablePanel.hpp"

namespace DSKY
{
using namespace Luminary;

namespace
{

// Lines of text the page shows before it scrolls
constexpr int MAX_VISIBLE_LINES = 10;

// `text` broken into lines no wider than `max_width` pixels in `window`'s font: at the last space that fits, or
// after the last character that fits when a run holds no space (Chinese and Japanese text)
wxString wrap_to_width(wxWindow *window, const wxString &text, int max_width)
{
    wxClientDC dc(window);
    dc.SetFont(window->GetFont());
    wxString wrapped;
    const wxArrayString lines = wxSplit(text, '\n', '\0');
    for (size_t i = 0; i < lines.size(); ++i)
    {
        if (i > 0)
            wrapped += '\n';
        wxString line = lines[i];
        while (!line.empty())
        {
            wxArrayInt widths;
            if (!dc.GetPartialTextExtents(line, widths) || widths.size() != line.length())
            {
                wrapped += line;
                break;
            }
            size_t fits = 0;
            while (fits < line.length() && widths[fits] <= max_width)
                ++fits;
            if (fits == line.length())
            {
                wrapped += line;
                break;
            }
            const size_t space = line.rfind(' ', fits);
            if (space != wxString::npos && space > 0)
            {
                wrapped += line.substr(0, space) + '\n';
                line = line.substr(space + 1);
            }
            else
            {
                // At least one character per line, so a glyph wider than the page still moves on
                const size_t cut = std::max<size_t>(fits, 1);
                wrapped += line.substr(0, cut) + '\n';
                line = line.substr(cut);
            }
        }
    }
    return wrapped;
}

} // namespace

ReleaseNotesDialog::ReleaseNotesDialog(wxWindow *parent, const std::vector<ReleaseNote> &notes, Mode mode)
    : MsgDialog(parent, _L("Important changes in this release"), wxEmptyString,
                mode == Mode::Review ? wxOK | wxICON_INFORMATION : wxOK | wxCANCEL | wxICON_INFORMATION)
{
    const int em = wxGetApp().em_unit();
    const int wrap_width = CONTENT_WIDTH * em;
    // The locale's canonical name (pt_BR, zh_TW, ru_RU); release_note_text maps it to the closest catalog code
    const std::string language = into_u8(wxGetApp().current_language_code());
    const wxColour text_colour = wxGetApp().get_label_clr_default();

    // Tells the user why the dialog stops them at start; outside the scroll panel so it stays visible above the
    // entries. A review was asked for, so it has none.
    if (mode == Mode::Startup)
    {
        auto *lead = new wxStaticText(this, wxID_ANY, wxEmptyString);
        lead->SetFont(wxGetApp().normal_font());
        lead->SetForegroundColour(text_colour);
        lead->SetLabelText(wrap_to_width(
            lead,
            _L("Changes in this version affect existing profiles and projects. Please read the following closely."),
            wrap_width));
        content_sizer->Add(lead);
        content_sizer->AddSpacer(GetScaledVertSpacing());
    }

    auto *scroll = new ScrollablePanel(this, wxID_ANY);
    wxWindow *page = scroll->GetContentPanel();
    auto *page_sizer = new wxBoxSizer(wxVERTICAL);
    for (size_t i = 0; i < notes.size(); ++i)
    {
        if (i > 0)
            page_sizer->AddSpacer(GetScaledVertSpacing());

        // The product name is not translated
        auto *version = new wxStaticText(page, wxID_ANY, wxEmptyString);
        version->SetFont(boldfont);
        version->SetForegroundColour(text_colour);
        version->SetLabelText(from_u8(std::string(PREFLIGHT_APP_NAME) + " " + notes[i].version.to_string()));
        page_sizer->Add(version);
        page_sizer->AddSpacer(GetScaledHorizSpacing());

        // Set as a label and never formatted: the text holds percent signs
        auto *text = new wxStaticText(page, wxID_ANY, wxEmptyString);
        text->SetFont(wxGetApp().normal_font());
        text->SetForegroundColour(text_colour);
        text->SetLabelText(wrap_to_width(text, from_u8(release_note_text(notes[i], language)), wrap_width));
        page_sizer->Add(text);
    }
    scroll->SetContentSizer(page_sizer);

    // The page's own size up to about ten lines of text, then it scrolls; the scrollbar and its gap take two em
    const wxSize page_size = page_sizer->GetMinSize();
    const int max_height = MAX_VISIBLE_LINES * GetCharHeight();
    const bool scrolls = page_size.y > max_height;
    scroll->SetMinSize(wxSize(page_size.x + (scrolls ? 2 * em : 0), std::min(page_size.y, max_height)));
    content_sizer->Add(scroll, 1, wxEXPAND);

    // Its own translation context: here Dismiss means "read, do not show again", not "close"
    if (mode == Mode::Startup)
        SetButtonLabel(wxID_OK, _CTX(L_CONTEXT("Dismiss", "DoNotShowAgain"), "DoNotShowAgain"));
    else
        SetButtonLabel(wxID_OK, _L("Close"));
    finalize();
}

} // namespace DSKY
