///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include "GUI_Utils.hpp" // DPIDialog
#include "luminary/config/nozzles/Nozzles.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <wx/string.h>

class wxPanel;
class wxButton;
class wxBoxSizer;
class wxRadioButton;
class wxStaticText;
class CheckBox;
class ComboBox;
class TextInput;
class SpinInputDouble;
class ScrollablePanel;

namespace DSKY
{

// A printer config's nozzles and the installed nozzle of each extruder as normalization resolves them, worked out on
// a copy of the config: the list in order, with an entry for any extruder's identity it lacks, and per extruder the
// index into the list of its installed entry, -1 for an extruder whose identity has no entry (a full list, or a
// diameter no record can hold).
struct PrinterNozzles
{
    std::vector<Luminary::Nozzle> list;
    std::vector<int> installed;
};
PrinterNozzles printer_nozzles(const Luminary::DynamicPrintConfig &config);

// The config's per-extruder "nozzle" identifiers as stored; empty when the config has none.
std::vector<std::string> printer_nozzle_values(const Luminary::DynamicPrintConfig &config);

// The extruder's flags as the engine reads nozzle_high_flow and nozzle_hardened: a short vector repeats its first
// value, a missing or empty one reads false.
bool printer_nozzle_high_flow(const Luminary::DynamicPrintConfig &config, size_t extruder);
bool printer_nozzle_hardened(const Luminary::DynamicPrintConfig &config, size_t extruder);

// The extruder's installed identity as the config stores it: nozzle_diameter, both flags and the "nozzle" identifier,
// each read as the engine reads it (a short vector repeats its first value), through installed_nozzle_identity.
Luminary::Nozzle printer_nozzle_identity(const Luminary::DynamicPrintConfig &config, size_t extruder);

// The extruder's installed nozzle: its entry in nozzles.list, or the extruder's facts with no identifier when it has
// no entry.
Luminary::Nozzle printer_installed_nozzle(const Luminary::DynamicPrintConfig &config, const PrinterNozzles &nozzles,
                                          size_t extruder);

// "0.40mm, High flow, Hardened, Bondtech": the diameter with two decimals, then each flag that is set and the
// identifier when it is not empty.
wxString nozzle_description(const Luminary::Nozzle &nozzle);

// Every identifier in use across the installed printer profiles of this instance: each printer preset's nozzle list
// (the default placeholder and hidden presets excluded), empty identifiers dropped, distinct ignoring ASCII case
// (the first spelling met, presets in collection order), sorted ignoring case. The nozzle editor's identifier list.
std::vector<std::string> nozzle_identifiers_in_use();

// The print profile's tuned nozzles (print_nozzles) as their descriptions joined by "; " ("0.40mm; 0.40mm, High
// flow"), or "Any nozzle" when the pin is empty or missing.
wxString tuned_nozzle_text(const Luminary::DynamicPrintConfig &config);

// The tooltip of the pin's value text: the descriptions one per line, or the definition's tooltip when the pin is
// empty or missing.
wxString tuned_nozzle_tooltip(const Luminary::DynamicPrintConfig &config);

// The extruders the plater's print uses (objects, supports and custom tool changes, as Print::validate collects them),
// or extruder 1 on an empty plate, so the line of the Nozzle page warns before the first object lands. {0} while the
// plater does not exist: the sidebar's Print panel builds its rows inside Plater's own construction, before
// GUI_App::plater_ is assigned and before the prints exist.
std::vector<unsigned int> plater_used_extruders();

// The notice's text for the extruders of `used` whose installed nozzle no tuned record accepts, from one config that
// carries the pin and the installed keys (the validated config for the notice, a scratch copy of the edited print and
// printer configs for the lines): "This print profile was tuned on:", then "  - 0.40mm, High flow" per record, then
// "Installed on extruder 1: 0.40mm" per extruder, in the order of `used`. Empty when nothing mismatches.
wxString tuned_nozzle_warning_text(const Luminary::DynamicPrintConfig &config, const std::vector<unsigned int> &used);

// The warning of the Tuned for nozzle lines (the Print Settings Nozzle page and the sidebar Print panel):
// tuned_nozzle_warning_text over a scratch config holding print_config's pin and the edited printer's installed keys,
// against plater_used_extruders(). Empty without a preset bundle.
wxString tuned_nozzle_line_warning_text(const Luminary::DynamicPrintConfig &print_config);

// The nozzle selector of one extruder: a read-only combo whose closed face shows the installed nozzle's diameter
// ("0.40mm"), whose gear (the left icon) opens the nozzle editor and whose list holds one entry per nozzle of the
// printer's list, the description of each, the installed one selected. A pick installs that nozzle on the extruder
// through the editor's commit (GUI_App::install_nozzle_identity), so the undo arrow takes it back; a refused pick
// snaps back. Neither the wheel nor the keyboard picks. Created with the normal font, the input colours, the list
// widened to its longest entry and the width of nozzle_selector_width; the caller adds it to a sizer, binds
// wxEVT_COMBOBOX to pick_nozzle_from_selector with its extruder, and keeps it themed with theme_nozzle_selector.
::ComboBox *create_nozzle_selector(wxWindow *parent, std::function<void()> open_editor);

// The width at which the selector shows "0.00mm" whole between its gear and its arrow, in its current font.
int nozzle_selector_width(const ::ComboBox &selector);

// Fills the selector from the printer config: the list's descriptions (refilled only when they differ from the
// items shown), the installed row selected (none when the extruder has no entry), the diameter as the face text,
// the description as the tooltip (the extruder's facts alone when it has no entry). Fires no event.
void show_nozzle_selector(::ComboBox &selector, const Luminary::DynamicPrintConfig &config, size_t extruder);

// The selector's pick handler: installs the selected row on the extruder through install_nozzle_identity when it
// differs from the installed one, then shows the selector again from the edited config, so a refused pick (a system
// preset) and a pick of the installed row leave it as it was.
void pick_nozzle_from_selector(::ComboBox &selector, size_t extruder);

// The selector after a theme change: the input colours and the gear recoloured.
void theme_nozzle_selector(::ComboBox &selector);

// Editor for a printer's nozzles, opened for one extruder: one row per entry with a radio button (on in the row of
// the nozzle installed on that extruder), the diameter, the high-flow and hardened flags and an optional identifier,
// in the user's order with up and down buttons. The list is never empty, so a single row has no Remove button. The
// radio buttons are exclusive by hand: at most one is on. Every extruder installed on a row follows that row's edits
// and moves; one on a removed row takes the first remaining row with the same diameter and flags, else the first
// row. OK refuses a diameter that is not a number within the limits and two rows with the same diameter, flags and
// identifier, and keeps the dialog open.
class NozzlesDialog : public DPIDialog
{
public:
    // installed: per extruder, the index into nozzles of its installed entry, or -1 for none (an extruder at -1 stays
    // on no row until the user picks one for it). extruder: the one the dialog is about, below installed.size(); the
    // caller refuses any other
    NozzlesDialog(wxWindow *parent, const std::vector<Luminary::Nozzle> &nozzles, const std::vector<int> &installed,
                  size_t extruder);
    ~NozzlesDialog() override;

    // The edited list in the user's order (valid only after wxID_OK).
    const std::vector<Luminary::Nozzle> &get_nozzles() const { return m_output; }
    // Per extruder, the index into get_nozzles() of the row it is installed on after the edit, or -1 when it is on
    // none (valid only after wxID_OK).
    const std::vector<int> &installed_after() const { return m_installed_after; }

    // The editor while one exists, else nullptr; it is modal, so at most one is open
    static NozzlesDialog *open_dialog();
    // Sets row `row`'s identifier text and runs OK as a click does (the test hook). Nothing for a row past the rows
    void set_identifier_and_ok(size_t row, const wxString &text);

protected:
    void on_dpi_changed(const wxRect &suggested_rect) override;

private:
    struct Row
    {
        // The diameter as it came in, kept bit for bit while the field shows the text it was built with
        double diameter{0.4};
        wxString diameter_text;
        wxPanel *panel{nullptr};
        // Per extruder, whether this row is its installed nozzle. The OK handler reads this, never the radio button
        std::vector<bool> installed_on;
        // On where this row is the installed nozzle of the dialog's extruder, mirroring installed_on for it
        wxRadioButton *installed{nullptr};
        ::SpinInputDouble *diameter_spin{nullptr};
        wxStaticText *unit{nullptr};
        ::CheckBox *high_flow{nullptr};
        ::CheckBox *hardened{nullptr};
        ::ComboBox *identifier{nullptr};
        wxButton *up{nullptr};
        wxButton *down{nullptr};
        wxButton *remove{nullptr};
    };

    void add_row(const Luminary::Nozzle &nozzle);
    void add_new_row();
    void remove_row(const Row *row);
    void move_row(const Row *row, int direction);
    void relayout_rows();
    // A radio button turned on: its row becomes the dialog's extruder's installed nozzle, every other row's radio
    // button goes off
    void on_installed_picked(const Row *row);
    // The Remove button of a row installed on any extruder names those extruders and says what removing it does
    void update_remove_tooltips();
    // The row's facts as the controls show them now
    double row_diameter(const Row &row) const;
    // The row's own diameter while its field shows the text it was built with, else the field's text read with
    // either decimal mark, whether or not the field has taken it yet. False when that text is not a diameter.
    bool field_diameter(const Row &row, double &diameter) const;
    bool row_high_flow(const Row &row) const;
    // The rows as nozzles, or false after telling the user what to correct
    bool collect(std::vector<Luminary::Nozzle> &out);

    ScrollablePanel *m_rows_panel{nullptr};
    wxBoxSizer *m_rows_sizer{nullptr};
    wxButton *m_add_btn{nullptr};
    std::vector<std::unique_ptr<Row>> m_rows;
    // The printer's extruder count, the size of every row's installed_on
    size_t m_extruder_count{0};
    // The extruder the dialog is about, the one the radio buttons show; below m_extruder_count
    size_t m_extruder{0};
    // The identifier field's list: this printer's spellings, then the other printers' it lacks, sorted ignoring case
    std::vector<std::string> m_identifiers;
    std::vector<Luminary::Nozzle> m_output;
    std::vector<int> m_installed_after;
};

// The print profile's tuned nozzles: one line per nozzle as the selector's list shows it, each with a Tuned checkbox.
// A nozzle that is not on the printer is drawn in the secondary text colour with a tooltip saying so and an "Add to
// printer" button, which adds it to the printer's list at once through GUI_App::commit_nozzles, installed on no
// extruder, so the undo arrow takes it back; the row is then a normal row. On the default or a system printer, which
// cannot keep a nozzle list, the button is disabled. Nothing else here edits, adds, removes, orders or installs a
// nozzle: the per-extruder editor does that. OK refuses more than kMaxNozzles ticked rows and keeps the dialog open.
class TunedNozzlesDialog : public DPIDialog
{
public:
    // tuned: per entry of nozzles, whether its checkbox starts ticked; foreign: per entry, whether it is a pin record
    // the printer's list lacks. Entries past the end of either read false
    TunedNozzlesDialog(wxWindow *parent, const std::vector<Luminary::Nozzle> &nozzles, const std::vector<bool> &tuned,
                       const std::vector<bool> &foreign);
    ~TunedNozzlesDialog() override;

    // Per entry of the nozzles given, whether its checkbox is ticked (valid only after wxID_OK)
    const std::vector<bool> &tuned_after() const { return m_tuned_after; }

    // The dialog while one exists, else nullptr; it is modal, so at most one is open
    static TunedNozzlesDialog *open_dialog();
    // Runs the row's Add to printer as a click on its button does. Nothing for a row past the rows, a row that is not
    // greyed, or a disabled button
    void click_add_to_printer(size_t row);

protected:
    void on_dpi_changed(const wxRect &suggested_rect) override;

private:
    struct Row
    {
        Luminary::Nozzle nozzle;
        // A pin record the printer's list lacks, until its Add to printer puts it on the list
        bool foreign{false};
        ::CheckBox *checkbox{nullptr};
        wxStaticText *description{nullptr};
        // Only on a foreign row; hidden once the row is on the printer
        wxButton *add{nullptr};
    };

    // Adds the row's nozzle to the printer's list as it is now, every extruder keeping its installed nozzle, then
    // shows the row as a normal row. A list that already holds the identity takes no write; a full list takes none
    // either and the user is told, the row staying greyed
    void add_to_printer(size_t row);
    // The row drawn as one of the printer's: the table text colour, no tooltip, no button
    void show_as_printer_row(Row &row);

    ScrollablePanel *m_rows_panel{nullptr};
    // One per entry of the nozzles given, in their order
    std::vector<Row> m_rows;
    std::vector<bool> m_tuned_after;
};

// Opens the Tuned for nozzle dialog over the main frame, as the editor opens for an extruder (parent is not used): the
// selected printer's edited list, a row ticked where the edited print profile's pin (print_nozzles) holds its
// identity, then a ticked foreign row for each pin record the list lacks, in the pin's order. On OK the ticked rows
// are written as the pin through the Print tab's set_tuned_nozzle, a printer row keeping the pin's record when the pin
// holds its identity (its exact diameter) and a foreign row keeping its record, also after its Add to printer. The
// printer profile is written only by a row's Add to printer, at its click, whether the dialog then closes with OK or
// Cancel. Nothing ticked writes an empty pin, any nozzle.
void choose_tuned_nozzle(wxWindow *parent);

} // namespace DSKY
