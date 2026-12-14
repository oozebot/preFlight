///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "BedTypesDialog.hpp"

#include <wx/button.h>
#include <wx/panel.h>
#include <wx/radiobut.h>
#include <wx/sizer.h>
#include <wx/stattext.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <boost/algorithm/string/trim.hpp>

#include "Field.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "MsgDialog.hpp"
#include "format.hpp"
#include "wxExtensions.hpp"
#include "Widgets/ComboBox.hpp"
#include "Widgets/DropDown.hpp"
#include "Widgets/ScrollablePanel.hpp"
#include "Widgets/TextInput.hpp"
#include "Widgets/UIColors.hpp"
#include "luminary/config/catalog/PrintConfig.hpp"
#include "luminary/presets/bundle/PresetBundle.hpp"

namespace DSKY
{
using namespace Luminary;

// Paint a panel or label with the theme's panel background and foreground.
static void theme_panel(wxWindow *win)
{
    win->SetBackgroundColour(UIColors::PanelBackground());
    win->SetForegroundColour(UIColors::PanelForeground());
}

// Paint the column header band and its labels.
static void theme_header(wxWindow *win)
{
    win->SetBackgroundColour(UIColors::HeaderBackground());
    win->SetForegroundColour(UIColors::PanelForeground());
}

// Paint the table body (the rows area, a row's panel and its labels) with the input background.
static void theme_table(wxWindow *win)
{
    win->SetBackgroundColour(UIColors::InputBackground());
    win->SetForegroundColour(UIColors::PanelForeground());
}

// A Z offset as typed: an optional sign, digits with either decimal separator and at most three
// decimals, any finite value. No exponent, so the value is what the field shows.
static bool parse_z_offset(const wxString &text, double &value)
{
    std::string s = into_u8(text);
    boost::trim(s);
    if (s.empty())
        return false;
    if (const size_t comma = s.find(','); comma != std::string::npos)
        s[comma] = '.';
    size_t i = s[0] == '-' || s[0] == '+' ? 1 : 0;
    size_t int_digits = 0, frac_digits = 0;
    bool point = false;
    for (; i < s.size(); ++i)
    {
        const char c = s[i];
        if (c == '.')
        {
            if (point)
                return false;
            point = true;
        }
        else if (c >= '0' && c <= '9')
            ++(point ? frac_digits : int_digits);
        else
            return false;
    }
    if (int_digits + frac_digits == 0 || frac_digits > 3)
        return false;
    if (!wxString::FromUTF8(s).ToCDouble(&value) || !std::isfinite(value))
        return false;
    // A typed "-0" is stored as 0
    if (value == 0.)
        value = 0.;
    return true;
}

// A Z offset with up to three decimals, as the record writes it. double_to_string shows ten decimals
// below 0.0001, which parse_z_offset refuses, so a value below 0.001 is rounded to three first.
wxString z_offset_text(double z_offset)
{
    if (std::abs(z_offset) < 0.001)
        z_offset = std::round(z_offset * 1000.) / 1000.;
    return double_to_string(z_offset, 3);
}

// The installed column's header; the column is as wide as it, the radio button centred in that width
static wxString installed_header()
{
    return _L("Installed");
}

// At least two em, so a short header still holds the radio button; half an em past the measured text, since a
// centred header sized to the exact extent lost its last letter to the native text field's own insets on a 2x macOS
// display
static int flag_column_width(const wxWindow *win, const wxString &header)
{
    const int em = wxGetApp().em_unit();
    return std::max(win->GetTextExtent(header).x + em / 2, 2 * em);
}

// Byte order with the ASCII letters folded to lower case, so "abc" sorts before "Textured sheet"
static bool less_ignoring_ascii_case(const std::string &a, const std::string &b)
{
    const auto fold = [](char c)
    {
        const auto u = static_cast<unsigned char>(c);
        return u >= 'A' && u <= 'Z' ? static_cast<unsigned char>(u - 'A' + 'a') : u;
    };
    return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(),
                                        [&fold](char x, char y) { return fold(x) < fold(y); });
}

// Appends a non-empty name unless an entry equals it ignoring case, so the first spelling met is the one kept
static void add_name(std::vector<std::string> &list, const std::string &name)
{
    if (name.empty())
        return;
    for (const std::string &entry : list)
        if (bed_type_names_equal(entry, name))
            return;
    list.push_back(name);
}

std::vector<BedType> printer_bed_types(const DynamicPrintConfig &config)
{
    const auto *records = config.option<ConfigOptionStrings>("bed_types");
    std::vector<BedType> types =
        parse_bed_types(records != nullptr ? records->values : std::vector<std::string>()).types;
    // The parser never returns an empty list; the dropdowns and the resolution rely on one entry
    if (types.empty())
    {
        BedType type;
        type.name = kDefaultBedTypeName;
        types.push_back(type);
    }
    return types;
}

std::string printer_bed_type_name(const DynamicPrintConfig &config)
{
    return printer_installed_bed_type(config).name;
}

BedType printer_installed_bed_type(const DynamicPrintConfig &config)
{
    const std::vector<BedType> types = printer_bed_types(config);
    const auto *value = config.option<ConfigOptionString>("bed_type");
    return resolve_bed_type(types, value != nullptr ? value->value : std::string(), nullptr);
}

wxString bed_type_description(const BedType &type)
{
    wxString text = from_u8(type.name);
    if (const wxString offset = z_offset_text(type.z_offset); offset != "0")
        text += ", " + offset + " " + _L("mm");
    return text;
}

std::vector<std::string> bed_type_names_in_use()
{
    std::vector<std::string> names;
    if (wxGetApp().preset_bundle == nullptr)
        return names;
    // The collection's iteration skips the default presets; a printer without a list has the default name's entry
    for (const Preset &preset : wxGetApp().preset_bundle->printers)
        if (preset.is_visible)
            for (const BedType &type : printer_bed_types(preset.config))
                add_name(names, type.name);
    std::sort(names.begin(), names.end(), less_ignoring_ascii_case);
    return names;
}

::ComboBox *create_bed_type_selector(wxWindow *parent, std::function<void()> open_editor)
{
    // The constructor sets the normal font, so a bold group box's font does not reach the face
    auto *selector = new ::ComboBox(parent, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0, nullptr,
                                    wxCB_READONLY | DD_NO_CHECK_ICON);
    selector->SetFixedIcon(*get_bmp_bundle("cog"));
    // The open list widens to its longest description
    selector->GetDropDown().SetUseContentWidth(true);
    selector->SetOnClickIcon(std::move(open_editor));
    wxGetApp().UpdateDarkUI(selector);
    // The drawn face in the input colours a theme switch gives it, not the label colour UpdateDarkUI sets
    selector->SysColorsChanged();
    // A pick writes the printer profile, so only a click picks
    selector->SetKeyboardSelection(false);
    return selector;
}

void show_bed_type_selector(::ComboBox &selector, const DynamicPrintConfig &config)
{
    const std::vector<BedType> types = printer_bed_types(config);
    std::vector<wxString> descriptions;
    descriptions.reserve(types.size());
    for (const BedType &type : types)
        descriptions.push_back(bed_type_description(type));
    bool same_items = selector.GetCount() == descriptions.size();
    for (size_t i = 0; same_items && i < descriptions.size(); ++i)
        same_items = selector.GetString(static_cast<unsigned int>(i)) == descriptions[i];
    if (!same_items)
    {
        selector.Clear();
        for (const wxString &description : descriptions)
            selector.Append(description);
    }

    // The entry the stored name resolves to: the first when it is empty or not in the list
    const BedType installed = printer_installed_bed_type(config);
    const BedType *entry = find_bed_type(types, installed.name);
    selector.SetSelection(entry != nullptr ? int(entry - types.data()) : 0);
    // The face shows the name alone; the selection wrote the item's description there
    selector.SetTextLabel(from_u8(installed.name));
    const wxString tooltip = bed_type_description(installed);
    if (selector.GetToolTipText() != tooltip)
        selector.SetToolTip(tooltip);
}

void pick_bed_type_from_selector(::ComboBox &selector)
{
    if (wxGetApp().preset_bundle == nullptr)
        return;
    const int row = selector.GetSelection();
    const DynamicPrintConfig &config = wxGetApp().preset_bundle->printers.get_edited_preset().config;
    const std::vector<BedType> types = printer_bed_types(config);
    if (row >= 0 && size_t(row) < types.size() &&
        !bed_type_names_equal(types[size_t(row)].name, printer_bed_type_name(config)))
        wxGetApp().install_bed_type(types[size_t(row)]);
    // Read again after the install; a refused pick or the installed row leaves the config as it was
    show_bed_type_selector(selector, wxGetApp().preset_bundle->printers.get_edited_preset().config);
}

// The build plates editor while one exists; the dialog is modal, so there is at most one
static BedTypesDialog *s_open_editor = nullptr;

BedTypesDialog::BedTypesDialog(wxWindow *parent, const std::vector<BedType> &types, const std::string &installed_name)
    // No wxRESIZE_BORDER: a fixed-size dialog avoids the native corner resize grip; the scroll area
    // handles long lists.
    : DPIDialog(parent, wxID_ANY, _L("Edit build plates"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE)
{
    s_open_editor = this;
    SetFont(wxGetApp().normal_font());
    SetBackgroundColour(UIColors::PanelBackground());

    const int em = wxGetApp().em_unit();
    auto *main_sizer = new wxBoxSizer(wxVERTICAL);

    auto *hint = new wxStaticText(this, wxID_ANY,
                                  _L("Each row is one build plate of this printer. The radio button picks the "
                                     "installed build plate, and preFlight adds its Z offset to every Z height in the "
                                     "G-code. OK saves the list and the installed build plate to the printer profile."));
    hint->Wrap(46 * em);
    theme_panel(hint);
    main_sizer->Add(hint, 0, wxALL, em);

    // Column headers in the widths of the row's controls, on a band that spans the table
    auto *header = new wxPanel(this, wxID_ANY);
    auto *header_sizer = new wxBoxSizer(wxHORIZONTAL);
    auto add_header = [&](const wxString &text, int width, int gap, long style = 0)
    {
        auto *label = new wxStaticText(header, wxID_ANY, text, wxDefaultPosition, wxSize(width, -1), style);
        header_sizer->Add(label, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, gap);
    };
    const int installed_width = flag_column_width(this, installed_header());
    // Centred over the radio buttons, which are centred in their cells
    add_header(installed_header(), installed_width, em, wxALIGN_CENTRE_HORIZONTAL | wxST_NO_AUTORESIZE);
    // As wide as the name combo, so "Z offset" stays over its column
    add_header(_L("Name"), 20 * em, em / 2);
    add_header(_L("Z offset"), 7 * em, 0);
    header->SetSizer(header_sizer);
    main_sizer->Add(header, 0, wxEXPAND | wxLEFT | wxRIGHT, em);

    // Custom scrollable panel (themed scrollbar and background), not a native wxScrolledWindow. Wider by the
    // installed column and the name combo's arrow, so the rows keep their room.
    m_rows_panel = new ScrollablePanel(this, wxID_ANY);
    m_rows_panel->SetMinSize(wxSize(50 * em + installed_width + em, 16 * em));
    theme_table(m_rows_panel);
    theme_table(m_rows_panel->GetContentPanel());
    m_rows_sizer = new wxBoxSizer(wxVERTICAL);
    m_rows_panel->SetSizer(m_rows_sizer); // delegates to the content panel
    main_sizer->Add(m_rows_panel, 1, wxEXPAND | wxLEFT | wxRIGHT, em);

    // The name list, before the rows that show it: this printer's spellings first, so they win over another
    // printer's, then every other printer's names, sorted ignoring case
    if (types.empty())
        add_name(m_names, kDefaultBedTypeName);
    for (size_t r = 0; r < types.size() && r < kMaxBedTypes; ++r)
        add_name(m_names, types[r].name);
    for (const std::string &name : bed_type_names_in_use())
        add_name(m_names, name);
    std::sort(m_names.begin(), m_names.end(), less_ignoring_ascii_case);

    // The rows in the list's order. A printer without a list has the one entry of the default name.
    if (types.empty())
    {
        BedType type;
        type.name = kDefaultBedTypeName;
        m_installed_name = type.name;
        add_row(type, type.name);
    }
    else
    {
        // The entry the name resolves to, so a missing or stale name tracks the first entry
        bool fell_back = false;
        m_installed_name = resolve_bed_type(types, installed_name, &fell_back).name;
        for (const BedType &type : types)
            if (m_rows.size() < kMaxBedTypes)
                add_row(type, type.name);
    }
    // The installed plate's row has its radio button on
    for (const auto &row : m_rows)
        if (bed_type_names_equal(row->previous_name, m_installed_name))
        {
            row->installed->SetValue(true);
            break;
        }
    update_remove_tooltips();

    m_add_btn = new wxButton(this, wxID_ANY, _L("Add build plate"));
    wxGetApp().SetWindowVariantForButton(m_add_btn);
    wxGetApp().UpdateDarkUI(m_add_btn);
    m_add_btn->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { add_new_row(); });
    m_add_btn->Enable(m_rows.size() < kMaxBedTypes);
    main_sizer->Add(m_add_btn, 0, wxALL, em);

    auto *buttons = CreateStdDialogButtonSizer(wxOK | wxCANCEL);
    wxGetApp().SetWindowVariantForButton(buttons->GetAffirmativeButton());
    wxGetApp().SetWindowVariantForButton(buttons->GetCancelButton());
    wxGetApp().UpdateDarkUI(this->FindWindowById(wxID_OK, this));
    wxGetApp().UpdateDarkUI(this->FindWindowById(wxID_CANCEL, this));
    main_sizer->Add(buttons, 0, wxALIGN_CENTER_HORIZONTAL | wxBOTTOM | wxTOP, em);

    this->Bind(
        wxEVT_BUTTON,
        [this](wxCommandEvent &)
        {
            std::vector<BedType> edited;
            if (!collect(edited))
                return;
            m_output = std::move(edited);

            // The rows are in the output's order: the name now of the row whose radio button is on, else the first's
            m_installed_name_after = m_output.front().name;
            for (size_t i = 0; i < m_rows.size() && i < m_output.size(); ++i)
                if (m_rows[i]->installed->GetValue())
                {
                    m_installed_name_after = m_output[i].name;
                    break;
                }
            EndModal(wxID_OK);
        },
        wxID_OK);
    this->Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent &) { EndModal(wxID_CANCEL); });

    wxGetApp().UpdateDlgDarkUI(this, true); // dark title bar + remove the native size grip
    // The pass above gives every child the input colour; the text, the header band and the table
    // body take their own colours back, so the text has no box and the band spans the table
    theme_panel(hint);
    theme_header(header);
    for (wxWindow *child : header->GetChildren())
        theme_header(child);
    theme_table(m_rows_panel);
    theme_table(m_rows_panel->GetContentPanel());
    for (const auto &row : m_rows)
    {
        theme_table(row->panel);
        theme_table(row->installed);
        theme_table(row->unit);
        // The pass set the list's text to the label colour; the input colours, as a row added later has them
        row->name->SysColorsChanged();
    }
    SetSizer(main_sizer);
    main_sizer->SetSizeHints(this);
    this->CenterOnParent();
}

void BedTypesDialog::add_row(const BedType &type, const std::string &previous_name)
{
    const int em = wxGetApp().em_unit();
    wxWindow *content = m_rows_panel->GetContentPanel();
    auto row = std::make_unique<Row>();
    row->previous_name = previous_name;
    const Row *row_ptr = row.get();

    row->panel = new wxPanel(content, wxID_ANY);
    theme_table(row->panel);
    auto *row_sizer = new wxBoxSizer(wxHORIZONTAL);

    // The installed plate's radio button, off, centred in a cell as wide as its column header. wxRB_SINGLE keeps it
    // out of any native group; the rows' exclusivity is kept by hand. Off explicitly: GTK creates a single radio
    // active.
    row->installed = new wxRadioButton(row->panel, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize,
                                       wxRB_SINGLE);
    row->installed->SetValue(false);
    wxGetApp().UpdateDarkUI(row->installed);
    theme_table(row->installed);
    row->installed->Bind(wxEVT_RADIOBUTTON, [this, row_ptr](wxCommandEvent &) { on_installed_picked(row_ptr); });
    auto *installed_cell = new wxBoxSizer(wxHORIZONTAL);
    installed_cell->SetMinSize(wxSize(flag_column_width(this, installed_header()), -1));
    installed_cell->AddStretchSpacer();
    installed_cell->Add(row->installed, 0, wxALIGN_CENTER_VERTICAL);
    installed_cell->AddStretchSpacer();
    row_sizer->Add(installed_cell, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, em);

    // Free text with the names the instance's printers use on the arrow, so a plate shared between printers is
    // spelled one way; 18 em of text plus the arrow
    row->name = new ::ComboBox(row->panel, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(20 * em, -1), 0, nullptr,
                               DD_NO_CHECK_ICON);
    for (const std::string &name : m_names)
        row->name->Append(from_u8(name));
    row->name->SetValue(from_u8(type.name));
    row->name->GetTextCtrl()->SetMaxLength(static_cast<unsigned long>(kMaxBedTypeNameLength));
    row_sizer->Add(row->name, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, em / 2);

    row->z_offset = new ::TextInput(row->panel, z_offset_text(type.z_offset), "", "", wxDefaultPosition,
                                    wxSize(7 * em, -1));
    row_sizer->Add(row->z_offset, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, em / 4);

    row->unit = new wxStaticText(row->panel, wxID_ANY, _L("mm"));
    theme_table(row->unit);
    row_sizer->Add(row->unit, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, em);

    auto make_btn = [&](const wxString &label)
    {
        auto *btn = new wxButton(row->panel, wxID_ANY, label, wxDefaultPosition, wxDefaultSize, wxBU_EXACTFIT);
        wxGetApp().SetWindowVariantForButton(btn);
        wxGetApp().UpdateDarkUI(btn);
        return btn;
    };

    row->up = make_btn(wxString::FromUTF8("\xE2\x96\xB2")); // up triangle
    row->up->Bind(wxEVT_BUTTON, [this, row_ptr](wxCommandEvent &) { move_row(row_ptr, -1); });
    row_sizer->Add(row->up, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, em / 4);

    row->down = make_btn(wxString::FromUTF8("\xE2\x96\xBC")); // down triangle
    row->down->Bind(wxEVT_BUTTON, [this, row_ptr](wxCommandEvent &) { move_row(row_ptr, 1); });
    row_sizer->Add(row->down, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, em);

    row->remove = make_btn(_L("Remove"));
    row->remove->Bind(wxEVT_BUTTON, [this, row_ptr](wxCommandEvent &) { remove_row(row_ptr); });
    row_sizer->Add(row->remove, 0, wxALIGN_CENTER_VERTICAL);

    row->panel->SetSizer(row_sizer);
    // The dialog-wide dark pass ran before this row existed; its inputs take the input colours here, the combo's
    // drawn face and list those of a theme switch rather than the label colour UpdateDarkUI sets
    wxGetApp().UpdateDarkUI(row->name);
    row->name->SysColorsChanged();
    wxGetApp().UpdateDarkUI(row->z_offset);
    m_rows.push_back(std::move(row));

    relayout_rows();
}

void BedTypesDialog::add_new_row()
{
    if (m_rows.size() >= kMaxBedTypes)
        return;

    BedType type;
    type.z_offset = 0.;
    // The first "Bed type N" no row is named yet
    for (size_t n = 1;; ++n)
    {
        const std::string name = into_u8(format_wxstr(_L("Build plate %1%"), n));
        // Against the typed text, which the combo's value follows only when the field loses the focus
        bool taken = false;
        for (const auto &row : m_rows)
            if (bed_type_names_equal(scrub_bed_type_name(into_u8(row->name->GetTextCtrl()->GetValue())), name))
            {
                taken = true;
                break;
            }
        if (!taken)
        {
            type.name = name;
            break;
        }
    }
    add_row(type, std::string());

    // Show the new row with its name selected, ready to be typed over
    const Row &row = *m_rows.back();
    m_rows_panel->ScrollToChild(row.panel);
    row.name->GetTextCtrl()->SetFocus();
    row.name->GetTextCtrl()->SelectAll();
}

void BedTypesDialog::remove_row(const Row *row)
{
    // The list is never empty
    if (m_rows.size() <= 1)
        return;
    const auto it = std::find_if(m_rows.begin(), m_rows.end(), [row](const auto &r) { return r.get() == row; });
    if (it == m_rows.end())
        return;

    const bool was_installed = (*it)->installed->GetValue();
    m_rows_sizer->Detach((*it)->panel);
    (*it)->panel->Destroy();
    m_rows.erase(it);

    // The plate is printer-wide: a removed installed row hands the radio button to the first row
    if (was_installed)
        m_rows.front()->installed->SetValue(true);
    update_remove_tooltips();

    relayout_rows();
}

void BedTypesDialog::on_installed_picked(const Row *row)
{
    // The clicked row's button on, every other row's off
    for (const auto &other : m_rows)
    {
        const bool picked = other.get() == row;
        if (other->installed->GetValue() != picked)
            other->installed->SetValue(picked);
    }
    update_remove_tooltips();
}

void BedTypesDialog::update_remove_tooltips()
{
    // Only the row whose radio button is on says what its removal does
    const wxString tip = _L("This build plate is installed. Removing it installs the first build plate of the list.");
    for (const auto &row : m_rows)
    {
        if (row->installed->GetValue())
        {
            if (row->remove->GetToolTipText() != tip)
                row->remove->SetToolTip(tip);
        }
        else if (row->remove->GetToolTip() != nullptr)
            row->remove->UnsetToolTip();
    }
}

void BedTypesDialog::move_row(const Row *row, int direction)
{
    const auto it = std::find_if(m_rows.begin(), m_rows.end(), [row](const auto &r) { return r.get() == row; });
    if (it == m_rows.end())
        return;

    const auto index = std::distance(m_rows.begin(), it);
    const auto target = index + direction;
    if (target < 0 || target >= static_cast<long>(m_rows.size()))
        return;

    std::swap(m_rows[index], m_rows[target]);
    relayout_rows();
}

void BedTypesDialog::relayout_rows()
{
    const int em = wxGetApp().em_unit();

    // Rebuild the sizer order from the vector; Clear(false) detaches without destroying
    m_rows_sizer->Clear(false);
    for (size_t i = 0; i < m_rows.size(); ++i)
    {
        Row &row = *m_rows[i];
        m_rows_sizer->Add(row.panel, 0, wxEXPAND | wxBOTTOM, em / 2);
        row.up->Enable(i > 0);
        row.down->Enable(i + 1 < m_rows.size());
        // The last remaining row cannot be removed
        row.remove->Show(m_rows.size() > 1);
        row.panel->Layout();
    }
    if (m_add_btn != nullptr)
        m_add_btn->Enable(m_rows.size() < kMaxBedTypes);

    m_rows_panel->GetContentPanel()->Layout();
    m_rows_panel->FitInside(); // recomputes the custom scrollbar
    Layout();
}

bool BedTypesDialog::collect(std::vector<BedType> &out)
{
    out.clear();

    // Tells the user what to correct and puts the cursor in the field
    auto refuse = [this](const Row &row, ::TextInput *field, const wxString &message)
    {
        MessageDialog dlg(this, message, _L("Edit build plates"), wxOK | wxICON_WARNING);
        dlg.ShowModal();
        m_rows_panel->ScrollToChild(row.panel);
        field->GetTextCtrl()->SetFocus();
        field->GetTextCtrl()->SelectAll();
        return false;
    };

    for (const auto &row : m_rows)
    {
        // The name as stored: one line, trimmed, within the length limit. Read from the typed text: the combo's value
        // is its list's selected item, which follows the text only when the field loses the focus
        std::string name = scrub_bed_type_name(into_u8(row->name->GetTextCtrl()->GetValue()));
        // One spelling per name: a typed variant takes the listed spelling; the rows above need no pass, since a
        // repeated name is refused below
        for (const std::string &listed : m_names)
            if (bed_type_names_equal(listed, name))
            {
                name = listed;
                break;
            }
        if (name.empty())
            return refuse(*row, row->name, _L("Every build plate needs a unique name. This one is empty."));
        for (const BedType &other : out)
            if (bed_type_names_equal(other.name, name))
                return refuse(*row, row->name,
                              format_wxstr(_L("Two build plates are named \"%1%\". Build plate names must be unique; "
                                              "rename one before saving."),
                                           from_u8(name)));

        double z_offset = 0.;
        if (!parse_z_offset(row->z_offset->GetValue(), z_offset))
            return refuse(*row, row->z_offset,
                          format_wxstr(_L("The Z offset of \"%1%\" must be a number with at most three decimals."),
                                       from_u8(name)));

        BedType type;
        type.name = name;
        type.z_offset = z_offset;
        out.push_back(type);
    }
    // The rows always hold one entry; an empty result would leave the printer without a bed type
    return !out.empty();
}

void BedTypesDialog::on_dpi_changed(const wxRect & /*suggested_rect*/)
{
    const int em = em_unit();
    msw_buttons_rescale(this, em, {wxID_OK, wxID_CANCEL});
    for (const auto &row : m_rows)
    {
        row->name->Rescale();
        row->z_offset->Rescale();
    }
    Fit();
    Refresh();
}

BedTypesDialog::~BedTypesDialog()
{
    if (s_open_editor == this)
        s_open_editor = nullptr;
}

BedTypesDialog *BedTypesDialog::open_dialog()
{
    return s_open_editor;
}

void BedTypesDialog::set_name_and_ok(size_t row, const wxString &text)
{
    if (row >= m_rows.size())
        return;
    m_rows[row]->name->SetValue(text);
    // The OK handler bound on the dialog runs as a click on the button reaches it; a refused collect keeps the dialog
    // open
    wxCommandEvent ok(wxEVT_BUTTON, wxID_OK);
    ok.SetEventObject(FindWindowById(wxID_OK, this));
    GetEventHandler()->ProcessEvent(ok);
}

} // namespace DSKY
