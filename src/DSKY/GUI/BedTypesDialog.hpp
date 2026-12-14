///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include "GUI_Utils.hpp" // DPIDialog
#include "luminary/config/bed_types/BedTypes.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

class wxPanel;
class wxButton;
class wxRadioButton;
class wxBoxSizer;
class wxStaticText;
class ComboBox;
class TextInput;
class ScrollablePanel;

namespace DSKY
{

// A printer config's bed types in list order, as the dropdowns list them: never empty, the first the default.
std::vector<Luminary::BedType> printer_bed_types(const Luminary::DynamicPrintConfig &config);

// The installed bed type's name: the entry the config's bed_type names, else the first entry, as the engine
// resolves it.
std::string printer_bed_type_name(const Luminary::DynamicPrintConfig &config);

// The installed bed type: the entry the config's bed_type names, else the first entry.
Luminary::BedType printer_installed_bed_type(const Luminary::DynamicPrintConfig &config);

// A Z offset with up to three decimals, as a build plate record writes it, in the number format of the language shown
wxString z_offset_text(double z_offset);

// "Textured sheet" or "Textured sheet, -0.05 mm": the name, and the Z offset with up to three decimals when it is
// not zero at three decimals.
wxString bed_type_description(const Luminary::BedType &type);

// Every build plate name in use across the installed printer profiles of this instance: each printer preset's build
// plate list (the default placeholder and hidden presets excluded), distinct ignoring ASCII case (the first spelling
// met, presets in collection order), sorted ignoring case. The build plates editor's name list.
std::vector<std::string> bed_type_names_in_use();

// The build plate selector: a read-only combo whose face shows the installed plate's name, whose gear (the left
// icon) opens the build plates editor and whose list holds one entry per plate of the printer's list, the
// description of each, the installed one selected. A pick installs that plate through the editor's commit
// (GUI_App::install_bed_type), so the undo arrow takes it back; a refused pick snaps back. Neither the wheel nor
// the keyboard picks. Created as the nozzle selector is (create_nozzle_selector) but with no width of its own: the
// caller sizes it (the sidebar row stretches it, the page gives it 15 em), binds wxEVT_COMBOBOX to
// pick_bed_type_from_selector and keeps it themed with theme_nozzle_selector, which fits any such selector.
::ComboBox *create_bed_type_selector(wxWindow *parent, std::function<void()> open_editor);

// Fills the selector from the printer config: the descriptions of the list (refilled only when they differ from
// the items shown), the installed plate selected, its name as the face text, its description as the tooltip. Fires
// no event.
void show_bed_type_selector(::ComboBox &selector, const Luminary::DynamicPrintConfig &config);

// The selector's pick handler: installs the selected row's plate through install_bed_type when it is not the
// installed one, then shows the selector again from the edited config, so a refused pick (a system preset) and a
// pick of the installed plate leave it as it was.
void pick_bed_type_from_selector(::ComboBox &selector);

// Editor for a printer's bed types: one row per entry with a radio button (on in the row of the installed plate),
// its name and Z offset, in the user's order with up and down buttons. The first entry is the default; the list
// is never empty, so a single row has no Remove button. OK refuses an empty or repeated name and an offset that is
// not a number, and keeps the dialog open.
class BedTypesDialog : public DPIDialog
{
public:
    BedTypesDialog(wxWindow *parent, const std::vector<Luminary::BedType> &types, const std::string &installed_name);
    ~BedTypesDialog() override;

    // The edited list in the user's order (valid only after wxID_OK).
    const std::vector<Luminary::BedType> &get_types() const { return m_output; }
    // The name of the row whose radio button is on after the edit, the first row's when none is (valid only after
    // wxID_OK).
    const std::string &installed_name_after() const { return m_installed_name_after; }

    // The editor while one exists, else nullptr; it is modal, so at most one is open
    static BedTypesDialog *open_dialog();
    // Sets row `row`'s name text and runs OK as a click does (the test hook). Nothing for a row past the rows
    void set_name_and_ok(size_t row, const wxString &text);

protected:
    void on_dpi_changed(const wxRect &suggested_rect) override;

private:
    struct Row
    {
        // The name the entry had when the dialog opened; empty for an added row
        std::string previous_name;
        wxPanel *panel{nullptr};
        // The installed plate's radio button; one row's is on, exclusivity by hand
        wxRadioButton *installed{nullptr};
        ::ComboBox *name{nullptr};
        ::TextInput *z_offset{nullptr};
        wxStaticText *unit{nullptr};
        wxButton *up{nullptr};
        wxButton *down{nullptr};
        wxButton *remove{nullptr};
    };

    void add_row(const Luminary::BedType &type, const std::string &previous_name);
    void add_new_row();
    void remove_row(const Row *row);
    void move_row(const Row *row, int direction);
    void relayout_rows();
    // The clicked row's radio button on and every other row's off, the Remove tooltips refreshed
    void on_installed_picked(const Row *row);
    void update_remove_tooltips();
    // The rows as bed types, or false after telling the user what to correct
    bool collect(std::vector<Luminary::BedType> &out);

    ScrollablePanel *m_rows_panel{nullptr};
    wxBoxSizer *m_rows_sizer{nullptr};
    wxButton *m_add_btn{nullptr};
    std::vector<std::unique_ptr<Row>> m_rows;
    std::string m_installed_name;
    // The name field's list: this printer's spellings, then the other printers' it lacks, sorted ignoring case
    std::vector<std::string> m_names;
    std::vector<Luminary::BedType> m_output;
    std::string m_installed_name_after;
};

} // namespace DSKY
