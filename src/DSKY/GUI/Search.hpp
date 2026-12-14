///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2020 - 2023 Oleksandra Iushchenko @YuSanka, Lukáš Matěna @lukasmatena, Vojtěch Bubník @bubnikv
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <vector>
#include <map>
#include <optional>

#include <boost/nowide/convert.hpp>

#include <wx/panel.h>
#include <wx/sizer.h>
#include <wx/listctrl.h>

#include <wx/combo.h>

#include <wx/checkbox.h>
#include <wx/dialog.h>

#include "GUI_Utils.hpp"
#include "wxExtensions.hpp"
#include "OptionsGroup.hpp"
#include "luminary/presets/preset/Preset.hpp"

#include "Widgets/CheckBox.hpp"

class CheckBox;
class TextInput;
class ScrollBar;

namespace Luminary
{

wxDECLARE_EVENT(wxCUSTOMEVT_JUMP_TO_OPTION, wxCommandEvent);

namespace Search
{

class SearchDialog;
class SearchResultsPanel;

struct InputInfo
{
    DynamicPrintConfig *config{nullptr};
    Preset::Type type{Preset::TYPE_INVALID};
};

struct GroupAndCategory
{
    wxString group;
    wxString category;
};

struct Option
{
    //    bool operator<(const Option& other) const { return other.label > this->label; }
    bool operator<(const Option &other) const { return other.key > this->key; }

    // Fuzzy matching works at a character level. Thus matching with wide characters is a safer bet than with short characters,
    // though for some languages (Chinese?) it may not work correctly.
    std::wstring key;
    Preset::Type type{Preset::TYPE_INVALID};
    std::wstring label;
    std::wstring label_local;
    std::wstring group;
    std::wstring group_local;
    std::wstring category;
    std::wstring category_local;

    std::string opt_key() const;
};

struct FoundOption
{
    // UTF8 encoding, to be consumed by ImGUI by reference.
    std::string label;
    std::string marked_label;
    std::string tooltip;
    size_t option_idx{0};
    int outScore{0};

    // Returning pointers to contents of std::string members, to be used by ImGUI for rendering.
    void get_marked_label_and_tooltip(const char **label, const char **tooltip) const;
};

struct OptionViewParameters
{
    bool category{false};
    bool english{false};

    int hovered_id{0};
};

class OptionsSearcher
{
    std::string search_line;
    std::map<std::string, GroupAndCategory> groups_and_categories;
    PrinterTechnology printer_technology{ptAny};
    ConfigOptionMode mode{comUndef};
    TextInput *search_input{nullptr};
    SearchDialog *search_dialog{nullptr};

    std::vector<Option> options{};
    std::vector<Option> preferences_options{};
    std::vector<FoundOption> found{};

    void append_options(DynamicPrintConfig *config, Preset::Type type);

    void sort_options()
    {
        std::sort(options.begin(), options.end(),
                  [](const Option &o1, const Option &o2) { return o1.label < o2.label; });
    }
    void sort_found()
    {
        std::sort(found.begin(), found.end(), [](const FoundOption &f1, const FoundOption &f2)
                  { return f1.outScore > f2.outScore || (f1.outScore == f2.outScore && f1.label < f2.label); });
    };

    size_t options_size() const { return options.size(); }
    size_t found_size() const { return found.size(); }

public:
    OptionViewParameters view_params;
    wxString default_string;

    OptionsSearcher();
    ~OptionsSearcher();

    void append_preferences_option(const DSKY::Line &opt_line);
    void append_preferences_options(const std::vector<DSKY::Line> &opt_lines);
    void check_and_update(PrinterTechnology pt_in, ConfigOptionMode mode_in, std::vector<InputInfo> input_values);
    bool search();
    bool search(const std::string &search, bool force = false);

    void add_key(const std::string &opt_key, Preset::Type type, const wxString &group, const wxString &category);

    size_t size() const { return found_size(); }

    const FoundOption &operator[](const size_t pos) const noexcept { return found[pos]; }
    const Option &get_option(size_t pos_in_filter) const;
    // Lookups by key, called with the options sorted by key.
    // nullptr when no entry has the key.
    const Option *get_option(const std::string &opt_key, Preset::Type type) const;
    // The entry, else an option built from the key's group and category; nullopt when the key has neither.
    std::optional<Option> get_option(const std::string &opt_key, const wxString &label, Preset::Type type) const;

    const std::vector<FoundOption> &found_options() { return found; }
    const GroupAndCategory &get_group_and_category(const std::string &opt_key)
    {
        return groups_and_categories[opt_key];
    }
    std::string &search_string() { return search_line; }

    void sort_options_by_key()
    {
        std::sort(options.begin(), options.end(), [](const Option &o1, const Option &o2) { return o1.key < o2.key; });
    }
    void sort_options_by_label() { sort_options(); }

    void update_dialog_position();
    void edit_search_input();
    void process_key_down_from_input(wxKeyEvent &e);
    void check_and_hide_dialog();
    void set_focus_to_parent();
    void show_dialog(bool show = true);
    void dlg_sys_color_changed();
    void dlg_msw_rescale();

    void set_search_input(TextInput *input_ctrl);

    SearchDialog *get_dialog() const { return search_dialog; }
};

//------------------------------------------
//          SearchDialog
//------------------------------------------
class SearchDialog : public DSKY::DPIDialog
{
    wxString search_str;

    // Filter input within the dialog itself
    TextInput *m_filter_input{nullptr};

    // Owner-drawn results panel with a custom ScrollBar
    SearchResultsPanel *m_results_panel{nullptr};
    ScrollBar *m_scrollbar{nullptr};
    ScalableBitmap m_icons[6];

    CheckBox *check_category{nullptr};
    CheckBox *check_english{nullptr};

    OptionsSearcher *searcher{nullptr};

    void OnKeyDown(wxKeyEvent &event);
    void OnCheck(wxCommandEvent &event);
    void OnResultClicked(wxCommandEvent &event);

    void update_list();

public:
    SearchDialog(OptionsSearcher *searcher, wxWindow *parent);
    ~SearchDialog();

    void Popup(wxPoint position = wxDefaultPosition);
    void ProcessSelection(int row_index);

    void msw_rescale();
    void on_sys_color_changed() override;

    void input_text(wxString input);
    void KeyDown(wxKeyEvent &event) { OnKeyDown(event); }

protected:
    void on_dpi_changed(const wxRect &suggested_rect) override { msw_rescale(); }
};

} // namespace Search
} // namespace Luminary
