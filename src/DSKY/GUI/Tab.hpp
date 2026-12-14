///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2017 - 2023 Oleksandra Iushchenko @YuSanka, Tomáš Mészáros @tamasmeszaros, Vojtěch Bubník @bubnikv, Lukáš Matěna @lukasmatena, Enrico Turri @enricoturri1966, Vojtěch Král @vojtechkral
///|/ Copyright (c) 2019 John Drake @foxox
///|/ Copyright (c) 2018 Martin Loidl @LoidlM
///|/
///|/ Copyright (c) Prusa Research 2016 - 2018 Vojtěch Bubník @bubnikv, Lukáš Matěna @lukasmatena
///|/ Copyright (c) 2015 - 2017 Joseph Lenox @lordofhyphens
///|/ Copyright (c) Slic3r 2012 - 2016 Alessandro Ranellucci @alranel
///|/ Copyright (c) 2016 Chow Loong Jin @hyperair
///|/ Copyright (c) 2012 QuantumConcepts
///|/ Copyright (c) 2012 Henrik Brix Andersen @henrikbrixandersen
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

//	 The "Expert" tab at the right of the main tabbed window.
//
//	 This file implements following packages:
//	   DSKY::Tab;
//	       DSKY::Tab::Print;
//	       DSKY::Tab::Filament;
//	       DSKY::Tab::Printer;
//	   DSKY::Tab::Page
//	       - Option page: For example, the DSKY::Tab::Print has option pages "Layers and perimeters", "Infill", "Skirt and brim" ...
//	   DSKY::SavePresetWindow
//	       - Dialog to select a new preset name to store the configuration.
//	   DSKY::Tab::Preset;
//	       - Single preset item: name, file is default or external.

#include <wx/panel.h>
#include <wx/notebook.h>
#include <wx/listbook.h>
#include <wx/scrolwin.h>
#include <wx/sizer.h>
#include <wx/bmpcbox.h>
#include <wx/bmpbuttn.h>
#include <wx/treectrl.h>
#include <wx/imaglist.h>
#include <wx/weakref.h>
#include "Widgets/LabeledBorderPanel.hpp"
#include "Widgets/ScrollablePanel.hpp"

#include <map>

class wxListCtrl;
#include <vector>
#include <memory>

#include "BedShapeDialog.hpp"
#include "ButtonsDescription.hpp"
#include "Event.hpp"
#include "wxExtensions.hpp"
#include "ConfigManipulation.hpp"
#include "OptionsGroup.hpp"
#include "luminary/config/nozzles/Nozzles.hpp"
#include "luminary/presets/preset/Preset.hpp"

class CheckBox;
class ComboBox;
class SpinInputDouble;

#include <string_view>

namespace Luminary
{
struct SettingRow;
struct SettingPage;
} // namespace Luminary

namespace DSKY
{
using namespace Luminary;

class TabPresetComboBox;
class OG_CustomCtrl;

// G-code substitutions

// Substitution Manager - helper for manipuation of the substitutions
class SubstitutionManager
{
    DynamicPrintConfig *m_config{nullptr};
    wxWindow *m_parent{nullptr};
    wxFlexGridSizer *m_grid_sizer{nullptr};

    int m_em{10};
    std::function<void()> m_cb_edited_substitution{nullptr};
    std::function<void()> m_cb_hide_delete_all_btn{nullptr};

    std::vector<std::string> m_substitutions;
    std::vector<wxWindow *> m_chb_match_single_lines;

    void validate_length();
    bool is_compatible_with_ui();
    bool is_valid_id(int substitution_id, const wxString &message);

public:
    SubstitutionManager() = default;
    ~SubstitutionManager() = default;

    void init(DynamicPrintConfig *config, wxWindow *parent, wxFlexGridSizer *grid_sizer);
    void create_legend();
    void delete_substitution(int substitution_id);
    void add_substitution(int substitution_id = -1, const std::string &plain_pattern = std::string(),
                          const std::string &format = std::string(), const std::string &params = std::string(),
                          const std::string &notes = std::string());
    void update_from_config();
    void delete_all();
    void edit_substitution(int substitution_id,
                           int opt_pos, // option position insubstitution [0, 2]
                           const std::string &value);
    void set_cb_edited_substitution(std::function<void()> cb_edited_substitution)
    {
        m_cb_edited_substitution = cb_edited_substitution;
    }
    void call_ui_update()
    {
        if (m_cb_edited_substitution)
            m_cb_edited_substitution();
    }
    void set_cb_hide_delete_all_btn(std::function<void()> cb_hide_delete_all_btn)
    {
        m_cb_hide_delete_all_btn = cb_hide_delete_all_btn;
    }
    void hide_delete_all_btn()
    {
        if (m_cb_hide_delete_all_btn)
            m_cb_hide_delete_all_btn();
    }
    bool is_empty_substitutions();
};

// Single Tab page containing a{ vsizer } of{ optgroups }
// package DSKY::Tab::Page;
using ConfigOptionsGroupShp = std::shared_ptr<ConfigOptionsGroup>;
class Page // : public wxScrolledWindow
{
    wxWindow *m_parent;
    wxString m_title;
    size_t m_iconID;
    wxBoxSizer *m_vsizer;
    bool m_show = true;

public:
    Page(wxWindow *parent, const wxString &title, int iconID);
    ~Page() {}

    bool m_is_modified_values{false};
    bool m_is_nonsys_values{true};

public:
    std::vector<ConfigOptionsGroupShp> m_optgroups;
    DynamicPrintConfig *m_config;

    wxBoxSizer *vsizer() const { return m_vsizer; }
    wxWindow *parent() const { return m_parent; }
    const wxString &title() const { return m_title; }
    size_t iconID() const { return m_iconID; }
    void set_config(DynamicPrintConfig *config_in) { m_config = config_in; }
    void reload_config();
    void update_visibility(ConfigOptionMode mode, bool update_contolls_visibility);
    void activate(ConfigOptionMode mode, std::function<void()> throw_if_canceled);
    void clear();
    void msw_rescale();
    void sys_color_changed();
    void refresh();
    Field *get_field(const t_config_option_key &opt_key, int opt_index = -1) const;
    Line *get_line(const t_config_option_key &opt_key);
    bool set_value(const t_config_option_key &opt_key, const boost::any &value);
    ConfigOptionsGroupShp new_optgroup(const wxString &title, int noncommon_label_width = -1);
    const ConfigOptionsGroupShp get_optgroup(const wxString &title) const;

    bool set_item_colour(const wxColour *clr)
    {
        if (m_item_color != clr)
        {
            m_item_color = clr;
            return true;
        }
        return false;
    }

    const wxColour get_item_colour() { return *m_item_color; }
    bool get_show() const { return m_show; }

protected:
    // Color of TreeCtrlItem. The wxColour will be updated only if the new wxColour pointer differs from the currently rendered one.
    const wxColour *m_item_color;
};

using PageShp = std::shared_ptr<Page>;
class Tab : public wxPanel
{
    wxBookCtrlBase *m_parent;
#ifdef __WXOSX__
    wxPanel *m_tmp_panel;
    int m_size_move = -1;
#endif // __WXOSX__
protected:
    Preset::Type m_type;
    std::string m_name;
    const wxString m_title;
    TabPresetComboBox *m_presets_choice;
    ScalableButton *m_btn_compare_preset;
    ScalableButton *m_btn_save_preset;
    ScalableButton *m_btn_rename_preset;
    ScalableButton *m_btn_delete_preset;
    ScalableButton *m_btn_edit_ph_printer{nullptr};
    ScalableButton *m_btn_hide_incompatible_presets;
    wxBoxSizer *m_top_hsizer;
    wxBoxSizer *m_hsizer;
    wxBoxSizer *m_h_buttons_sizer;
    wxBoxSizer *m_left_sizer;
    wxTreeCtrl *m_treectrl;
    LabeledBorderPanel *m_tree_panel{nullptr};

    ScrollablePanel *m_page_view{nullptr};
    wxBoxSizer *m_page_sizer{nullptr};

    struct PresetDependencies
    {
        Preset::Type type = Preset::TYPE_INVALID;
        wxWindow *checkbox = nullptr;
        ScalableButton *btn = nullptr;
        std::string key_list; // "compatible_printers"
        std::string key_condition;
        wxString dialog_title;
        wxString dialog_label;
    };
    PresetDependencies m_compatible_printers;
    PresetDependencies m_compatible_prints;

    /* Indicates, that default preset or preset inherited from default is selected
     * This value is used for a options color updating 
     * (use green color only for options, which values are equal to system values)
     */
    bool m_is_default_preset{false};

    ScalableButton *m_undo_btn;
    ScalableButton *m_undo_to_sys_btn;
    ScalableButton *m_question_btn;

    // Bitmaps to be shown on the "Revert to system" aka "Lock to system" button next to each input field.
    ScalableBitmap m_bmp_value_lock;
    ScalableBitmap m_bmp_value_unlock;
    ScalableBitmap m_bmp_white_bullet;
    // The following bitmap points to either m_bmp_value_unlock or m_bmp_white_bullet, depending on whether the current preset has a parent preset.
    ScalableBitmap *m_bmp_non_system;
    // Bitmaps to be shown on the "Undo user changes" button next to each input field.
    ScalableBitmap m_bmp_value_revert;
    // Bitmaps to be shown on the "Undo user changes" button next to each input field.
    ScalableBitmap m_bmp_edit_value;

    std::vector<ScalableButton *> m_scaled_buttons = {};
    std::vector<ScalableBitmap *> m_scaled_bitmaps = {};
    std::vector<ScalableBitmap> m_scaled_icons_list = {};

    // Colors for ui "decoration"
    wxColour m_sys_label_clr;
    wxColour m_modified_label_clr;
    wxColour m_default_text_clr;

    // Tooltip text for reset buttons (for whole options group)
    wxString m_ttg_value_lock;
    wxString m_ttg_value_unlock;
    wxString m_ttg_white_bullet_ns;
    // The following text points to either m_ttg_value_unlock or m_ttg_white_bullet_ns, depending on whether the current preset has a parent preset.
    wxString *m_ttg_non_system;
    // Tooltip text to be shown on the "Undo user changes" button next to each input field.
    wxString m_ttg_white_bullet;
    wxString m_ttg_value_revert;

    // Tooltip text for reset buttons (for each option in group)
    wxString m_tt_value_lock;
    wxString m_tt_value_unlock;
    // The following text points to either m_tt_value_unlock or m_ttg_white_bullet_ns, depending on whether the current preset has a parent preset.
    wxString *m_tt_non_system;
    // Tooltip text to be shown on the "Undo user changes" button next to each input field.
    wxString m_tt_white_bullet;
    wxString m_tt_value_revert;
    // The Nozzle lines' undo arrow, which takes back the nozzle editor's last OK
    wxString m_tt_nozzle_undo;
    // The build plate line's undo arrow, which takes back the build plates editor's last change
    wxString m_tt_bed_type_undo;

    int m_icon_count;
    std::map<std::string, size_t> m_icon_index;      // Map from an icon file name to its index
    std::map<wxString, std::string> m_category_icon; // Map from a category name to an icon file name
    std::vector<PageShp> m_pages;
    Page *m_active_page{nullptr};
    bool m_disable_tree_sel_changed_event{false};
    bool m_show_incompatible_presets;

    std::vector<Preset::Type> m_dependent_tabs;
    enum OptStatus
    {
        osSystemValue = 1,
        osInitValue = 2
    };
    std::map<std::string, int> m_options_list;
    int m_opt_status_value = 0;

    std::vector<GUI_Descriptions::ButtonEntry> m_icon_descriptions = {};

    bool m_is_modified_values{false};
    bool m_is_nonsys_values{true};
    bool m_postpone_update_ui{false};

    // Track which option key triggered update() for selective validation
    std::string m_last_changed_opt_key;

    void set_type();

    int m_em_unit;
    // To avoid actions with no-completed Tab
    bool m_completed{false};
    // Flag set when Tab is being destroyed - used to guard CallAfter lambdas
    bool m_destroying{false};
    ConfigOptionMode m_mode = comExpert; // to correct first Tab update_visibility() set mode to Expert

    HighlighterForWx m_highlighter;

    // The options waiting to be moved into the preset selected next: one entry per transfer, its values and
    // the comparison keys that name them, applied in the order they were cached
    std::vector<std::pair<DynamicPrintConfig, std::vector<std::string>>> m_cache;

    bool m_page_switch_running = false;
    bool m_page_switch_planned = false;

public:
    PresetBundle *m_preset_bundle;
    bool m_show_btn_incompatible_presets = false;
    PresetCollection *m_presets;
    DynamicPrintConfig *m_config;
    ogStaticText *m_parent_preset_description_line = nullptr;
    ScalableButton *m_detach_preset_btn = nullptr;

    // Counter for the updating (because of an update() function can have a recursive behavior):
    // 1. increase value from the very beginning of an update() function
    // 2. decrease value at the end of an update() function
    // 3. propagate changed configuration to the Plater when (m_update_cnt == 0) only
    int m_update_cnt = 0;

public:
    Tab(wxBookCtrlBase *parent, const wxString &title, Preset::Type type);
    ~Tab() { m_destroying = true; }

    wxWindow *parent() const { return m_parent; }
    wxString title() const { return m_title; }
    std::string name() const { return m_presets->name(); }
    Preset::Type type() const { return m_type; }
    // Registry dump (PREFLIGHT_DUMP_SIDEBAR): one line per option line of every page, in build
    // order, with the widget class, shown and enabled state, edited value, the composite line's
    // label, the documentation anchor, the full-width flag and the composite line's tooltip;
    // lines without an option (descriptions, buttons, panels) are recorded as widget lines;
    // pages the user never opened are activated for it and cleared again.
    void dump_registry(const std::string &path);
    // The tab is already constructed.
    bool completed() const { return m_completed; }
    virtual bool supports_printer_technology(const PrinterTechnology tech) const = 0;

    void create_preset_tab();
    void add_scaled_button(wxWindow *parent, ScalableButton **btn, const std::string &icon_name,
                           const wxString &label = wxEmptyString, long style = wxBU_EXACTFIT | wxNO_BORDER);
    void add_scaled_bitmap(wxWindow *parent, ScalableBitmap &btn, const std::string &icon_name);
    void update_ui_items_related_on_parent_preset(const Preset *selected_preset_parent);
    virtual void load_current_preset();
    void rebuild_page_tree();
    void update_btns_enabling();
    void update_preset_choice();
    // Select a new preset, possibly delete the current one.
    // return false, if action was canceled
    // use_stored_answer false: the question about this tab's own unsaved changes is always shown
    bool select_preset(std::string preset_name = "", bool delete_current = false,
                       const std::string &last_selected_ph_printer_name = "", bool use_stored_answer = true);
    bool may_discard_current_dirty_preset(PresetCollection *presets = nullptr, const std::string &new_printer_name = "",
                                          bool use_stored_answer = true);

    virtual void clear_pages();
    virtual void update_description_lines();
    virtual void activate_selected_page(std::function<void()> throw_if_canceled);

    void OnTreeSelChange(wxTreeEvent &event);
    void OnKeyDown(wxKeyEvent &event);

    void compare_preset();
    void transfer_options(const std::string &name_from, const std::string &name_to, std::vector<std::string> options);
    void save_preset(std::string name = std::string(), bool detach = false);
    // Whether the Rename control acts on the selected preset: a preset the user can rename and, for a printer,
    // no physical printer selected. rename_preset() refuses by it
    bool can_rename_preset() const;
    void rename_preset();
    // Renames the selected preset and its file, without asking. False when the name is refused or the file
    // cannot be moved; nothing is changed then.
    bool rename_selected_preset(const std::string &new_name);
    void delete_preset();
    void toggle_show_hide_incompatible();
    void update_compatibility_ui();
    void update_ui_from_settings();
    void update_label_colours();
    void decorate();
    void update_changed_ui();
    void get_sys_and_mod_flags(const std::string &opt_key, bool &sys_page, bool &modified_page);
    void update_changed_tree_ui();
    void update_undo_buttons();

    void on_roll_back_value(const bool to_sys = false);

    PageShp add_options_page(const wxString &title, const std::string &icon, bool is_extruder_pages = false);
    static wxString translate_category(const wxString &title, Preset::Type preset_type);

    // The spec renderer: the pages of this tab's preset from the page table, each page's rows in
    // their order, a group per run of group titles, a single option line per row and one
    // composite line per run of rows sharing a line label (its tooltip from the line table).
    // Custom rows go to build_spec_custom_row; the hooks host what is not a row: the text a
    // group opens with, the widget lines that follow a row, a group's own change handler.
    void build_pages_from_spec();
    // One page's rows onto `page`: the rows of this preset whose page is `title`, in their order.
    // `extruder_idx` is the index the vector keys of a per-extruder page take (0 on the machine
    // limits, whose second column the tab appends itself).
    void build_spec_page(PageShp &page, std::string_view title, size_t extruder_idx = 0);
    // A page the tab builds itself, at the moment its state asks for it (the machine limits, the
    // extruder pages, the single extruder MM page); the all-pages loop skips it.
    virtual bool spec_page_dynamic(const SettingPage &page) { return false; }
    // After a page's rows, with or without rows (a page that holds a description alone).
    virtual void on_spec_page_built(PageShp &page, const SettingPage &page_def) {}
    // A row the tab leaves out in its current state (the limits of another firmware family).
    virtual bool spec_row_shown(const SettingRow &row) { return true; }
    // The group's title: the spec's, unless the tab names the group after its state.
    virtual const char *spec_group_title(const SettingRow &first_row);
    // The shared custom builders: notes, post-processing scripts, custom parameters, the custom
    // G-code editors, the compatibility lists. A tab's override handles its own ids and falls
    // back to this one.
    virtual void build_spec_custom_row(ConfigOptionsGroupShp &optgroup, const SettingRow &row);
    // The nullable row (a value the preset may leave unset) of the tabs that have one.
    virtual void build_spec_nullable_row(ConfigOptionsGroupShp &optgroup, const SettingRow &row) {}
    // The group's label column width: 0 for the text areas, -1 (the default) otherwise.
    virtual int spec_group_label_width(const SettingRow &first_row);
    // A tweak of the option before its line is appended (a wider field, an editor's height).
    virtual void on_spec_option(Option &option, const SettingRow &row) {}
    // A tweak of a line before it is appended (a widget beside the field, a second column).
    virtual void on_spec_line(Line &line, ConfigOptionsGroupShp &optgroup, const SettingRow &row, size_t extruder_idx)
    {
    }
    virtual void on_spec_group_opened(ConfigOptionsGroupShp &optgroup, const SettingRow &first_row) {}
    virtual void after_spec_row(ConfigOptionsGroupShp &optgroup, const SettingRow &row) {}
    // After the group's last row; the base adds the preset description under the dependencies.
    virtual void on_spec_group_closed(ConfigOptionsGroupShp &optgroup, const SettingRow &last_row);

    virtual void OnActivate();
    virtual void on_preset_loaded() {}
    virtual void build() = 0;
    virtual void update() = 0;
    virtual void toggle_options() = 0;
    virtual void init_options_list();
    void emplace_option(const std::string &opt_key, bool respect_vec_values = false);
    void load_initial_data();
    void update_dirty();
    void update_tab_ui();
    void load_config(const DynamicPrintConfig &config);
    virtual void reload_config();
    // The built role extruders' spinners stop at the printer's extruder count (a page built later
    // reads the count as it builds)
    void update_extruder_role_ranges();
    void update_mode();
    void update_mode_markers();
    void update_visibility();
    virtual void msw_rescale();
    virtual void sys_color_changed();
    Field *get_field(const t_config_option_key &opt_key, int opt_index = -1) const;
    Line *get_line(const t_config_option_key &opt_key);
    std::pair<OG_CustomCtrl *, bool *> get_custom_ctrl_with_blinking_ptr(const t_config_option_key &opt_key,
                                                                         int opt_index = -1);

    Field *get_field(const t_config_option_key &opt_key, Page **selected_page, int opt_index = -1);
    // Enables or disables a field of the active page; a negative index reaches every column of
    // an indexed key. The reason is kept on the field while it is disabled.
    void toggle_option(const std::string &opt_key, bool toggle, int opt_index = -1,
                       const wxString &reason = wxString());
    wxSizer *description_line_widget(wxWindow *parent, ogStaticText **StaticText, wxString text = wxEmptyString);
    bool current_preset_is_dirty() const;
    bool saved_preset_is_dirty() const;
    void update_saved_preset_from_current_preset();

    DynamicPrintConfig *get_config() { return m_config; }
    PresetCollection *get_presets() { return m_presets; }
    const PresetCollection *get_presets() const { return m_presets; }

    void on_value_change(const std::string &opt_key, const boost::any &value);

    void update_wiping_button_visibility();
    void activate_option(const std::string &opt_key, const wxString &category,
                         const std::vector<std::string> &another_blinking_opt_keys = {});
    void cache_config_diff(const std::vector<std::string> &selected_options,
                           const DynamicPrintConfig *config = nullptr);
    void apply_config_from_cache();

    const std::map<wxString, std::string> &get_category_icon_map() { return m_category_icon; }

    static bool validate_custom_gcode(const wxString &title, const std::string &gcode);
    bool validate_custom_gcodes();
    bool validate_custom_gcodes_was_shown{false};
    bool is_vendor_printer() const;

    void edit_custom_gcode(const t_config_option_key &opt_key);
    virtual const std::string &get_custom_gcode(const t_config_option_key &opt_key);
    virtual void set_custom_gcode(const t_config_option_key &opt_key, const std::string &value);

protected:
    void create_line_with_widget(ConfigOptionsGroup *optgroup, const std::string &opt_key, const std::string &path,
                                 widget_t widget);
    wxSizer *compatible_widget_create(wxWindow *parent, PresetDependencies &deps);
    wxSizer *create_preprocessing_scripts_widget(wxWindow *parent, const std::string &opt_key);

    wxPanel *m_preprocessing_panel{nullptr};
    wxListCtrl *m_preprocessing_listbox{nullptr};
    std::function<void()> m_preprocessing_update_buttons;
    std::function<void()> m_preprocessing_mark_missing;
    std::string m_preprocessing_enable_key;
    std::string m_preprocessing_scripts_key;
    void update_preprocessing_panel_visibility();

    wxPanel *m_export_script_panel{nullptr};
    void update_export_script_panel_visibility();
    void compatible_widget_reload(PresetDependencies &deps);
    void load_key_value(const std::string &opt_key, const boost::any &value, bool saved_value = false);

    // return true if cancelled
    bool tree_sel_change_delayed();
    void on_presets_changed();
    void build_preset_description_line(ConfigOptionsGroup *optgroup);
    void update_preset_description_line();
    void update_frequently_changed_parameters();
    void fill_icon_descriptions();
    void set_tooltips_text();
    std::string printer_model() const;

    virtual bool select_preset_by_name(const std::string &name_w_suffix, bool force);
    virtual bool save_current_preset(const std::string &new_name, bool detach);
    virtual bool delete_current_preset();

    ConfigManipulation m_config_manipulation;
    ConfigManipulation get_config_manipulation();
};

class TabPrint : public Tab
{
public:
    TabPrint(wxBookCtrlBase *parent) : Tab(parent, _(L("Print Settings")), Luminary::Preset::TYPE_PRINT) {}
    ~TabPrint() {}

    void build() override;
    void update_description_lines() override;
    void toggle_options() override;
    void update() override;
    void clear_pages() override;
    void sys_color_changed() override;
    void msw_rescale() override;
    bool supports_printer_technology(const PrinterTechnology tech) const override { return tech == ptFFF; }
    void reload_config() override;
    wxSizer *create_manage_substitution_widget(wxWindow *parent);
    wxSizer *create_substitutions_widget(wxWindow *parent);

    // The spec renderer's hooks: the substitutions rows, the description texts and buttons
    // that follow a row or open a group, the volumetric flow alias on its group
    void build_spec_custom_row(ConfigOptionsGroupShp &optgroup, const SettingRow &row) override;
    void on_spec_group_opened(ConfigOptionsGroupShp &optgroup, const SettingRow &first_row) override;
    void after_spec_row(ConfigOptionsGroupShp &optgroup, const SettingRow &row) override;

    // The one write path of the print profile's tuned nozzles (print_nozzles): the Tuned for nozzle dialog's OK, the
    // line's undo and lock, here and on the sidebar. A list of records has no field to carry it, so the nozzles are
    // written in the canonical form into the edited config and the dirty state, the marks and the line's text follow.
    void set_tuned_nozzle(const std::vector<Luminary::Nozzle> &nozzles);
    // Shows the edited pin on the Tuned for nozzle line, when the line is built, and the warning under it while an
    // extruder the plater's print uses has a nozzle the pin does not accept
    void update_tuned_nozzle_line();

private:
    // The line's value text, the last widget of the line, at the lesser of its whole text and the room up to the
    // row's right edge, so a long pin is ellipsized instead of running off the page
    void fit_tuned_nozzle_line();

    // The Tuned for nozzle line's value text, empty while the Nozzle page's controls are not built
    wxWeakRef<wxWindow> m_tuned_nozzle_text;
    // The warning line under it, in the warning colour, hidden while nothing mismatches; empty with the line
    wxWeakRef<ogStaticText> m_tuned_nozzle_warning_line;
    // The text the warning line was last given; its label holds the text wrapped
    wxString m_tuned_nozzle_warning_text;
    ogStaticText *m_recommended_thin_wall_thickness_description_line = nullptr;
    ogStaticText *m_top_bottom_shell_thickness_explanation = nullptr;
    ogStaticText *m_post_process_explanation = nullptr;
    ogStaticText *m_export_script_explanation = nullptr;
    ScalableButton *m_del_all_substitutions_btn{nullptr};
    SubstitutionManager m_subst_manager;
    // The config as the page last showed it: an edit's previous value, which a rejected edit is put back to
    std::unique_ptr<DynamicPrintConfig> m_accepted_config;
};

class TabFilament : public Tab
{
    BitmapComboBox *m_extruders_cb{nullptr};
    int m_active_extruder{0};
    // The extruder set_active_extruder is switching to, taken by select_preset_by_name; -1 outside a switch
    int m_pending_extruder{-1};
    ogStaticText *m_volumetric_speed_description_line{nullptr};
    // The volumetric flow hint computed with the high flow max print speed, under the high flow override group
    ogStaticText *m_high_flow_volumetric_description_line{nullptr};
    ogStaticText *m_cooling_description_line{nullptr};
    // Says which extruders the high flow override group applies to (those with a high flow nozzle)
    ogStaticText *m_high_flow_description_line{nullptr};
    // Says which extruders the standard override group applies to (those with a regular flow nozzle)
    ogStaticText *m_standard_flow_description_line{nullptr};

    void create_line_with_near_label_widget(ConfigOptionsGroupShp optgroup, const std::string &opt_key,
                                            int opt_index = 0);
    void update_line_with_near_label_widget(ConfigOptionsGroupShp optgroup, const std::string &opt_key,
                                            int opt_index = 0, bool is_checked = true);
    void update_filament_overrides_page();

    // The spec renderer's hooks: the ramming row, the nullable rows (the idle temperature, the
    // override page), the wider filament type field, the unlabelled options of the pressure
    // advance lines, the narrow label column of the cooling groups, the group change handlers
    // (spool weight, the volumetric flow alias) and the description texts and script widget
    // that follow a row
    void build_spec_custom_row(ConfigOptionsGroupShp &optgroup, const SettingRow &row) override;
    void build_spec_nullable_row(ConfigOptionsGroupShp &optgroup, const SettingRow &row) override;
    int spec_group_label_width(const SettingRow &first_row) override;
    void on_spec_option(Option &option, const SettingRow &row) override;
    void on_spec_line(Line &line, ConfigOptionsGroupShp &optgroup, const SettingRow &row, size_t extruder_idx) override;
    void on_spec_group_opened(ConfigOptionsGroupShp &optgroup, const SettingRow &first_row) override;
    void after_spec_row(ConfigOptionsGroupShp &optgroup, const SettingRow &row) override;
    void create_extruder_combobox();
    void update_volumetric_flow_preset_hints();
    // Gives the fan curve graph under the Dynamic fan speeds group the edited preset's curve and its shown state
    void update_dynamic_fan_curve();

    std::map<std::string, wxWindow *> m_overrides_options;
    // The last value each override held while it was set, exactly: its field keeps only the text it showed
    DynamicPrintConfig m_override_values;
    void remember_override_value(const std::string &opt_key);
    // Leaving N/A: copies the remembered value when it is the one the field would restore. False when the field
    // has to restore its own.
    bool restore_override_value(ConfigOptionsGroup &optgroup, const Field &field, const std::string &opt_key,
                                int opt_index);

public:
    TabFilament(wxBookCtrlBase *parent) : Tab(parent, _L("Filaments"), Luminary::Preset::TYPE_FILAMENT) {}
    ~TabFilament() {}

    void build() override;
    void update_description_lines() override;
    void toggle_options() override;
    void update() override;
    void clear_pages() override;
    void msw_rescale() override;
    void sys_color_changed() override;
    void reload_config() override;
    bool supports_printer_technology(const PrinterTechnology tech) const override { return tech == ptFFF; }
    void load_current_preset() override;

    // Makes new_selected_extruder the extruder whose filament this tab edits. An extruder the printer does
    // not have is refused. An extruder that holds the filament being edited is taken with no preset
    // switch: nothing is asked and unsaved edits stay. Any other extruder switches the preset, with the
    // unsaved-changes question; the tab's extruder moves only once the switch is made, so what the
    // question saves is seated on the extruder it was edited for. use_stored_answer false: the question is
    // always shown. Returns false, with the tab left on its extruder, when refused or cancelled, and
    // while an earlier call's question is still open.
    bool set_active_extruder(int new_selected_extruder, bool use_stored_answer = true);
    // After the filament slots were cut: when the extruder this tab edits has no slot, moves the tab to
    // the extruder PresetBundle::realign_edited_filament gives, the tab's extruder first, then its
    // dropdown's. Loads nothing. Returns whether the tab moved; with no slot at all nothing changes
    bool leave_removed_extruder();
    // Called once, immediately before the filament slots are cut to slot_count. When the cut would drop
    // unsaved edits of the filament this tab edits, the tab moves to extruder 1 first, by
    // set_active_extruder(0, false): the unsaved-changes question, always shown and without "Remember my
    // choice", whose Save, Transfer and Discard act as at the extruder selector; it lists nothing when the
    // changed keys have no row. The tab has moved, and a Save has written its file, even when the caller
    // then does not cut. Returns false when the question was cancelled, or refused because an earlier
    // extruder switch's question is open; the caller then leaves the extruder count, and the control that
    // shows it, as they were. Returns true when nothing would be dropped, when the filament differs from its
    // saved preset only in empty entries of its script list, or when the question was answered.
    bool leave_extruders_cut_to(size_t slot_count);
    void invalidate_active_extruder() { m_active_extruder = -1; }
    void update_extruder_combobox();
    int get_active_extruder() const { return m_active_extruder; }

    const std::string &get_custom_gcode(const t_config_option_key &opt_key) override;
    void set_custom_gcode(const t_config_option_key &opt_key, const std::string &value) override;

protected:
    bool select_preset_by_name(const std::string &name_w_suffix, bool force) override;
    bool save_current_preset(const std::string &new_name, bool detach) override;
    bool delete_current_preset() override;
};

class TabPrinter : public Tab
{
private:
    bool m_has_single_extruder_MM_page = false;
    bool m_use_silent_mode = false;
    bool m_supports_travel_acceleration = false;
    bool m_supports_min_feedrates = false;
    bool m_is_rrf_flavor = false;     // Track RRF flavor for UI rebuild
    bool m_is_klipper_flavor = false; // Track Klipper flavor for UI rebuild
    bool m_rebuild_kinematics_page = false;
    ogStaticText *m_machine_limits_description_line{nullptr};
    void update_machine_limits_description(const MachineLimitsUsage usage);

    wxButton *m_rrf_retrieve_btn{nullptr};

    ogStaticText *m_fff_print_host_upload_description_line{nullptr};

    // The General page's build plate selector (a ::ComboBox), empty while the page's controls are not built; a weak
    // reference, since a registry dump builds and destroys a page's controls without clearing the pages
    wxWeakRef<wxWindow> m_bed_type_combo;

    // The Extruder pages' nozzle selectors by extruder, empty while a page's controls are not built (a page's
    // controls are destroyed whenever another page is shown, so the references clear themselves)
    std::vector<wxWeakRef<wxWindow>> m_nozzle_fields;
    // The text beside each selector with the rest of the nozzle's description (flags and identifier), same lifetime
    std::vector<wxWeakRef<wxWindow>> m_nozzle_details;

public:
    // Opens the build plates editor (from the gear of the page's or the sidebar row's build plate selector); OK saves
    // the edited list and the installed plate into the printer profile
    void edit_bed_types();
    // Sets the marks of the General page's build plate line as the sidebar's row shows them: the undo arrow while the
    // build plates editor has a change to take back, the lock against the system preset's installed plate
    void decorate_bed_type_line();
    // Opens the nozzles editor for one extruder (from the gear of its Extruder page's or sidebar row's selector, or
    // the abrasive notice's link); OK saves the edited list and the installed nozzles into the printer profile. An
    // extruder past the printer's count opens nothing
    void edit_nozzles(size_t extruder);
    // Sets the marks of every Extruder page's Nozzle line as the sidebar's nozzle rows show them: the undo arrow
    // while the nozzle editor has an OK to take back, the lock against the system preset's nozzle
    void decorate_nozzle_lines();

    size_t m_extruders_count;
    size_t m_extruders_count_old = 0;
    size_t m_initial_extruders_count;
    size_t m_sys_extruders_count;
    size_t m_cache_extruder_count = 0;

    PrinterTechnology m_printer_technology = ptFFF;

    TabPrinter(wxBookCtrlBase *parent) : Tab(parent, _L("Printers"), Luminary::Preset::TYPE_PRINTER) {}
    ~TabPrinter() {}

    void build() override;
    void build_print_host_upload_group(Page *page);
    void build_fff();
    void reload_config() override;
    void activate_selected_page(std::function<void()> throw_if_canceled) override;
    void clear_pages() override;
    void msw_rescale() override;
    void sys_color_changed() override;
    void toggle_options() override;
    void update() override;
    void update_fff();
    void extruders_count_changed(size_t extruders_count);
    PageShp build_kinematics_page();
    void build_extruder_pages(size_t n_before_extruders);
    void build_unregular_pages(bool from_initial_build = false);
    void on_preset_loaded() override;
    void init_options_list() override;
    bool supports_printer_technology(const PrinterTechnology /* tech */) const override { return true; }

    void update_rrf_retrieve_btn_state();
    // Sets the build plate selector from the edited config: the printer's plates as its list, the installed one
    // selected, its name on the face
    void update_bed_type_selector();
    // Sets the Extruder pages' nozzle selectors from the edited config: the printer's nozzles as each list, the
    // extruder's installed nozzle as normalization resolves it selected, the diameter on the face and the
    // description as tooltip
    void update_nozzle_fields();

    // The spec renderer's hooks. The machine limits, extruder and single extruder MM pages are
    // dynamic: their builders above create the page at the moment the state asks and fill it
    // from the spec. The rest: the bed shape, bed type, nozzle and thumbnails rows, the Klipper limits as plain
    // rows, the extruders count pseudo-row and the group change handlers of the General page,
    // the machine limits' row filter by firmware family, the flavour-named RRF group, the
    // stealth legend and the second column, the descriptions and buttons, the extruder colour
    // reset, the copy-to-other-extruders button, the G-code editors' heights, the dependencies
    // page that holds the preset description alone
    bool spec_page_dynamic(const SettingPage &page) override;
    void on_spec_page_built(PageShp &page, const SettingPage &page_def) override;
    bool spec_row_shown(const SettingRow &row) override;
    void build_spec_custom_row(ConfigOptionsGroupShp &optgroup, const SettingRow &row) override;
    void on_spec_option(Option &option, const SettingRow &row) override;
    void on_spec_line(Line &line, ConfigOptionsGroupShp &optgroup, const SettingRow &row, size_t extruder_idx) override;
    void on_spec_group_opened(ConfigOptionsGroupShp &optgroup, const SettingRow &first_row) override;
    void after_spec_row(ConfigOptionsGroupShp &optgroup, const SettingRow &row) override;
    void on_spec_group_closed(ConfigOptionsGroupShp &optgroup, const SettingRow &last_row) override;
    // The page a dynamic builder is filling and the extruder index of its rows, for the hooks
    // that add a group of their own (the stealth legend, the copy button's untitled group)
    PageShp m_spec_page;
    size_t m_spec_extruder_idx = 0;

    wxSizer *create_bed_shape_widget(wxWindow *parent);
    void cache_extruder_cnt(const DynamicPrintConfig *config = nullptr);
    // The extruder count the printer will have once a switch to preset_name is carried out: the count a
    // question of this switch cached for a transfer, else the nozzle count of the stored preset the switch
    // will select (the named one when it exists and is visible, else the first visible one), never of the
    // edited copy.
    size_t extruder_count_after_switch_to(const std::string &preset_name) const;
    bool apply_extruder_cnt_from_cache();
};

} // namespace DSKY
