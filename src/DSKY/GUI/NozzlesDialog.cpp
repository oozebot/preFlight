///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "NozzlesDialog.hpp"

#include <wx/button.h>
#include <wx/panel.h>
#include <wx/radiobut.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <boost/algorithm/string/trim.hpp>
#include <boost/log/trivial.hpp>

#include "Field.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "MainFrame.hpp"
#include "MsgDialog.hpp"
#include "Plater.hpp"
#include "Tab.hpp"
#include "format.hpp"
#include "wxExtensions.hpp"
#include "Widgets/CheckBox.hpp"
#include "Widgets/ComboBox.hpp"
#include "Widgets/DropDown.hpp"
#include "Widgets/ScrollablePanel.hpp"
#include "Widgets/SpinInput.hpp"
#include "Widgets/TextInput.hpp"
#include "Widgets/UIColors.hpp"
#include "luminary/config/catalog/PrintConfig.hpp"
#include "luminary/config/nozzles/TunedNozzles.hpp"
#include "luminary/core/Prelude.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/layer/print/Print.hpp"
#include "luminary/model/custom_gcode/CustomGCode.hpp"
#include "luminary/model/scene/Model.hpp"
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

// A diameter as typed: digits with either decimal separator, within the limits. No sign and no exponent, so the
// value is what the field shows.
static bool parse_nozzle_diameter(const wxString &text, double &value)
{
    std::string s = into_u8(text);
    boost::trim(s);
    if (s.empty())
        return false;
    if (const size_t comma = s.find(','); comma != std::string::npos)
        s[comma] = '.';
    size_t digits = 0;
    bool point = false;
    for (const char c : s)
    {
        if (c == '.')
        {
            if (point)
                return false;
            point = true;
        }
        else if (c >= '0' && c <= '9')
            ++digits;
        else
            return false;
    }
    if (digits == 0)
        return false;
    return wxString::FromUTF8(s).ToCDouble(&value) && std::isfinite(value) && value >= kMinNozzleDiameter &&
           value <= kMaxNozzleDiameter;
}

// The flag columns' header texts; each column is as wide as its header, its checkbox centred in that width
static wxString high_flow_header()
{
    return _L("High flow");
}

static wxString hardened_header()
{
    return _L("Hardened");
}

// The installed column's header; the column is as wide as it, the radio button centred in that width
static wxString installed_header()
{
    return _L("Installed");
}

// At least two em, so a short header still holds the checkbox or the radio button; half an em past the measured
// text, since a centred header sized to the exact extent lost its last letter to the native text field's own
// insets on a 2x macOS display
static int flag_column_width(const wxWindow *win, const wxString &header)
{
    const int em = wxGetApp().em_unit();
    return std::max(win->GetTextExtent(header).x + em / 2, 2 * em);
}

// Byte order with the ASCII letters folded to lower case, so "abc" sorts before "Bondtech"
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

// Appends a non-empty identifier unless an entry equals it ignoring case, so the first spelling met is the one kept
static void add_identifier(std::vector<std::string> &list, const std::string &identifier)
{
    if (identifier.empty())
        return;
    for (const std::string &entry : list)
        if (nozzle_identifiers_equal(entry, identifier))
            return;
    list.push_back(identifier);
}

std::vector<std::string> printer_nozzle_values(const DynamicPrintConfig &config)
{
    const auto *identifiers = config.option<ConfigOptionStrings>("nozzle");
    return identifiers != nullptr ? identifiers->values : std::vector<std::string>();
}

bool printer_nozzle_high_flow(const DynamicPrintConfig &config, size_t extruder)
{
    const auto *high_flow = config.option<ConfigOptionBools>("nozzle_high_flow");
    return high_flow != nullptr && !high_flow->values.empty() && high_flow->get_at(extruder);
}

bool printer_nozzle_hardened(const DynamicPrintConfig &config, size_t extruder)
{
    const auto *hardened = config.option<ConfigOptionBools>("nozzle_hardened");
    return hardened != nullptr && !hardened->values.empty() && hardened->get_at(extruder);
}

Nozzle printer_nozzle_identity(const DynamicPrintConfig &config, size_t extruder)
{
    // The engine's reader: the same rule for a short, missing or empty vector
    return installed_nozzle_identity(config, extruder);
}

Nozzle printer_installed_nozzle(const DynamicPrintConfig &config, const PrinterNozzles &nozzles, size_t extruder)
{
    if (extruder < nozzles.installed.size() && nozzles.installed[extruder] >= 0 &&
        size_t(nozzles.installed[extruder]) < nozzles.list.size())
        return nozzles.list[size_t(nozzles.installed[extruder])];
    Nozzle facts = printer_nozzle_identity(config, extruder);
    facts.identifier.clear();
    return facts;
}

wxString nozzle_description(const Nozzle &nozzle)
{
    wxString text = from_u8(float_to_string_decimal_point(nozzle.diameter, 2)) + "mm";
    if (nozzle.high_flow)
        text += ", " + high_flow_header();
    if (nozzle.hardened)
        text += ", " + hardened_header();
    if (!nozzle.identifier.empty())
        text += ", " + from_u8(nozzle.identifier);
    return text;
}

std::vector<std::string> nozzle_identifiers_in_use()
{
    std::vector<std::string> identifiers;
    if (wxGetApp().preset_bundle == nullptr)
        return identifiers;
    // The collection's iteration skips the default presets
    for (const Preset &preset : wxGetApp().preset_bundle->printers)
    {
        if (!preset.is_visible)
            continue;
        const auto *records = preset.config.option<ConfigOptionStrings>("nozzles");
        if (records == nullptr)
            continue;
        // A listing: a record that does not parse is left out, as every reader leaves it out
        for (const Nozzle &nozzle : parse_nozzles(records->values).nozzles)
            add_identifier(identifiers, nozzle.identifier);
    }
    std::sort(identifiers.begin(), identifiers.end(), less_ignoring_ascii_case);
    return identifiers;
}

// The pin's records' descriptions joined by a separator; empty for an empty or missing pin
static wxString tuned_nozzle_descriptions(const DynamicPrintConfig &config, const wxString &separator)
{
    wxString text;
    for (const Nozzle &nozzle : read_tuned_nozzles(config).nozzles)
    {
        if (!text.empty())
            text += separator;
        text += nozzle_description(nozzle);
    }
    return text;
}

wxString tuned_nozzle_text(const DynamicPrintConfig &config)
{
    // An identifier may hold "; " itself, so the text is for reading; the records are the value
    const wxString text = tuned_nozzle_descriptions(config, "; ");
    return text.empty() ? _L("Any nozzle") : text;
}

wxString tuned_nozzle_tooltip(const DynamicPrintConfig &config)
{
    const wxString lines = tuned_nozzle_descriptions(config, "\n");
    if (!lines.empty())
        return lines;
    const ConfigOptionDef *def = print_config_def.get("print_nozzles");
    return def != nullptr && !def->tooltip.empty() ? _(def->tooltip) : wxString();
}

std::vector<unsigned int> plater_used_extruders()
{
    // The plater pointer is assigned only after the prints exist, so this one check covers both
    Plater *plater = wxGetApp().plater();
    if (plater == nullptr)
        return {0};
    // The active bed's print and its custom tool changes, as Print::validate collects them
    std::vector<unsigned int> used = plater->active_fff_print().extruders();
    for (const CustomGCode::Item &item : plater->model().custom_gcode_per_print_z().gcodes)
        if (item.type == CustomGCode::ToolChange && item.extruder > 0)
            used.push_back(static_cast<unsigned int>(item.extruder - 1));
    sort_remove_duplicates(used);
    if (used.empty())
        used.push_back(0);
    return used;
}

wxString tuned_nozzle_warning_text(const DynamicPrintConfig &config, const std::vector<unsigned int> &used)
{
    const std::vector<unsigned int> mismatch = tuned_nozzle_mismatch_extruders(config, used);
    if (mismatch.empty())
        return wxString();
    // One shape whatever the count: the records as a list, then one line per extruder with its installed nozzle, so
    // the text ends past the list where the notice draws its link. Each item is marked with a dash (the
    // notification font is not checked for a bullet glyph); its leading spaces survive the notification's line split
    wxString text = _L("This print profile was tuned on:");
    for (const Nozzle &record : read_tuned_nozzles(config).nozzles)
        text += "\n  - " + nozzle_description(record);
    for (const unsigned int extruder : mismatch)
        text += "\n" + format_wxstr(_L("Installed on extruder %1%: %2%"), extruder + 1,
                                    nozzle_description(printer_nozzle_identity(config, extruder)));
    return text;
}

wxString tuned_nozzle_line_warning_text(const DynamicPrintConfig &print_config)
{
    if (wxGetApp().preset_bundle == nullptr)
        return wxString();
    // The check reads the pin and the installed keys only, so a copy of them stands for the two configs
    DynamicPrintConfig scratch;
    if (const ConfigOption *pin = print_config.option("print_nozzles"))
        scratch.set_key_value("print_nozzles", pin->clone());
    const DynamicPrintConfig &printer = wxGetApp().preset_bundle->printers.get_edited_preset().config;
    for (const char *key : {"nozzle_diameter", "nozzle_high_flow", "nozzle_hardened", "nozzle"})
        if (const ConfigOption *opt = printer.option(key))
            scratch.set_key_value(key, opt->clone());
    return tuned_nozzle_warning_text(scratch, plater_used_extruders());
}

PrinterNozzles printer_nozzles(const DynamicPrintConfig &config)
{
    PrinterNozzles out;
    // Normalization reads and writes these keys only, so a copy of them stands for the config
    DynamicPrintConfig copy;
    for (const char *key : {"nozzle_diameter", "nozzle_high_flow", "nozzle_hardened", "nozzles", "nozzle"})
        if (const ConfigOption *opt = config.option(key))
            copy.set_key_value(key, opt->clone());
    if (!copy.has("nozzle_diameter"))
        return out;
    normalize_nozzles_into(copy, &out.list);
    // Each extruder's entry is the one with its identity as normalization left it
    const size_t count = copy.option<ConfigOptionFloats>("nozzle_diameter")->values.size();
    out.installed.assign(count, -1);
    for (size_t i = 0; i < count; ++i)
    {
        const Nozzle identity = printer_nozzle_identity(copy, i);
        if (const Nozzle *entry = find_nozzle(out.list, identity.diameter, identity.high_flow, identity.hardened,
                                              identity.identifier))
            out.installed[i] = int(entry - out.list.data());
    }
    return out;
}

::ComboBox *create_nozzle_selector(wxWindow *parent, std::function<void()> open_editor)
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
    // After the fixed icon, which the width counts
    selector->SetMinSize(wxSize(nozzle_selector_width(*selector), -1));
    return selector;
}

int nozzle_selector_width(const ::ComboBox &selector)
{
    return selector.DisplayWidthFor("0.00mm");
}

void show_nozzle_selector(::ComboBox &selector, const DynamicPrintConfig &config, size_t extruder)
{
    const PrinterNozzles nozzles = printer_nozzles(config);
    std::vector<wxString> descriptions;
    descriptions.reserve(nozzles.list.size());
    for (const Nozzle &nozzle : nozzles.list)
        descriptions.push_back(nozzle_description(nozzle));
    bool same_items = selector.GetCount() == descriptions.size();
    for (size_t i = 0; same_items && i < descriptions.size(); ++i)
        same_items = selector.GetString(static_cast<unsigned int>(i)) == descriptions[i];
    if (!same_items)
    {
        selector.Clear();
        for (const wxString &description : descriptions)
            selector.Append(description);
    }

    const int row = extruder < nozzles.installed.size() ? nozzles.installed[extruder] : -1;
    selector.SetSelection(row >= 0 ? row : wxNOT_FOUND);
    // The face shows the diameter alone; the selection wrote the item's description there
    const Nozzle installed = printer_installed_nozzle(config, nozzles, extruder);
    selector.SetTextLabel(from_u8(float_to_string_decimal_point(installed.diameter, 2)) + "mm");
    const wxString tooltip = nozzle_description(installed);
    if (selector.GetToolTipText() != tooltip)
        selector.SetToolTip(tooltip);
}

void pick_nozzle_from_selector(::ComboBox &selector, size_t extruder)
{
    if (wxGetApp().preset_bundle == nullptr)
        return;
    const int row = selector.GetSelection();
    const PrinterNozzles nozzles = printer_nozzles(wxGetApp().preset_bundle->printers.get_edited_preset().config);
    if (row >= 0 && size_t(row) < nozzles.list.size() && extruder < nozzles.installed.size() &&
        row != nozzles.installed[extruder])
        wxGetApp().install_nozzle_identity(extruder, nozzles.list[size_t(row)]);
    // Read again after the install; a refused pick or the installed row leaves the config as it was
    show_nozzle_selector(selector, wxGetApp().preset_bundle->printers.get_edited_preset().config, extruder);
}

void theme_nozzle_selector(::ComboBox &selector)
{
    selector.SysColorsChanged();
    // The gear's bundle for the active palette
    selector.SetFixedIcon(*get_bmp_bundle("cog"));
    selector.Refresh();
}

// The nozzle editor while one exists; the dialog is modal, so there is at most one
static NozzlesDialog *s_open_editor = nullptr;

NozzlesDialog::NozzlesDialog(wxWindow *parent, const std::vector<Nozzle> &nozzles, const std::vector<int> &installed,
                             size_t extruder)
    // No wxRESIZE_BORDER: a fixed-size dialog avoids the native corner resize grip; the scroll area
    // handles long lists.
    : DPIDialog(parent, wxID_ANY, _L("Edit nozzles"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE)
    , m_extruder_count(installed.size())
    , m_extruder(extruder)
{
    s_open_editor = this;
    SetFont(wxGetApp().normal_font());
    SetBackgroundColour(UIColors::PanelBackground());

    const int em = wxGetApp().em_unit();
    auto *main_sizer = new wxBoxSizer(wxVERTICAL);

    // The extruder the dialog is about as a heading on every printer, then what the dialog does
    auto *heading = new wxStaticText(this, wxID_ANY, wxString::Format(_L("Extruder %zu"), m_extruder + 1));
    heading->SetFont(wxGetApp().bold_font());
    theme_panel(heading);
    main_sizer->Add(heading, 0, wxLEFT | wxRIGHT | wxTOP, em);

    auto *hint = new wxStaticText(
        this, wxID_ANY,
        _L("Pick the nozzle installed on this extruder. Add, edit or remove this printer's nozzles here.\nTwo nozzles "
           "with the same size and flags need different identifiers so you can tell them apart."));
    hint->Wrap(58 * em);
    theme_panel(hint);
    main_sizer->Add(hint, 0, wxALL, em);

    // Column headers in the widths of the row's controls, on a band that spans the table
    auto *header = new wxPanel(this, wxID_ANY);
    auto *header_sizer = new wxBoxSizer(wxHORIZONTAL);
    auto add_header = [&](const wxString &text, int width, int gap, long style = 0)
    {
        auto *label = new wxStaticText(header, wxID_ANY, text, wxDefaultPosition, wxSize(width, -1), style);
        header_sizer->Add(label, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, gap);
        return label;
    };
    const int unit_width = GetTextExtent(_L("mm")).x;
    // The flag columns' headers, centred over the radio buttons and the checkboxes, which are centred in their cells
    const long centred = wxALIGN_CENTRE_HORIZONTAL | wxST_NO_AUTORESIZE;
    add_header(installed_header(), flag_column_width(this, installed_header()), em, centred);
    add_header(_L("Diameter"), 7 * em, em / 4 + unit_width + em);
    add_header(high_flow_header(), flag_column_width(this, high_flow_header()), em, centred);
    add_header(hardened_header(), flag_column_width(this, hardened_header()), em, centred);
    add_header(_L("Identifier"), 10 * em, 0);
    header->SetSizer(header_sizer);
    main_sizer->Add(header, 0, wxEXPAND | wxLEFT | wxRIGHT, em);

    // Custom scrollable panel (themed scrollbar and background), not a native wxScrolledWindow.
    m_rows_panel = new ScrollablePanel(this, wxID_ANY);
    m_rows_panel->SetMinSize(wxSize(62 * em, 16 * em));
    theme_table(m_rows_panel);
    theme_table(m_rows_panel->GetContentPanel());
    m_rows_sizer = new wxBoxSizer(wxVERTICAL);
    m_rows_panel->SetSizer(m_rows_sizer); // delegates to the content panel
    main_sizer->Add(m_rows_panel, 1, wxEXPAND | wxLEFT | wxRIGHT, em);

    // The identifier list, before the rows that show it: this printer's spellings first, so they win over another
    // printer's, then every other printer's identifiers, sorted ignoring case
    for (size_t r = 0; r < nozzles.size() && r < kMaxNozzles; ++r)
        add_identifier(m_identifiers, nozzles[r].identifier);
    for (const std::string &identifier : nozzle_identifiers_in_use())
        add_identifier(m_identifiers, identifier);
    std::sort(m_identifiers.begin(), m_identifiers.end(), less_ignoring_ascii_case);

    // The rows in the list's order. Normalization never leaves a printer without an entry; a list that is empty anyway
    // starts from one default entry.
    for (size_t r = 0; r < nozzles.size() && m_rows.size() < kMaxNozzles; ++r)
        add_row(nozzles[r]);
    if (m_rows.empty())
        add_row(Nozzle());
    // Every extruder on its installed row, the radio button on for the dialog's extruder; an extruder without an
    // entry stays on no row until the user picks one
    for (size_t i = 0; i < m_extruder_count; ++i)
        if (installed[i] >= 0 && size_t(installed[i]) < m_rows.size())
        {
            Row &row = *m_rows[size_t(installed[i])];
            row.installed_on[i] = true;
            if (i == m_extruder)
                row.installed->SetValue(true);
        }
    update_remove_tooltips();

    m_add_btn = new wxButton(this, wxID_ANY, _L("Add nozzle"));
    wxGetApp().SetWindowVariantForButton(m_add_btn);
    wxGetApp().UpdateDarkUI(m_add_btn);
    m_add_btn->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { add_new_row(); });
    m_add_btn->Enable(m_rows.size() < kMaxNozzles);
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
            std::vector<Nozzle> edited;
            if (!collect(edited))
                return;
            m_output = std::move(edited);

            // The rows are in the output's order: per extruder, the row it is installed on, or -1
            m_installed_after.assign(m_extruder_count, -1);
            for (size_t i = 0; i < m_extruder_count; ++i)
                for (size_t r = 0; r < m_rows.size(); ++r)
                    if (m_rows[r]->installed_on[i])
                    {
                        m_installed_after[i] = int(r);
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
    theme_panel(heading);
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
        theme_table(row->high_flow);
        theme_table(row->hardened);
        // The pass set the list's text to the label colour; the input colours, as a row added later has them
        row->identifier->SysColorsChanged();
    }
    SetSizer(main_sizer);
    main_sizer->SetSizeHints(this);
    this->CenterOnParent();
}

double NozzlesDialog::row_diameter(const Row &row) const
{
    double diameter = row.diameter;
    if (field_diameter(row, diameter))
        return diameter;
    // Text that is not a diameter: the row's own diameter stands in, and OK refuses the text
    DBG_COUNT_LOAD("NOZZLE_DIALOG_DIAMETER_UNREAD");
    BOOST_LOG_TRIVIAL(info) << "Nozzles dialog: NOZZLE_DIALOG_DIAMETER_UNREAD reason=not_a_diameter text=\""
                            << into_u8(row.diameter_spin->GetText()->GetValue()) << "\"";
    return row.diameter;
}

bool NozzlesDialog::field_diameter(const Row &row, double &diameter) const
{
    diameter = row.diameter;
    const wxString text = row.diameter_spin->GetText()->GetValue();
    return text == row.diameter_text || parse_nozzle_diameter(text, diameter);
}

bool NozzlesDialog::row_high_flow(const Row &row) const
{
    return row.high_flow->GetValue();
}

void NozzlesDialog::add_row(const Nozzle &nozzle)
{
    const int em = wxGetApp().em_unit();
    wxWindow *content = m_rows_panel->GetContentPanel();
    auto row = std::make_unique<Row>();
    row->diameter = nozzle.diameter;
    Row *row_ptr = row.get();

    row->panel = new wxPanel(content, wxID_ANY);
    theme_table(row->panel);
    auto *row_sizer = new wxBoxSizer(wxHORIZONTAL);

    // Installed on no extruder until the constructor, a pick or a remove says otherwise
    row->installed_on.assign(m_extruder_count, false);

    // The dialog's extruder's radio button, off, centred in a cell as wide as its column header. wxRB_SINGLE keeps
    // it out of any native group; the rows' exclusivity is kept by hand. Off explicitly: GTK creates a single radio
    // active, so a row that is not installed showed its radio on until a click.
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

    // Two decimals from the start: the digits are set before the control renders its value. The field shows the
    // diameter rounded; the row keeps the exact value until the user edits it.
    row->diameter_spin = new ::SpinInputDouble();
    row->diameter_spin->SetDigits(2);
    row->diameter_spin->Create(row->panel, wxString::FromDouble(nozzle.diameter, 2), "", wxDefaultPosition,
                               wxSize(7 * em, -1), 0, kMinNozzleDiameter, kMaxNozzleDiameter, nozzle.diameter, 0.05);
    // The field's text as built. Typing sends no event until Enter or a focus loss, and none at all for text the
    // field cannot read, so the readers compare the text itself with this one
    row->diameter_text = row->diameter_spin->GetText()->GetValue();
    row_sizer->Add(row->diameter_spin, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, em / 4);

    row->unit = new wxStaticText(row->panel, wxID_ANY, _L("mm"));
    theme_table(row->unit);
    row_sizer->Add(row->unit, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, em);

    // A flag's checkbox centred in a cell as wide as its column header, on the row's background
    auto add_flag = [&](const wxString &header, const wxString &tooltip, bool value)
    {
        auto *checkbox = new ::CheckBox(row->panel);
        checkbox->SetValue(value);
        checkbox->SetToolTip(tooltip);
        theme_table(checkbox);
        auto *cell = new wxBoxSizer(wxHORIZONTAL);
        cell->SetMinSize(wxSize(flag_column_width(this, header), -1));
        cell->AddStretchSpacer();
        cell->Add(checkbox, 0, wxALIGN_CENTER_VERTICAL);
        cell->AddStretchSpacer();
        row_sizer->Add(cell, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, em);
        return checkbox;
    };

    row->high_flow = add_flag(
        high_flow_header(),
        _L("Marks the nozzle as high flow. Filament profiles then use their high flow settings on this extruder."),
        nozzle.high_flow);

    row->hardened = add_flag(hardened_header(), _L("Marks the nozzle as safe for abrasive filaments."),
                             nozzle.hardened);

    // Optional, last: tells apart two nozzles with the same diameter and flags. Free text with the identifiers the
    // instance's printers use on the arrow, so a nozzle shared between printers is spelled one way; 10 em of text
    // plus the arrow
    row->identifier = new ::ComboBox(row->panel, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(12 * em, -1), 0,
                                     nullptr, DD_NO_CHECK_ICON);
    for (const std::string &identifier : m_identifiers)
        row->identifier->Append(from_u8(identifier));
    row->identifier->SetValue(from_u8(nozzle.identifier));
    row->identifier->GetTextCtrl()->SetMaxLength(static_cast<unsigned long>(kMaxNozzleIdentifierLength));
    row->identifier->SetToolTip(_L("Optional. Tells two nozzles with the same size and flags apart, such as different "
                                   "manufacturers or model numbers."));
    row_sizer->Add(row->identifier, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, em / 2);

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
    wxGetApp().UpdateDarkUI(row->identifier);
    row->identifier->SysColorsChanged();
    wxGetApp().UpdateDarkUI(row->diameter_spin);
    m_rows.push_back(std::move(row));

    relayout_rows();
}

void NozzlesDialog::add_new_row()
{
    if (m_rows.size() >= kMaxNozzles)
        return;

    // 0.4, both flags off, no identifier, installed on no extruder
    add_row(Nozzle());

    // Show the new row with its diameter selected, ready to be typed over
    const Row &row = *m_rows.back();
    m_rows_panel->ScrollToChild(row.panel);
    row.diameter_spin->GetText()->SetFocus();
    row.diameter_spin->GetText()->SelectAll();
}

void NozzlesDialog::remove_row(const Row *row)
{
    // The list is never empty
    if (m_rows.size() <= 1)
        return;
    const auto it = std::find_if(m_rows.begin(), m_rows.end(), [row](const auto &r) { return r.get() == row; });
    if (it == m_rows.end())
        return;

    // An extruder installed on the removed row takes the first remaining row with the same diameter and flags, else
    // the first row
    const double diameter = row_diameter(**it);
    const bool high_flow = row_high_flow(**it);
    const bool hardened = (*it)->hardened->GetValue();
    std::vector<size_t> moved;
    for (size_t i = 0; i < (*it)->installed_on.size(); ++i)
        if ((*it)->installed_on[i])
            moved.push_back(i);

    m_rows_sizer->Detach((*it)->panel);
    (*it)->panel->Destroy();
    m_rows.erase(it);

    if (!moved.empty())
    {
        Row *target = m_rows.front().get();
        for (const auto &other : m_rows)
        {
            Nozzle facts;
            facts.diameter = row_diameter(*other);
            facts.high_flow = row_high_flow(*other);
            facts.hardened = other->hardened->GetValue();
            if (nozzle_has_facts(facts, diameter, high_flow, hardened))
            {
                target = other.get();
                break;
            }
        }
        // The removed row was each moved extruder's only row; the radio button follows the dialog's extruder
        for (const size_t i : moved)
            if (i < target->installed_on.size())
            {
                target->installed_on[i] = true;
                if (i == m_extruder)
                    target->installed->SetValue(true);
            }
        update_remove_tooltips();
    }

    relayout_rows();
}

void NozzlesDialog::on_installed_picked(const Row *row)
{
    // The native control turned the clicked button on; the clicked row takes the dialog's extruder and every other
    // row lets it go
    for (const auto &other : m_rows)
    {
        const bool picked = other.get() == row;
        if (m_extruder < other->installed_on.size())
            other->installed_on[m_extruder] = picked;
        if (!picked && other->installed->GetValue())
            other->installed->SetValue(false);
    }
    update_remove_tooltips();
}

void NozzlesDialog::update_remove_tooltips()
{
    // A single extruder needs no number: its row's radio button shows it
    const wxString single_tip = _L("Installed on this extruder. Removing it moves the extruder to the first remaining "
                                   "nozzle with the same size and flags, or to the first in the list.");
    for (const auto &row : m_rows)
    {
        // The one-based numbers of the extruders installed on the row, "2, 5": the one radio button shows only the
        // dialog's extruder
        wxString numbers;
        unsigned int count = 0;
        for (size_t i = 0; i < row->installed_on.size(); ++i)
            if (row->installed_on[i])
            {
                if (!numbers.empty())
                    numbers += ", ";
                numbers += wxString::Format("%zu", i + 1);
                ++count;
            }
        if (numbers.empty())
        {
            if (row->remove->GetToolTip() != nullptr)
                row->remove->UnsetToolTip();
            continue;
        }
        // Several extruders on one row (every extruder on the same nozzle) take the plural form
        const wxString tip = m_extruder_count > 1
                                 ? format_wxstr(_L_PLURAL("Installed on extruder %1%. Removing it moves that extruder "
                                                          "to the first remaining nozzle with the same size and "
                                                          "flags, or to the first in the list.",
                                                          "Installed on extruders %1%. Removing it moves those "
                                                          "extruders to the first remaining nozzle with the same size "
                                                          "and flags, or to the first in the list.",
                                                          count),
                                                numbers)
                                 : single_tip;
        if (row->remove->GetToolTipText() != tip)
            row->remove->SetToolTip(tip);
    }
}

void NozzlesDialog::move_row(const Row *row, int direction)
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

void NozzlesDialog::relayout_rows()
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
        m_add_btn->Enable(m_rows.size() < kMaxNozzles);

    m_rows_panel->GetContentPanel()->Layout();
    m_rows_panel->FitInside(); // recomputes the custom scrollbar
    Layout();
}

bool NozzlesDialog::collect(std::vector<Nozzle> &out)
{
    out.clear();

    // Tells the user what to correct and puts the cursor in the field
    auto refuse = [this](const Row &row, wxTextCtrl *field, const wxString &message)
    {
        MessageDialog dlg(this, message, _L("Edit nozzles"), wxOK | wxICON_WARNING);
        dlg.ShowModal();
        m_rows_panel->ScrollToChild(row.panel);
        field->SetFocus();
        field->SelectAll();
        return false;
    };

    for (const auto &row : m_rows)
    {
        // A row whose field the user did not change keeps its diameter exactly; a changed one takes what its field
        // shows
        double diameter = row->diameter;
        if (!field_diameter(*row, diameter))
        {
            DBG_COUNT_LOAD("NOZZLE_DIALOG_DIAMETER_REFUSED");
            BOOST_LOG_TRIVIAL(info) << "Nozzles dialog: NOZZLE_DIALOG_DIAMETER_REFUSED reason=not_a_diameter text=\""
                                    << into_u8(row->diameter_spin->GetText()->GetValue()) << "\"";
            return refuse(*row, row->diameter_spin->GetText(),
                          format_wxstr(_L("Enter a diameter between %1% and %2% mm."),
                                       double_to_string(kMinNozzleDiameter), double_to_string(kMaxNozzleDiameter)));
        }

        Nozzle nozzle;
        nozzle.diameter = diameter;
        nozzle.high_flow = row_high_flow(*row);
        nozzle.hardened = row->hardened->GetValue();
        // The identifier as stored: one line, trimmed, within the length limit. Read from the typed text: the combo's
        // value is its list's selected item, which follows the text only when the field loses the focus
        nozzle.identifier = scrub_nozzle_identifier(into_u8(row->identifier->GetTextCtrl()->GetValue()));
        // One spelling per identifier: a typed variant takes the listed spelling, else the spelling of a row above
        if (!nozzle.identifier.empty())
        {
            const std::string *spelling = nullptr;
            for (const std::string &listed : m_identifiers)
                if (nozzle_identifiers_equal(listed, nozzle.identifier))
                {
                    spelling = &listed;
                    break;
                }
            for (size_t i = 0; spelling == nullptr && i < out.size(); ++i)
                if (nozzle_identifiers_equal(out[i].identifier, nozzle.identifier))
                    spelling = &out[i].identifier;
            if (spelling != nullptr)
                nozzle.identifier = *spelling;
        }
        for (const Nozzle &other : out)
            if (same_nozzle(other, nozzle))
                return refuse(*row, row->identifier->GetTextCtrl(),
                              format_wxstr(_L("Two nozzles are identical (%1%). Give one a different identifier, or "
                                              "remove it."),
                                           nozzle_description(nozzle)));
        out.push_back(nozzle);
    }
    // The rows always hold one entry; an empty result would leave the printer without a nozzle
    return !out.empty();
}

void NozzlesDialog::on_dpi_changed(const wxRect & /*suggested_rect*/)
{
    const int em = em_unit();
    msw_buttons_rescale(this, em, {wxID_OK, wxID_CANCEL});
    for (const auto &row : m_rows)
    {
        row->identifier->Rescale();
        row->diameter_spin->Rescale();
        row->high_flow->Rescale();
        row->hardened->Rescale();
    }
    Fit();
    Refresh();
}

NozzlesDialog::~NozzlesDialog()
{
    if (s_open_editor == this)
        s_open_editor = nullptr;
}

NozzlesDialog *NozzlesDialog::open_dialog()
{
    return s_open_editor;
}

void NozzlesDialog::set_identifier_and_ok(size_t row, const wxString &text)
{
    if (row >= m_rows.size())
        return;
    m_rows[row]->identifier->SetValue(text);
    // The OK handler bound on the dialog runs as a click on the button reaches it; a refused collect keeps the dialog
    // open
    wxCommandEvent ok(wxEVT_BUTTON, wxID_OK);
    ok.SetEventObject(FindWindowById(wxID_OK, this));
    GetEventHandler()->ProcessEvent(ok);
}

// The Tuned for nozzle dialog while one exists; the dialog is modal, so there is at most one
static TunedNozzlesDialog *s_open_tuned_dialog = nullptr;

TunedNozzlesDialog::TunedNozzlesDialog(wxWindow *parent, const std::vector<Nozzle> &nozzles,
                                       const std::vector<bool> &tuned, const std::vector<bool> &foreign)
    // Fixed size as the editor is; the scroll area handles long lists
    : DPIDialog(parent, wxID_ANY, _L("Tuned for nozzle"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE)
{
    s_open_tuned_dialog = this;
    SetFont(wxGetApp().normal_font());
    SetBackgroundColour(UIColors::PanelBackground());

    const int em = wxGetApp().em_unit();
    auto *main_sizer = new wxBoxSizer(wxVERTICAL);

    auto *hint = new wxStaticText(
        this, wxID_ANY,
        _L("Tick the nozzles this print profile was tuned on. Nothing ticked means it works with any nozzle.\nGreyed "
           "nozzles aren't on this printer. Click Add to printer to add one, or untick it to drop it from the "
           "profile."));
    hint->Wrap(58 * em);
    theme_panel(hint);
    main_sizer->Add(hint, 0, wxALL, em);

    // The column headers on a band that spans the table: the Tuned cell as wide as its header, the checkbox centred
    // in that width, then the nozzle
    const wxString tuned_header = _L("Tuned");
    const int tuned_width = flag_column_width(this, tuned_header);
    auto *header = new wxPanel(this, wxID_ANY);
    auto *header_sizer = new wxBoxSizer(wxHORIZONTAL);
    header_sizer->Add(new wxStaticText(header, wxID_ANY, tuned_header, wxDefaultPosition, wxSize(tuned_width, -1),
                                       wxALIGN_CENTRE_HORIZONTAL | wxST_NO_AUTORESIZE),
                      0, wxALIGN_CENTER_VERTICAL | wxRIGHT, em);
    header_sizer->Add(new wxStaticText(header, wxID_ANY, _L("Nozzle")), 1, wxALIGN_CENTER_VERTICAL);
    header->SetSizer(header_sizer);
    main_sizer->Add(header, 0, wxEXPAND | wxLEFT | wxRIGHT, em);

    // Custom scrollable panel (themed scrollbar and background), the editor's size
    m_rows_panel = new ScrollablePanel(this, wxID_ANY);
    m_rows_panel->SetMinSize(wxSize(62 * em, 16 * em));
    wxWindow *content = m_rows_panel->GetContentPanel();
    auto *rows_sizer = new wxBoxSizer(wxVERTICAL);
    m_rows_panel->SetSizer(rows_sizer); // delegates to the content panel
    main_sizer->Add(m_rows_panel, 1, wxEXPAND | wxLEFT | wxRIGHT, em);

    // The default and the system printers cannot keep a nozzle list (check_nozzles_editable refuses them), so their
    // Add to printer is disabled and the refusal never opens over this dialog
    const Preset *printer = wxGetApp().preset_bundle != nullptr
                                ? &wxGetApp().preset_bundle->printers.get_selected_preset()
                                : nullptr;
    const bool printer_editable = printer != nullptr && !printer->is_default && !printer->is_system;

    // One line per nozzle, the checkbox then the description, a greyed one's Add to printer after it; every row
    // shown, since the printer's list and the pin are each cut at kMaxNozzles already and the panel scrolls
    const wxString not_on_printer = _L("Not on this printer.");
    m_rows.reserve(nozzles.size());
    for (size_t r = 0; r < nozzles.size(); ++r)
    {
        Row row;
        row.nozzle = nozzles[r];
        row.foreign = r < foreign.size() && foreign[r];

        row.checkbox = new ::CheckBox(content);
        row.checkbox->SetValue(r < tuned.size() && tuned[r]);
        auto *cell = new wxBoxSizer(wxHORIZONTAL);
        cell->SetMinSize(wxSize(tuned_width, -1));
        cell->AddStretchSpacer();
        cell->Add(row.checkbox, 0, wxALIGN_CENTER_VERTICAL);
        cell->AddStretchSpacer();

        row.description = new wxStaticText(content, wxID_ANY, nozzle_description(row.nozzle));

        auto *row_sizer = new wxBoxSizer(wxHORIZONTAL);
        row_sizer->Add(cell, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, em);
        row_sizer->Add(row.description, 0, wxALIGN_CENTER_VERTICAL);
        if (row.foreign)
        {
            row.checkbox->SetToolTip(not_on_printer);
            row.description->SetToolTip(not_on_printer);

            // Sized to its label as the editor's row buttons are
            row.add = new wxButton(content, wxID_ANY, _L("Add to printer"), wxDefaultPosition, wxDefaultSize,
                                   wxBU_EXACTFIT);
            wxGetApp().SetWindowVariantForButton(row.add);
            wxGetApp().UpdateDarkUI(row.add);
            row.add->Bind(wxEVT_BUTTON, [this, r](wxCommandEvent &) { add_to_printer(r); });
            if (!printer_editable)
            {
                row.add->Enable(false);
                row.add->SetToolTip(_L("Set up a printer profile to edit its nozzles."));
            }
            row_sizer->Add(row.add, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, em);
        }
        rows_sizer->Add(row_sizer, 0, wxEXPAND | wxBOTTOM, em / 2);
        m_rows.push_back(std::move(row));
    }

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
            std::vector<bool> ticked;
            size_t ticked_count = 0;
            for (const Row &row : m_rows)
            {
                ticked.push_back(row.checkbox->GetValue());
                if (ticked.back())
                    ++ticked_count;
            }
            // The pin's one form keeps kMaxNozzles records and drops the rest without a word, so more are refused
            if (ticked_count > kMaxNozzles)
            {
                MessageDialog dlg(this,
                                  format_wxstr(_L("A print profile can hold up to %1% nozzles. Untick some."),
                                               kMaxNozzles),
                                  _L("Tuned for nozzle"), wxOK | wxICON_WARNING);
                dlg.ShowModal();
                return;
            }
            m_tuned_after = std::move(ticked);
            EndModal(wxID_OK);
        },
        wxID_OK);
    this->Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent &) { EndModal(wxID_CANCEL); });

    wxGetApp().UpdateDlgDarkUI(this, true); // dark title bar + remove the native size grip
    // The pass above gives every child the input colour; the text, the header band and the table body take their
    // own colours back, then a nozzle the printer lacks takes the secondary text colour
    theme_panel(hint);
    theme_header(header);
    for (wxWindow *child : header->GetChildren())
        theme_header(child);
    theme_table(m_rows_panel);
    theme_table(content);
    for (const Row &row : m_rows)
    {
        theme_table(row.checkbox);
        theme_table(row.description);
        if (row.foreign)
            row.description->SetForegroundColour(active_palette().secondary_text);
    }
    SetSizer(main_sizer);
    main_sizer->SetSizeHints(this);
    this->CenterOnParent();
}

TunedNozzlesDialog::~TunedNozzlesDialog()
{
    if (s_open_tuned_dialog == this)
        s_open_tuned_dialog = nullptr;
}

TunedNozzlesDialog *TunedNozzlesDialog::open_dialog()
{
    return s_open_tuned_dialog;
}

void TunedNozzlesDialog::click_add_to_printer(size_t row)
{
    // A click reaches only a shown, enabled button, which only a greyed row has
    if (row >= m_rows.size() || !m_rows[row].foreign || m_rows[row].add == nullptr || !m_rows[row].add->IsShown() ||
        !m_rows[row].add->IsEnabled())
        return;
    add_to_printer(row);
}

void TunedNozzlesDialog::add_to_printer(size_t r)
{
    if (r >= m_rows.size() || !m_rows[r].foreign || wxGetApp().preset_bundle == nullptr)
        return;
    Row &row = m_rows[r];
    const Nozzle &record = row.nozzle;
    const auto on_printer = [&record]()
    {
        const PrinterNozzles now = printer_nozzles(wxGetApp().preset_bundle->printers.get_edited_preset().config);
        return find_nozzle(now.list, record.diameter, record.high_flow, record.hardened, record.identifier) != nullptr;
    };

    // The printer's list as it is at the click, so an earlier add stays on it
    PrinterNozzles nozzles = printer_nozzles(wxGetApp().preset_bundle->printers.get_edited_preset().config);
    if (find_nozzle(nozzles.list, record.diameter, record.high_flow, record.hardened, record.identifier) == nullptr)
    {
        if (nozzles.list.size() >= kMaxNozzles)
        {
            MessageDialog dlg(this, format_wxstr(_L("This printer already has %1% nozzles."), kMaxNozzles),
                              _L("Tuned for nozzle"), wxOK | wxICON_WARNING);
            dlg.ShowModal();
            return;
        }
        // Appended, so every extruder's installed index still names its entry and none lands on the new one
        nozzles.list.push_back(record);
        wxGetApp().commit_nozzles(nozzles.list, nozzles.installed);
        // A refused or failed write leaves the row greyed
        if (!on_printer())
            return;
    }
    show_as_printer_row(row);
}

void TunedNozzlesDialog::show_as_printer_row(Row &row)
{
    row.foreign = false;
    theme_table(row.description);
    row.description->Refresh();
    if (row.checkbox->GetToolTip() != nullptr)
        row.checkbox->UnsetToolTip();
    if (row.description->GetToolTip() != nullptr)
        row.description->UnsetToolTip();
    if (row.add != nullptr)
        row.add->Hide();
    m_rows_panel->GetContentPanel()->Layout();
    m_rows_panel->FitInside(); // recomputes the custom scrollbar
    Layout();
}

void TunedNozzlesDialog::on_dpi_changed(const wxRect & /*suggested_rect*/)
{
    msw_buttons_rescale(this, em_unit(), {wxID_OK, wxID_CANCEL});
    for (const Row &row : m_rows)
        row.checkbox->Rescale();
    Fit();
    Refresh();
}

void choose_tuned_nozzle(wxWindow * /*parent*/)
{
    if (wxGetApp().preset_bundle == nullptr)
        return;
    auto *tab = dynamic_cast<TabPrint *>(wxGetApp().get_tab(Preset::TYPE_PRINT));
    if (tab == nullptr)
        return;

    const PrinterNozzles nozzles = printer_nozzles(wxGetApp().preset_bundle->printers.get_edited_preset().config);
    const std::vector<Nozzle> pin =
        read_tuned_nozzles(wxGetApp().preset_bundle->prints.get_edited_preset().config).nozzles;
    // The pin's record with a nozzle's identity, or nullptr
    const auto record_of = [&pin](const Nozzle &nozzle) -> const Nozzle *
    {
        const auto it = std::find_if(pin.begin(), pin.end(),
                                     [&nozzle](const Nozzle &record) { return same_nozzle(record, nozzle); });
        return it != pin.end() ? &*it : nullptr;
    };

    // The rows: the printer's list, each ticked where the pin holds its identity, then each pin record the list
    // lacks, ticked and foreign, in the pin's order
    std::vector<Nozzle> rows = nozzles.list;
    std::vector<bool> tuned(rows.size(), false);
    for (size_t i = 0; i < rows.size(); ++i)
        tuned[i] = record_of(rows[i]) != nullptr;
    std::vector<bool> foreign(rows.size(), false);
    for (const Nozzle &record : pin)
        if (find_nozzle(nozzles.list, record.diameter, record.high_flow, record.hardened, record.identifier) == nullptr)
        {
            rows.push_back(record);
            tuned.push_back(true);
            foreign.push_back(true);
        }

    std::vector<bool> tuned_after;
    {
        // Over the main frame, as the editor opens for an extruder
        TunedNozzlesDialog dlg(wxGetApp().mainframe, rows, tuned, foreign);
        if (dlg.ShowModal() != wxID_OK)
            return;
        tuned_after = dlg.tuned_after();
    }

    // The pin: the ticked rows, a printer row keeping the pin's record when the pin holds its identity (its exact
    // diameter), a foreign row being a record of the pin already. A row added to the printer in the dialog is still
    // foreign here (the dialog's flag changes, this one does not), so it too keeps its record; set_tuned_nozzle
    // writes them in the canonical form
    std::vector<Nozzle> pin_after;
    for (size_t r = 0; r < rows.size() && r < tuned_after.size(); ++r)
        if (tuned_after[r])
        {
            const Nozzle *kept = foreign[r] ? nullptr : record_of(rows[r]);
            pin_after.push_back(kept != nullptr ? *kept : rows[r]);
        }

    // Written after the dialog is gone: the write refreshes the pages and the sidebar the dialog was opened from
    tab->set_tuned_nozzle(pin_after);
}

} // namespace DSKY
