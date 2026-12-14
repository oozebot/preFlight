///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include "luminary/presets/preset/Preset.hpp"
#include "GUI.hpp"
#include "Event.hpp"
#include "wxExtensions.hpp" // For ScalableButton, ScalableBitmap

#include <wx/panel.h>
#include <wx/sizer.h>
#include <wx/scrolwin.h>
#include <wx/splitter.h>
#include <functional>
#include <memory>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

class wxStaticText;
class wxComboBox;
class wxButton;
class wxSplitterWindow;
class CheckBox;
class ComboBox;
class ScrollablePanel;
class SpinInput;
class SpinInputDouble;
class SwitchButton;
class TextInput;

namespace Luminary
{
class ConfigOptionDef;
class DynamicPrintConfig;
class Preset;
class ModelObject;
struct SettingRow;
} // namespace Luminary

namespace DSKY
{
using namespace Luminary;

// Action button types for sidebar export/slice buttons
enum class ActionButtonType : int
{
    Reslice,
    Export,
    SendGCode,
    Connect
};

// Forward declarations
class Plater;
class BitmapComboBox;
class CategoryBar;
class RowIcons;
class CollapsibleSection;
class PlaterPresetComboBox;
class ObjectList;
class ObjectManipulation;
class ObjectSettings;
class ObjectLayers;
class SlicedInfo;
// ScalableButton is defined in wxExtensions.hpp
class ConfigOptionsGroup;
class FreqChangedParams;
class Tab;
class SidebarTabBar;
class ogStaticText;

/**
 * TabbedSettingsPanel - Base class for settings panels with fixed tab headers
 *
 * Architecture:
 * - Fixed header strip at top with all tab headers (always visible, never scrolls)
 * - Scrollable content area below showing only the active tab's content
 *
 * Subclasses define:
 * - GetTabDefinitions() - returns list of tabs with name, title, icon
 * - BuildTabContent(index) - builds the content panel for each tab
 *
 * The base class handles:
 * - Tab header rendering and click handling
 * - Content area scrolling
 * - Tab switching with proper show/hide
 * - Dark mode styling
 * - DPI scaling
 */
class TabbedSettingsPanel : public wxPanel
{
public:
    TabbedSettingsPanel(wxWindow *parent, Plater *plater);
    virtual ~TabbedSettingsPanel() { *m_alive = false; }

    // Tab switching
    void SwitchToTab(int index);
    void SwitchToTabByName(const wxString &name);
    int GetActiveTabIndex() const { return m_active_tab_index; }
    wxString GetActiveTabName() const;

    // Lifecycle
    virtual void msw_rescale();
    virtual void sys_color_changed();

    // Force content rebuild (e.g., after config change that affects tab visibility)
    void RebuildContent();
    // Rebuild once after the current event, however many requests arrive before it runs; a
    // preset switch asks several times (extruder count, tab visibility, refreshes). `after`
    // runs once the rebuild is done.
    void ScheduleRebuild(std::function<void()> after = {});

    // Update visibility of rows, groups, and sections without rebuilding. `freeze` holds the
    // panel's repaints until the end (an extruder switch passes false: the freeze costs more there);
    // `only_tab` limits the walk to one category, whose rows alone changed
    void UpdateSidebarVisibility(bool freeze = true, int only_tab = -1);

    // Re-assert accent header colors after an external dark-UI pass reset them (build-time fix)
    void ReapplyTitleAccents();

    // Runs the toggle pass again with nothing else changed: the rules, then the fields an open
    // calibration test controls
    void ReapplyToggleRules() { ApplyToggleRules(); }

#ifdef PREFLIGHT_TEST_HOOKS
    // A group box with its overlay header that no page owns: the panel keeps no record of it, so
    // the caller may destroy it at will. Used by the GUI probe.
    wxStaticBoxSizer *CreateDetachedGroupBox(wxWindow *parent, const wxString &label);
#endif

protected:
    // The panel's name in the GUI budget trace: print, filament or printer
    std::string BudgetName() const;

    // Tab definition - subclasses return a vector of these
    struct TabDefinition
    {
        wxString name;      // Internal name (for persistence/lookup)
        wxString title;     // Display title
        wxString icon_name; // Icon resource name (from get_bmp_bundle)
    };

    // Subclasses MUST implement these
    virtual std::vector<TabDefinition> GetTabDefinitions() = 0;
    virtual wxPanel *BuildTabContent(int tab_index) = 0;

    // Config access - subclasses MUST implement
    virtual DynamicPrintConfig &GetEditedConfig() = 0;
    virtual const DynamicPrintConfig &GetEditedConfig() const = 0;
    virtual const Preset *GetSystemPresetParent() const = 0;
    virtual Tab *GetSyncTab() const = 0;
    virtual Preset::Type GetPresetType() const = 0;

    // Optional: called after tab switch completes
    virtual void OnTabSwitched(int old_index, int new_index) {}

    // Optional: called during sys_color_changed for subclass-specific updates
    virtual void OnSysColorChanged() {}

    // The enable rules of the row specification applied to the edited preset: every row a rule
    // names is enabled or disabled, the rule's reason ahead of the tooltip while it is disabled.
    // Runs after content is built and after every change.
    void ApplyToggleRules();
    // What is not a rule but must precede them (the printer's machine-limits-usage choices)
    virtual void BeforeToggleRules() {}
    virtual size_t ToggleExtrudersCount() const { return 1; }
    virtual void ApplyToggleState(const std::string &registry_key, bool enabled, const wxString &reason) = 0;

    // Optional: called before content is destroyed during RebuildContent()
    // Subclasses should override to clear their m_setting_controls map
    virtual void ClearSettingControls() {}

    // Show/hide rows based on sidebar_visibility config (subclasses override to iterate m_setting_controls)
    virtual void UpdateRowVisibility() {}

    // Non-setting auxiliary rows (buttons, notes) that should hide when all sibling settings are hidden
    // Each pair: (row_sizer to show/hide, parent_sizer that also contains setting rows)
    std::vector<std::pair<wxSizer *, wxSizer *>> m_auxiliary_rows;

    // The [sidebar_visibility] key a row's pin reads, and the keys a pin click writes. A row that
    // stands for one index of a per-extruder option reads its current index and writes all of them.
    virtual std::string PinReadKey(const std::string &key) const { return key; }
    virtual std::vector<std::string> PinWriteKeys(const std::string &key) const { return {key}; }

    // The section a category is shown in
    CollapsibleSection *GetTabSection(int index) const
    {
        return index >= 0 && index < static_cast<int>(m_tabs.size()) ? m_tabs[index].section : nullptr;
    }

    // Per-row pins (the pin slot of each row's icons), shown only in edit mode. A vector of
    // (opt_key, icons) rather than a map keyed by opt_key: the same opt_key can appear in two
    // groups (e.g. perimeter_generator in both Advanced and Arachne), and a map would drop one
    // pin, leaving an orphan that never gets hidden outside edit mode.
    std::vector<std::pair<std::string, RowIcons *>> m_visibility_checkboxes;

    // Show/hide and refresh the pin checkboxes to match the current edit-mode and pinned state
    void UpdateVisibilityCheckboxes();

    // Access for subclasses
    Plater *GetPlater() const { return m_plater; }
    wxPanel *GetContentArea() const;          // Returns active tab's content panel for child parenting
    wxPanel *GetContentArea(int index) const; // Returns specific tab's content panel for child parenting
    int GetTabCount() const { return static_cast<int>(m_tabs.size()); }
    const wxString &GetTabName(int index) const { return m_tabs[index].definition.name; }

    // Helper for subclasses to trigger content area layout update
    void UpdateContentLayout();

    // Helper for subclasses to apply dark mode styling to content panels
    void ApplyDarkModeToPanel(wxWindow *window);

    // Helper for subclasses to enable/disable a setting control with proper styling
    // Handles Windows-specific wxTextCtrl workaround (SetEditable instead of Enable)
    void ToggleOptionControl(wxWindow *control, bool enable);

    // Applies one rule state to a row of the panel's control map: the control's enabled state,
    // and the reason ahead of the definition's tooltip on the label and the control while the
    // row is disabled (the label stays hoverable when the control does not)
    template<typename Elements>
    void ApplyToggleStateTo(std::map<std::string, Elements> &controls, const std::string &registry_key, bool enabled,
                            const wxString &reason)
    {
        auto it = controls.find(registry_key);
        if (it == controls.end())
            return;
        Elements &ui = it->second;
        ToggleOptionControl(ui.control, enabled);
        ui.disabled_reason = enabled ? wxString() : reason;
        const ConfigOptionDef *def = print_config_def.get(registry_key.substr(0, registry_key.find('#')));
        wxString tooltip = (def == nullptr || def->tooltip.empty()) ? wxString() : from_u8(def->tooltip);
        if (!ui.disabled_reason.IsEmpty())
            tooltip = tooltip.IsEmpty() ? ui.disabled_reason : ui.disabled_reason + "\n\n" + tooltip;
        for (wxWindow *window : {ui.label_text, ui.control})
        {
            if (window == nullptr)
                continue;
            if (tooltip.IsEmpty())
                window->UnsetToolTip();
            else
                window->SetToolTip(tooltip);
        }
    }

    // Helper for subclasses to update undo/lock icons for a setting
    // Uses virtual GetEditedConfig() and GetSystemPresetParent() for config access
    void UpdateUndoUICommon(const std::string &opt_key, RowIcons *undo_icon, RowIcons *lock_icon,
                            const std::string &original_value);

    // An undo of a numeric row: puts the row's original serialized value back into the edited config
    // with all its digits (the selected preset's own option when it serializes to original) and returns
    // the serialized value the field is to show. Any other row stores nothing and gets original back.
    std::string RestoreNumericValue(const std::string &opt_key, const std::string &original);
    // The same for entry idx of a float list, original being that entry's number: restored receives the
    // stored number; false, storing nothing, when original is not one number or the list has no entry idx.
    bool RestoreFloatEntry(const std::string &opt_key, size_t idx, const std::string &original, double &restored);

    // Helper struct for row UI creation context. The row's pin, lock and undo are the slots of one
    // RowIcons window: the three pointers name that window by the role the caller uses.
    struct RowUIContext
    {
        wxBoxSizer *row_sizer{nullptr};
        wxBoxSizer *left_sizer{nullptr};
        RowIcons *lock_icon{nullptr};
        RowIcons *undo_icon{nullptr};
        wxStaticText *label_text{nullptr};
        RowIcons *visibility_checkbox{nullptr}; // Pin slot, shown only in Edit Visibility mode
        wxString tooltip;
        const ConfigOptionDef *opt_def{nullptr};
    };

    // Creates the common row UI elements (icons, label, sizers)
    // Returns empty context (row_sizer==nullptr) if opt_key not found in config
    RowUIContext CreateRowUIBase(wxWindow *parent, const std::string &opt_key, const wxString &label);

    // Creates a row's icons (the pin, shown only in Edit Visibility mode, when `pin_key` is not
    // empty; the lock and the undo mark unless `with_marks` is false, for a row with no option
    // behind it) and adds them to left_sizer. Used by CreateRowUIBase and by the special row
    // builders so their rows pin, lock and undo like normal rows.
    RowIcons *AddRowIcons(wxWindow *parent, wxSizer *left_sizer, const std::string &pin_key, bool with_marks = true);

    // Build a group box (FlatStaticBox) with an overlay header that hosts the section pin checkbox
    // (mirrors the main-settings section checkbox). The checkbox toggles every row in the group.
    wxStaticBoxSizer *CreateFlatStaticBoxSizer(wxWindow *parent, const wxString &label, int orient = wxVERTICAL);

    // The spec renderer, the one builder behind every page of every panel: the rows of this
    // panel's preset whose sidebar page is `spec_page`, in sidebar order; a group box per run of
    // rows sharing a group title (the sidebar's own title where the spec carries one, the Settings
    // page's otherwise); every row through CreateSpecRow with the sidebar's own label where the
    // spec carries one and the definition's label otherwise. The hooks below let a panel host
    // groups in sub-panels and add the widgets that are not rows; their defaults do nothing.
    wxPanel *BuildPageFromSpec(const std::string &spec_page, size_t extruder_idx = 0);
    struct SpecGroupHost
    {
        wxWindow *parent{nullptr};
        wxSizer *sizer{nullptr};
    };
    // The row itself, through the panel's row factories.
    virtual void CreateSpecRow(wxWindow *parent, wxSizer *group, const SettingRow &row, const wxString &label,
                               size_t extruder_idx) = 0;
    // A row the panel leaves out in the current state (extruder offsets with one extruder).
    virtual bool SpecRowShown(const SettingRow &row) const { return true; }
    // Where a group whose first row is `first_row` is built: the page content by default, a
    // sub-panel for the machine limits of one firmware family.
    virtual SpecGroupHost SpecGroupHostFor(wxWindow *content, wxSizer *sizer, const SettingRow &first_row)
    {
        return {content, sizer};
    }
    // Widgets placed before a group on its host, inside a group before its rows, and after a row.
    virtual void BeforeSpecGroup(wxWindow *parent, wxSizer *sizer, const SettingRow &first_row, size_t extruder_idx) {}
    virtual void OnSpecGroupOpened(wxWindow *parent, wxSizer *group, const SettingRow &first_row) {}
    virtual void AfterSpecRow(wxWindow *parent, wxSizer *group, const SettingRow &row, size_t extruder_idx) {}

    // Section-header pin checkbox: ticking/unticking toggles all rows in its group. Shown only in edit mode.
    struct SectionCheckbox
    {
        ::CheckBox *checkbox{nullptr};
        wxSizer *group_sizer{nullptr};
        wxWindow *header_panel{nullptr};
        wxWindow *box{nullptr};       // the FlatStaticBox the header overlays (for positioning)
        wxStaticText *label{nullptr}; // overlay group-box title (accent-colored; re-applied on theme change)
        int y_pos{0};
        int full_w{0};  // header width with the checkbox shown (edit mode)
        int label_w{0}; // header width with only the label (normal mode)
        int height{0};
    };
    std::vector<SectionCheckbox> m_section_checkboxes;

    void UpdateSectionCheckboxes();                         // show/hide + refresh tri-state from the group's rows
    void SetGroupPinned(wxSizer *group_sizer, bool pinned); // pin/unpin every row in the group

    // Binds undo icon click handler to revert the setting value
    void BindUndoHandler(RowIcons *undo_icon, const std::string &opt_key,
                         std::function<void(const std::string &)> on_setting_changed);

    // Called by derived class constructors after vtable is set up
    void BuildUI();

private:
    void EnsureContentBuilt(int index);
    void UpdateSizerProportions();

    // Category fold state. Every category is open by default; a header click stores its state
    // under [sidebar_expanded] <panel>/<category>, so the sidebar reopens the way it was left.
    std::string CategoryStateKey(const TabDefinition &def) const;
    bool IsCategoryStoredExpanded(const TabDefinition &def) const;
    void StoreCategoryExpanded(const TabDefinition &def, bool expanded);
    void SetCategoryExpanded(size_t index, bool expanded);     // programmatic: stores nothing
    void OnCategoryExpandChanged(size_t index, bool expanded); // header click
    void ApplyCategoryStates();                                // edit mode opens all, else stored states
    bool m_applying_category_states{false};                    // mutes the click callback during the above

    Plater *m_plater;
    wxBoxSizer *m_main_sizer{nullptr};
    ScrollablePanel *m_scroll_area{nullptr}; // Single scroll area for all sections

    // Tab state - each tab is a non-collapsible section header with content
    struct TabState
    {
        TabDefinition definition;
        CollapsibleSection *section{nullptr};
        wxPanel *content_container{nullptr}; // Plain panel inside section for content parenting
        wxPanel *content{nullptr};
        bool content_built{false};
    };
    std::vector<TabState> m_tabs;
    int m_active_tab_index{0}; // Only used temporarily during EnsureContentBuilt()

public:
    // Registry dump (PREFLIGHT_DUMP_SIDEBAR): one line per row in creation order with the page,
    // group and order the row was built into, the widget class, its shown and enabled state and
    // the edited value. The before / after files of a layout refactor must match line for line.
    struct RowPlacement
    {
        std::string key; // the registry key (a per-extruder row carries "#<extruder>")
        std::string page;
        std::string group;
        int order{0};
    };
    struct RegistryRowInfo
    {
        std::string widget_class;
        bool shown{false};
        bool enabled{false};
        std::string reason; // the rule's reason while disabled
    };
    void EnsureAllContentBuilt();
    void DumpRegistry(const std::string &path);

protected:
    // Called by every subclass right where it inserts into its m_setting_controls.
    void NoteRowPlacement(const std::string &registry_key);
    virtual bool LookupRegistryRow(const std::string &registry_key, RegistryRowInfo &out) const = 0;
    // The rows the dump writes, in order: the noted placements by default. A panel whose page
    // stands for several indices expands it back into one block per index.
    virtual std::vector<RowPlacement> RegistryPlacements() const { return m_row_placements; }
    // Called before each dumped row and after the last: a panel may bind the row's index first
    virtual void BeforeRegistryRow(const RowPlacement & /*row*/) {}
    virtual void AfterRegistryRows() {}
    std::vector<RowPlacement> m_row_placements;
    std::string m_building_group; // the title of the group being built (CreateFlatStaticBoxSizer)

private:
    // ScheduleRebuild(): one queued rebuild at a time, and the queued callback checks that the
    // panel still exists.
    bool m_rebuild_pending{false};
    std::vector<std::function<void()>> m_after_rebuild;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};

/**
 * PrintSettingsPanel - Print settings with fixed tab headers
 *
 * Tabs: Layers, Infill, Skirt/Brim, Support, Speed, Extruders, Advanced, Output
 */
class PrintSettingsPanel : public TabbedSettingsPanel
{
public:
    PrintSettingsPanel(wxWindow *parent, Plater *plater);
    // Shows the edited pin on the Tuned for nozzle line and its marks, and the warning under it while an extruder the
    // plater's print uses has a nozzle the pin does not accept; the Print tab calls it after a write, the plater after
    // every validate
    void UpdateTunedNozzleRow();
    // Gives the overhang speed curve graph, its footnote and the order warning the edited print, filament and printer
    // again; the sidebar calls it when a filament or printer value or preset the curves read changes
    void UpdateOverhangCurve();

    void RefreshFromConfig();
    // Rewrites every control from the edited config; the caller holds the update guard.
    void ReloadControls();
    void ResetOriginalValues();
    // The role extruders' spinners stop at the printer's extruder count
    void UpdateExtruderRoleRanges();

#ifdef PREFLIGHT_TEST_HOOKS
    // The control of opt_key's row, nullptr when the row is not built; that row's undo mark clicked (a row
    // of CreateSettingRow; any other row is left as it is)
    wxWindow *SettingControl(const std::string &opt_key) const;
    void ClickSettingUndo(const std::string &opt_key);
#endif

    // Override base class
    void msw_rescale() override;
    void sys_color_changed() override;

protected:
    // TabbedSettingsPanel interface
    std::vector<TabDefinition> GetTabDefinitions() override;
    wxPanel *BuildTabContent(int tab_index) override;
    void OnSysColorChanged() override;
    void ClearSettingControls() override
    {
        m_setting_controls.clear();
        m_tuned_nozzle_text = nullptr;
        m_tuned_nozzle_warning = nullptr;
        m_tuned_nozzle_warning_text.clear();
    }
    bool LookupRegistryRow(const std::string &registry_key, RegistryRowInfo &out) const override;

    // Config access (implements TabbedSettingsPanel abstract methods)
    DynamicPrintConfig &GetEditedConfig() override;
    const DynamicPrintConfig &GetEditedConfig() const override;
    const Preset *GetSystemPresetParent() const override;
    Tab *GetSyncTab() const override;
    Preset::Type GetPresetType() const override { return Preset::TYPE_PRINT; }

private:
    // The spec renderer's hooks: the row factory (a custom row builds nothing there), the Tuned for nozzle line that
    // opens the Nozzle group, and the "Set all widths" button after its row
    void CreateSpecRow(wxWindow *parent, wxSizer *group, const SettingRow &row, const wxString &label,
                       size_t extruder_idx) override;
    void OnSpecGroupOpened(wxWindow *parent, wxSizer *group, const SettingRow &first_row) override;
    void AfterSpecRow(wxWindow *parent, wxSizer *group, const SettingRow &row, size_t extruder_idx) override;
    // The Tuned for nozzle line: the print profile's pin as text, then a gear opening the dialog whose OK writes it
    // through the Print tab's set_tuned_nozzle, with the warning under them in the same value cell; registered under
    // print_nozzles, so it pins, locks and undoes as a row does
    void AddTunedNozzleRow(wxWindow *parent, wxSizer *group);
    // The warning shown with its row while it has a text, in the warning colour; true when its shown state changed
    bool ApplyTunedNozzleWarningState();

    // Setting row helpers
    void CreateSettingRow(wxWindow *parent, wxSizer *sizer, const std::string &opt_key, const wxString &label,
                          bool full_width = false);
    void CreateMultilineSettingRow(wxWindow *parent, wxSizer *sizer, const std::string &opt_key, const wxString &label,
                                   int num_lines = 5);
    void OnSettingChanged(const std::string &opt_key);
    // The undo mark of a row of CreateSettingRow: the row's original value put back and committed
    void UndoSetting(const std::string &opt_key);
    void UpdateUndoUI(const std::string &opt_key);
    void ApplyToggleState(const std::string &registry_key, bool enabled, const wxString &reason) override;

    // Per-setting UI elements
    struct SettingUIElements
    {
        wxWindow *control{nullptr};
        // The row's one RowIcons, by the slot each caller uses (its Lock and its Undo)
        RowIcons *lock_icon{nullptr};
        RowIcons *undo_icon{nullptr};
        wxWindow *label_text{nullptr};
        std::string original_value;
        wxString disabled_reason;       // the rule's reason while a rule disables the row
        wxSizer *row_sizer{nullptr};    // The row's top-level sizer (for show/hide)
        wxSizer *parent_sizer{nullptr}; // The group sizer containing this row
    };
    std::map<std::string, SettingUIElements> m_setting_controls;

    // The Tuned for nozzle line's value text, null while the Nozzle tab's content is not built
    wxStaticText *m_tuned_nozzle_text{nullptr};
    // The warning under the gear and the text, built and cleared with them
    ogStaticText *m_tuned_nozzle_warning{nullptr};
    // The text the warning was last given; its label holds the text wrapped
    wxString m_tuned_nozzle_warning_text;
    // A layout for the warning's wrapped height is queued
    bool m_tuned_nozzle_relayout_pending{false};

    // Flag to prevent cascading events during RefreshFromConfig
    bool m_disable_update{false};

    void UpdateRowVisibility() override;
};

/**
 * PrinterSettingsPanel - Printer settings with fixed tab headers
 *
 * Tabs: General, Machine Limits, Extruder 1 [, Extruder 2, ...]
 * Note: Extruder tabs are dynamic based on printer's extruder count
 */
class PrinterSettingsPanel : public TabbedSettingsPanel
{
public:
    PrinterSettingsPanel(wxWindow *parent, Plater *plater);
    ~PrinterSettingsPanel();

    // Reads every row from the edited config; `extruder_rows_only` limits it to the Extruders page
    // (an extruder switch)
    void RefreshFromConfig(bool extruder_rows_only = false);
    // The Nozzle row of the Extruders page: the selected extruder's installed nozzle and the marks
    void UpdateNozzleRow();
    void ResetOriginalValues();

    // Override base class
    void msw_rescale() override;
    void sys_color_changed() override;

    // Called when extruder count changes - rebuilds tabs
    void UpdateExtruderCount(size_t count);
    // The printer's extruder count set as its spinner sets it (the printer's per-extruder values,
    // the Printer tab, the plater), the spinner showing the new count
    void SetExtruderCount(int new_count);
    // The count row's undo mark: the saved preset's count restored through SetExtruderCount, no diameter written
    void UndoExtruderCount();
    // Test hook support: the "Single Extruder Multi Material" checkbox set and its handler run as a click does
    void SetSingleExtruderMultiMaterial(bool on);
#ifdef PREFLIGHT_TEST_HOOKS
    // The control of opt_key's row, nullptr when the row is not built. A row of the Extruders page is reached with
    // `extruder` 0 or more and only while that extruder is the selected one; any other row with `extruder` below 0.
    // That row's undo mark clicked (a row of CreateSettingRow; any other row is left as it is)
    wxWindow *SettingControl(const std::string &opt_key, int extruder) const;
    void ClickSettingUndo(const std::string &opt_key);
#endif

    // Selecting the extruder whose values the Extruders section shows commits the sidebar field
    // being edited to the current extruder, then reads every row of the page at the new index into
    // the existing controls: nothing is created or destroyed.
    size_t GetExtrudersCount() const { return m_extruders_count; }
    void SelectExtruder(size_t idx);
    // The selector's colours follow the plater's extruder colours (an extruder or filament colour
    // changed); the cells, the selection and the rows stay
    void UpdateExtruderSwatches();

    // The most cells a row of the selector holds: more extruders wrap into a second row, filled
    // evenly (13: 7 and 6)
    static constexpr int EXTRUDERS_PER_ROW = 12;

protected:
    // TabbedSettingsPanel interface
    std::vector<TabDefinition> GetTabDefinitions() override;
    wxPanel *BuildTabContent(int tab_index) override;
    void OnSysColorChanged() override;
    bool LookupRegistryRow(const std::string &registry_key, RegistryRowInfo &out) const override;
    std::vector<RowPlacement> RegistryPlacements() const override;
    void BeforeRegistryRow(const RowPlacement &row) override;
    void AfterRegistryRows() override;
    std::string PinReadKey(const std::string &key) const override { return PinKey(key); }
    std::vector<std::string> PinWriteKeys(const std::string &key) const override;
    // The stored pin of a row: Extruder 1's ("key#0") for every row of the Extruders page
    std::string PinKey(const std::string &key) const;
    // Deletes the other extruders' stored pins of the Extruders page, once per start
    void MigrateExtruderPins();
    void ClearSettingControls() override
    {
        m_setting_controls.clear();
        m_extruder_row_keys.clear();
        m_extruder_bar = nullptr;
        m_extruder_tab_index = -1;
        m_marlin_limits_panel = nullptr;
        m_rrf_limits_panel = nullptr;
        m_klipper_limits_panel = nullptr;
        m_stealth_mode_note = nullptr;
        m_nozzle_icons = nullptr;
        m_nozzle_selector = nullptr;
    }

    // Config access (implements TabbedSettingsPanel abstract methods)
    DynamicPrintConfig &GetEditedConfig() override;
    const DynamicPrintConfig &GetEditedConfig() const override;
    const Preset *GetSystemPresetParent() const override;
    Tab *GetSyncTab() const override;
    Preset::Type GetPresetType() const override { return Preset::TYPE_PRINTER; }

private:
    // The spec renderer's hooks: the row factories (per-extruder rows on the extruder pages), the
    // extruder offset only with several extruders, the machine limits of each firmware family in
    // its own sub-panel, and the widgets that are not rows: the bed shape row, the extruder count
    // spinner, the "apply to other extruders" button, the notes and the RRF retrieve button
    void CreateSpecRow(wxWindow *parent, wxSizer *group, const SettingRow &row, const wxString &label,
                       size_t extruder_idx) override;
    bool SpecRowShown(const SettingRow &row) const override;
    SpecGroupHost SpecGroupHostFor(wxWindow *content, wxSizer *sizer, const SettingRow &first_row) override;
    void BeforeSpecGroup(wxWindow *parent, wxSizer *sizer, const SettingRow &first_row, size_t extruder_idx) override;
    void OnSpecGroupOpened(wxWindow *parent, wxSizer *group, const SettingRow &first_row) override;
    void AfterSpecRow(wxWindow *parent, wxSizer *group, const SettingRow &row, size_t extruder_idx) override;
    void AddBedShapeRow(wxWindow *parent, wxSizer *group);
    void AddExtruderCountRow(wxWindow *parent, wxSizer *group);
    void AddNozzleRow(wxWindow *parent, wxSizer *group);
    void AddApplyToOtherExtrudersButton(wxWindow *parent, wxSizer *sizer, size_t extruder_idx);

    // Helper to check if Single Extruder MM tab should be shown
    bool ShouldShowSingleExtruderMM() const;

    void UpdateMachineLimitsVisibility();
    void OnRetrieveFromMachine();

    // Setting row helpers
    void CreateSettingRow(wxWindow *parent, wxSizer *sizer, const std::string &opt_key, const wxString &label,
                          bool full_width = false);
    void CreateMultilineSettingRow(wxWindow *parent, wxSizer *sizer, const std::string &opt_key, const wxString &label,
                                   int num_lines = 5);
    void OnSettingChanged(const std::string &opt_key);
    // The undo mark of a row of CreateSettingRow: the row's original value put back and committed
    void UndoSetting(const std::string &opt_key);
    void UpdateUndoUI(const std::string &opt_key);
    void ApplyToggleState(const std::string &registry_key, bool enabled, const wxString &reason) override;
    void ApplyToggleStateIfChanged(const std::string &key, bool enabled, const wxString &reason);
    size_t ToggleExtrudersCount() const override { return m_extruders_count; }
    // The machine-limits-usage choices follow the firmware flavour; refreshed before the rules run
    void BeforeToggleRules() override { UpdateMachineLimitsUsageChoices(); }
    void UpdateMachineLimitsUsageChoices();

    void CreateExtruderSettingRow(wxWindow *parent, wxSizer *sizer, const std::string &opt_key, const wxString &label,
                                  size_t extruder_idx);
    void OnExtruderSettingChanged(const std::string &opt_key, size_t extruder_idx);

    // The Extruders section: one page whose rows are stored under their bare keys, the index they
    // stand for being the selected extruder. `key#<selected>` for a row of that page, else key.
    std::string ExtruderKey(const std::string &key) const;
    bool IsExtruderRowKey(const std::string &key) const { return m_extruder_row_keys.count(key) != 0; }
    // Reads the page at `idx`: the undo marks from the saved preset, the values, the rules; the
    // row visibility follows the pins of the new index
    void RebindExtruder(size_t idx);
    void BuildExtruderSelector(wxPanel *content);
    void UpdateExtruderSelector(); // the cells (labels, colours) and the section's "3 / 8" badge
    std::vector<wxColour> ExtruderSwatches() const;
    void UpdateExtruderBadge();
    void UpdateExtruderMarks(); // the dot on each cell whose values differ from the saved preset

    size_t m_selected_extruder{0};
    std::set<std::string> m_extruder_row_keys;
    CategoryBar *m_extruder_bar{nullptr};
    ::SpinInput *m_extruder_count_spin{nullptr}; // the General page's extruder count
    // The Extruders page's Nozzle group's first line: the selected extruder's installed nozzle, as the Printer tab's
    // Extruder page shows it (the nozzle selector with the gear and the marks; the description on hover only)
    RowIcons *m_nozzle_icons{nullptr};
    ::ComboBox *m_nozzle_selector{nullptr};
    int m_extruder_tab_index{-1};
    // The selection before a registry dump walked the indices, restored after it
    std::optional<size_t> m_dump_restore_extruder;

    // Machine limits sub-panels (show/hide based on gcode_flavor)
    wxPanel *m_marlin_limits_panel{nullptr};
    wxPanel *m_rrf_limits_panel{nullptr};
    wxPanel *m_klipper_limits_panel{nullptr};
    wxStaticText *m_stealth_mode_note{nullptr};

    // Extruder tracking
    size_t m_extruders_count{1};

    // Per-setting UI elements
    struct SettingUIElements
    {
        wxWindow *control{nullptr};
        wxWindow *control_y{nullptr}; // the second field of a point row (the extruder offset's Y)
        // The row's one RowIcons, by the slot each caller uses (its Lock and its Undo)
        RowIcons *lock_icon{nullptr};
        RowIcons *undo_icon{nullptr};
        wxWindow *label_text{nullptr};
        std::string original_value;
        wxString disabled_reason;       // the rule's reason while a rule disables the row
        wxSizer *row_sizer{nullptr};    // The row's top-level sizer (for show/hide)
        wxSizer *parent_sizer{nullptr}; // The group sizer containing this row
        // What the icons and the rule last showed (-1 before the first update), so an update that
        // changes nothing sets no bitmap and no tooltip
        int undo_state{-1};
        int lock_state{-1};
        int toggle_state{-1};
    };
    std::map<std::string, SettingUIElements> m_setting_controls;

    // The saved preset's value of the row, at the selected extruder for a row of the Extruders page
    void ComputeOriginalValue(const std::string &key, SettingUIElements &ui, const DynamicPrintConfig &saved) const;

    void UpdateRowVisibility() override;

    // Preserved original values that persist across rebuilds
    // Used to maintain undo state when content is rebuilt (e.g., after extruder count change)
    std::map<std::string, std::string> m_preserved_original_values;

    // Flag to prevent cascading events during RefreshFromConfig
    bool m_disable_update{false};

    // Safety flag for CallAfter - prevents use-after-free if panel is destroyed while callback is pending
    std::shared_ptr<bool> m_prevent_call_after_crash = std::make_shared<bool>(true);
};

/**
 * FilamentSettingsPanel - Filament settings with fixed tab headers
 *
 * Tabs: Filament, Cooling, Advanced, Overrides
 */
class FilamentSettingsPanel : public TabbedSettingsPanel
{
public:
    FilamentSettingsPanel(wxWindow *parent, Plater *plater);

    void RefreshFromConfig();
    void ResetOriginalValues();

#ifdef PREFLIGHT_TEST_HOOKS
    // The control of opt_key's row, nullptr when the row is not built; that row's undo mark clicked (a row of
    // CreateSettingRow; any other row is left as it is); a row's tick box set and its event sent through it, as
    // the box's click does (nothing for a row without a tick box)
    wxWindow *SettingControl(const std::string &opt_key) const;
    void ClickSettingUndo(const std::string &opt_key);
    void SetSettingTicked(const std::string &opt_key, bool ticked);
#endif

    // Override base class
    void msw_rescale() override;
    void sys_color_changed() override;

protected:
    // TabbedSettingsPanel interface
    std::vector<TabDefinition> GetTabDefinitions() override;
    wxPanel *BuildTabContent(int tab_index) override;
    void OnSysColorChanged() override;
    bool LookupRegistryRow(const std::string &registry_key, RegistryRowInfo &out) const override;
    void ClearSettingControls() override
    {
        m_setting_controls.clear();
        m_override_checkboxes.clear();
    }

    // Config access (implements TabbedSettingsPanel abstract methods)
    DynamicPrintConfig &GetEditedConfig() override;
    const DynamicPrintConfig &GetEditedConfig() const override;
    const Preset *GetSystemPresetParent() const override;
    Tab *GetSyncTab() const override;
    Preset::Type GetPresetType() const override { return Preset::TYPE_FILAMENT; }

private:
    // The spec renderer's hooks: the row factories (the enable-checkbox row for nullable keys),
    // and the ramming row after the last single-extruder MMU row
    void CreateSpecRow(wxWindow *parent, wxSizer *group, const SettingRow &row, const wxString &label,
                       size_t extruder_idx) override;
    void AfterSpecRow(wxWindow *parent, wxSizer *group, const SettingRow &row, size_t extruder_idx) override;

    // Setting row helpers
    void CreateSettingRow(wxWindow *parent, wxSizer *sizer, const std::string &opt_key, const wxString &label,
                          bool full_width = false);
    void CreateMultilineSettingRow(wxWindow *parent, wxSizer *sizer, const std::string &opt_key, const wxString &label,
                                   int num_lines = 5);
    void CreateNullableSettingRow(wxWindow *parent, wxSizer *sizer, const std::string &opt_key, const wxString &label);
    void OnSettingChanged(const std::string &opt_key);
    void OnNullableSettingChanged(const std::string &opt_key, bool is_checked);
    // The undo mark of a row of CreateSettingRow: the row's original value put back and committed
    void UndoSetting(const std::string &opt_key);
    void UpdateUndoUI(const std::string &opt_key);
    void UpdateOverridesToggleState();
    void ApplyToggleState(const std::string &registry_key, bool enabled, const wxString &reason) override;

    // Per-setting UI elements
    struct SettingUIElements
    {
        wxWindow *control{nullptr};
        // The row's one RowIcons, by the slot each caller uses (its Lock and its Undo)
        RowIcons *lock_icon{nullptr};
        RowIcons *undo_icon{nullptr};
        wxWindow *label_text{nullptr};
        ::CheckBox *enable_checkbox{nullptr}; // For nullable options
        std::string original_value;
        wxString disabled_reason;          // the rule's reason while a rule disables the row
        std::string last_meaningful_value; // Last non-nil value
        wxSizer *row_sizer{nullptr};       // The row's top-level sizer (for show/hide)
        wxSizer *parent_sizer{nullptr};    // The group sizer containing this row
    };
    std::map<std::string, SettingUIElements> m_setting_controls;

    // Map of nullable option checkboxes for quick access
    std::map<std::string, ::CheckBox *> m_override_checkboxes;

    // Flag to prevent cascading events during RefreshFromConfig
    bool m_disable_update{false};

    void UpdateRowVisibility() override;
};

/**
 * ProcessSection - The Print Settings section wrapper
 *
 * Contains:
 * - Print preset selector
 * - PrintSettingsPanel with nested category accordions
 */
class ProcessSection : public wxPanel
{
public:
    ProcessSection(wxWindow *parent, Plater *plater);
    PrintSettingsPanel *settings_panel() const { return m_settings_panel; }

    void SetPresetComboBox(PlaterPresetComboBox *combo);
    void UpdateFromConfig();
    void ResetOriginalValues();
    void RebuildContent();
    void UpdateSidebarVisibility();

    void msw_rescale();
    void sys_color_changed();
    void ReapplyTitleAccents();

private:
    void BuildUI();
    void OnSavePreset();

    Plater *m_plater;
    PlaterPresetComboBox *m_preset_combo;
    PrintSettingsPanel *m_settings_panel;
    ScalableButton *m_btn_save;

    wxBoxSizer *m_main_sizer;
};

/**
 * Sidebar - Modern resizable sidebar with collapsible sections
 *
 * Architecture:
 * - Resizable via splitter or drag handle
 * - Collapsible accordion sections: Printer, Filament, Process, Objects
 * - Inline settings editing in Process section
 * - Clean separation of concerns
 */
class Sidebar : public wxPanel
{
public:
    Sidebar(Plater *parent);
    ~Sidebar();

    // Accessors for compatibility with existing code
    Plater *plater() const { return m_plater; }
    ObjectList *obj_list() const { return m_object_list; }
    // Moves the focus off the field being edited, so its value is committed where it belongs. True when the
    // store it caused showed "Invalid numeric input."
    bool CommitFocusedField();
    void SetEditVisibilityMode(bool edit);

    // For the test hooks only (GuiTestHooks); each acts as the user's click or edit does.
    // Registry dump (PREFLIGHT_DUMP_SIDEBAR): the three panels in both layouts and both
    // visibility modes, twelve files under dir; the layout and mode in force are restored after.
    void dump_settings_registry(const std::string &dir);
#ifdef PREFLIGHT_TEST_HOOKS
    // The group box with its overlay header outside any page, for the GUI probe (PREFLIGHT_GUI_PROBE)
    wxStaticBoxSizer *create_probe_group_box(wxWindow *parent, const wxString &label);
    // The text field, list or spin control of the settings row of opt_key in the panel of that preset
    // type; the Printer panel's row of extruder `extruder` (zero based) when it is 0 or more. nullptr when
    // the row is not built, and for an extruder that is not the one the Extruders page shows.
    wxWindow *setting_control(Preset::Type type, const std::string &opt_key, int extruder = -1) const;
    // That row's undo mark clicked, and a Filament panel row's tick box set
    void click_setting_undo(Preset::Type type, const std::string &opt_key);
    void set_setting_ticked(const std::string &opt_key, bool ticked);
#endif
    // The Printer panel's Extruders section: its extruder count, and a switch to another extruder
    size_t printer_extruders_count() const;
    void select_printer_extruder(size_t idx);
    // The printer's extruder count set as the Printer panel's spinner sets it, and taken back as its undo mark does
    void set_printer_extruders_count(int count);
    void undo_printer_extruders_count();
    // An extruder row's nozzle selector: a pick of the list's row `row` as the list's click makes it (the selection
    // set and its wxEVT_COMBOBOX sent through the selector). Nothing happens for an extruder without a row or a row
    // past the list
    void pick_nozzle(size_t extruder, int row);
    // The build plate row's selector: a pick of the list's row `row` as the list's click makes it (the selection set
    // and its wxEVT_COMBOBOX sent through the selector). Nothing happens for a row past the list
    void pick_bed_type(int row);
    // The Printer panel's "Single Extruder Multi Material" checkbox set as its click sets it, the question included
    void set_printer_semm(bool on);
    // Tabbed view: shows the tab at `index` (0 Objects, 1 Print, 2 Filament, 3 Printer)
    void select_sidebar_tab(int index);

    ObjectManipulation *obj_manipul() const { return m_object_manipulation; }
    ObjectSettings *obj_settings() const { return m_object_settings; }
    ObjectLayers *obj_layers() const { return m_object_layers; }

    // Preset management
    void update_presets(Preset::Type preset_type);
    void update_all_preset_comboboxes();
    void update_printer_presets_combobox();
    void update_all_filament_comboboxes();

    // Extruder/filament management
    void set_extruders_count(size_t count);
    // The extruder count may have changed: everything that follows it is updated from here
    void extruders_count_changed(size_t count);
    // The plater's extruder colours changed (an extruder or a filament colour): the object list's
    // extruder column and the Printer panel's extruder selector follow
    void update_extruder_colors();

    // UI state
    void collapse(bool collapse);

    // Public member for direct access compatibility with old Sidebar
    bool is_collapsed{false};

    void show_sliced_info_sizer(bool show);
    void show_btns_sizer(bool show);

    // When object settings are shown, minimize ObjectList to save space
    void set_object_settings_mode(bool settings_visible);
    void update_sliced_info_sizer();

    // Compatibility methods (may return nullptr if not applicable)
    ConfigOptionsGroup *og_freq_chng_params();
    wxButton *get_wiping_dialog_button();

    // Buttons - single export
    void enable_buttons(bool enable);
    bool show_reslice(bool show);
    bool show_export(bool show);
    bool show_send(bool show);
    bool show_export_removable(bool show);
    bool show_connect(bool show);
    void set_btn_label(ActionButtonType type, const wxString &label);

    // Buttons - bulk export
    bool show_export_all(bool show);
    bool show_connect_all(bool show);
    bool show_export_removable_all(bool show);
    void enable_bulk_buttons(bool enable);

    // Autoslicing mode
    void switch_to_autoslicing_mode();
    void switch_from_autoslicing_mode();

    // Mode (Simple/Advanced/Expert)
    void update_mode();
    void update_ui_from_settings();

    // Tabbed/unified sidebar mode
    void SetTabbedMode(bool tabbed);

    // Scaling
    void msw_rescale();
    void sys_color_changed();

    // Fixed default expanded state for each section
    void LoadSectionStates();

    // Rebuild settings panels (call when sidebar visibility settings change)
    void rebuild_settings_panels();

    // Update sidebar visibility without rebuilding (show/hide rows, groups, sections in-place)
    void update_sidebar_visibility();

    // Refresh the sidebar settings panel for the given preset type (Tab -> Sidebar sync)
    void refresh_settings_panel(Preset::Type type, bool reset_original_values = false);

    // Runs the toggle pass of the three settings panels again, so that each merges the fields an open
    // calibration test controls or releases the ones it merged
    void refresh_settings_toggles();

    // Section access
    CollapsibleSection *GetPrinterSection() { return m_printer_section; }
    CollapsibleSection *GetFilamentSection() { return m_filament_section; }
    CollapsibleSection *GetProcessSection() { return m_process_section; }
    CollapsibleSection *GetObjectsSection() { return m_objects_section; }

    // Bind click handlers on container panels to commit field changes when clicking dead space
    // Call this on newly created content panels to enable the behavior
    void BindDeadSpaceHandlers(wxWindow *root);

    // Refresh the extruder rows (nozzle selectors, filament combos) and the accordion panel
    void refresh_printer_nozzles()
    {
        UpdatePrinterFilamentCombos();
        if (m_printer_settings_panel)
            m_printer_settings_panel->RefreshFromConfig();
        // The overhang speed curves read the installed nozzle's diameter and high-flow flag
        update_overhang_curve();
    }
    // The Print panel's Tuned for nozzle line rereads the pin, after the Print tab wrote it
    void update_tuned_nozzle_row()
    {
        if (m_process_content != nullptr && m_process_content->settings_panel() != nullptr)
            m_process_content->settings_panel()->UpdateTunedNozzleRow();
    }
    // The Print panel's overhang speed curve graph rereads the edited filament and printer, after a change to one
    void update_overhang_curve()
    {
        if (m_process_content != nullptr && m_process_content->settings_panel() != nullptr)
            m_process_content->settings_panel()->UpdateOverhangCurve();
    }

    // Sets the build plate row from the edited printer config: the selector, the lock against the system preset's
    // installed plate, and the undo arrow while the build plates editor has a change to take back
    void update_bed_type_row();

    // Sets every extruder row's nozzle selector from the edited printer config: the printer's nozzles as its list, the
    // installed nozzle as normalization resolves it selected, its diameter as the face and its description as tooltip.
    // The row's lock compares the installed nozzle with the system preset's, and its undo arrow shows while the nozzle
    // editor has a change to take back.
    void update_nozzle_rows();

#ifdef _WIN32
protected:
    // A freeze holds the sidebar's children still and leaves its own window as it is, so the 3D canvas it floats
    // over keeps drawing around it
    void DoFreeze() override;
    void DoThaw() override;
#endif

private:
    void BuildUI();
    void CreatePrinterSection();
    void CreateFilamentSection();
    void CreateProcessSection();
    void CreateObjectsSection();

    void CreateInfoSections();

    void OnSectionExpandChanged(const wxString &section_name, bool expanded);
    void ApplyTabVisibility();

    // Preset combo selection handler
    void on_select_preset(wxCommandEvent &evt);

    // Filament combo management
    void init_filament_combo(PlaterPresetComboBox **combo, int extr_idx);
    void remove_unused_filament_combos(size_t current_count);

    // Printer section filament combos (for quick extruder filament selection)
    void UpdatePrinterFilamentCombos();
    // The viewport's height (every row, or MAX_VISIBLE_EXTRUDER_ROWS while collapsed) and the chevrons
    void UpdateExtruderRowsView();
    void ToggleExtruderRows();
    void init_printer_filament_combo(PlaterPresetComboBox **combo, int extr_idx);

    // The Filament section follows the extruder whose filament the Filament tab edits: its dropdown and its
    // extruder selector. Does nothing while the Filament tab does not exist
    void sync_filament_section();
    // Enables every Rename pencil that can act on its preset and disables the others. Does nothing while
    // the Filament tab does not exist
    void update_rename_buttons();

    // Bottom button bar
    void CreateButtonBar();
    void OnViewModeToggle(wxCommandEvent &evt);
    void OnEditModeToggle(wxCommandEvent &evt);

    Plater *m_plater;

    // Main layout
    wxScrolledWindow *m_scrolled_panel;
    wxBoxSizer *m_main_sizer;
    SidebarTabBar *m_tab_bar{nullptr};
    bool m_tabbed_mode{true};

    // Collapsible sections
    CollapsibleSection *m_printer_section;
    CollapsibleSection *m_filament_section;
    CollapsibleSection *m_process_section;
    CollapsibleSection *m_objects_section;

    // Compact labels shown on Objects tab in tabbed mode (hidden in unified mode)
    wxStaticText *m_print_pinned_label{nullptr};
    wxStaticText *m_printer_pinned_label{nullptr};
    wxStaticText *m_nozzle_pinned_label{nullptr};
    wxStaticText *m_nozzle_unified_label{nullptr}; // Non-bold label above the nozzle/filament rows
    // The rows' collapse chevrons beside each label, shown above MAX_VISIBLE_EXTRUDER_ROWS extruders
    wxStaticBitmap *m_nozzle_pinned_chevron{nullptr};
    wxStaticBitmap *m_nozzle_unified_chevron{nullptr};

    // Section contents
    wxPanel *m_printer_content;
    PrinterSettingsPanel *m_printer_settings_panel;
    wxPanel *m_filament_content;
    FilamentSettingsPanel *m_filament_settings_panel;
    ProcessSection *m_process_content;
    wxPanel *m_objects_content;

    // Preset combos
    PlaterPresetComboBox *m_combo_printer;

    // Printer section nozzle selectors and filament combos (for quick extruder settings), one
    // row per extruder in a viewport that shows every row, or MAX_VISIBLE_EXTRUDER_ROWS of them and
    // scrolls while collapsed
    static constexpr size_t MAX_VISIBLE_EXTRUDER_ROWS = 3;
    ScrollablePanel *m_extruder_rows{nullptr};
    wxBoxSizer *m_extruder_rows_sizer{nullptr};
    bool m_extruder_rows_expanded{false};
    std::vector<wxBoxSizer *> m_printer_nozzle_row_sizers;
    std::vector<RowIcons *> m_printer_nozzle_icons;
    std::vector<wxStaticText *> m_printer_nozzle_numbers;
    // Each row's nozzle selector, showing the installed nozzle's diameter between the editor's gear and the arrow of
    // the printer's nozzle list, and the guard that keeps a refresh from running inside another
    std::vector<::ComboBox *> m_printer_nozzle_selectors;
    bool m_nozzle_rows_updating{false};
    std::vector<PlaterPresetComboBox *> m_printer_filament_combos;
    std::vector<ScalableButton *> m_printer_filament_save_buttons;
    // Each row's Rename pencil, left of its Save icon
    std::vector<ScalableButton *> m_printer_filament_rename_buttons;
    wxBoxSizer *m_printer_filament_sizer{nullptr};
    // The installed build plate row under the nozzle rows: its marks, label and build plate selector, its save button,
    // and the guard that keeps a refresh from running inside another
    RowIcons *m_bed_type_icons{nullptr};
    wxStaticText *m_bed_type_label{nullptr};
    ::ComboBox *m_bed_type_combo{nullptr};
    ScalableButton *m_bed_type_save_button{nullptr};
    bool m_bed_type_updating{false};
    PlaterPresetComboBox *m_combo_print;
    std::vector<PlaterPresetComboBox *> m_combos_filament;
    wxBoxSizer *m_filaments_sizer;

    // Save buttons for preset sections
    ScalableButton *m_btn_save_printer;
    ScalableButton *m_btn_edit_physical_printer;
    ScalableButton *m_btn_save_filament;
    ScalableButton *m_btn_save_print;
    // Rename pencils, left of each section's Save icon
    ScalableButton *m_btn_rename_print{nullptr};
    ScalableButton *m_btn_rename_printer{nullptr};
    ScalableButton *m_btn_rename_filament{nullptr};
    // The Filament section's extruder selector, on its own row above the dropdown; hidden with one filament slot
    BitmapComboBox *m_filament_extruder_selector{nullptr};

    // Object components (reusing existing implementations)
    ObjectList *m_object_list;
    ObjectManipulation *m_object_manipulation;
    ObjectSettings *m_object_settings;
    ObjectLayers *m_object_layers;

    // Info display
    SlicedInfo *m_sliced_info;

    // Bottom button bar (pinned below the scroll area, shared by both views)
    wxPanel *m_buttons_panel{nullptr};
    ::SwitchButton *m_view_mode_switch{nullptr}; // Accordion / Tabbed view toggle
    ::SwitchButton *m_edit_mode_switch{nullptr}; // Pinned Settings / Edit Visibility toggle
    ScalableButton *m_btn_reslice;
    ScalableButton *m_btn_export_gcode;
    ScalableButton *m_btn_send_gcode;
    ScalableButton *m_btn_connect_gcode;
    ScalableButton *m_btn_export_gcode_removable;

    // State

    // Section state persistence
    std::map<wxString, bool> m_section_states;
};

// The sidebar's theming pass over a widget tree: every label, panel, box, icon, checkbox and
// input takes the sidebar's colours for the current theme. The panels under the object list run
// it over their content after building it and on a theme change.
void ApplySidebarTheme(wxWindow *root);

// The text a numeric field of the sidebar or the override panel shows: the number as the Settings
// pages format it (double_to_string), with the language's decimal separator. A serialized value
// keeps its trailing "%"; a list of several values, "nil" and text that is not one number are
// shown as stored.
wxString numeric_field_text(double value);
wxString numeric_field_text(const std::string &serialized);

// The serialized form of a numeric field's text, either decimal separator accepted as on the
// Settings pages. A field still showing the stored value (current, serialized) gives it back, so
// the digits the field does not show are kept; the text of a list of several values is kept.
std::string numeric_field_value(const wxString &text, const std::string &current);

// numeric_field_value for a field of option def, with a typed number stored as the field shows it:
// text that differs from the display of current has every number rounded to the decimals the field
// shows (shown_number), a percent sign kept; an item of a list equal to the stored item, "nil", an
// integer option's text and text that is not a number are kept as they are.
std::string typed_numeric_field_value(const ConfigOptionDef *def, const wxString &text, const std::string &current);

// Commit a filament color straight into the named filament preset, from any of the color pickers
// (sidebar swatch, sidebar filament panel, filament settings tab). The saved baseline and, when
// the preset is open in the edit slot, the working copy receive the same value, and user presets
// are written to disk immediately. A color change therefore never creates an unsaved-changes
// state, and pending edits of other options keep their dirty state untouched.
void commit_filament_color_to_preset(std::string preset_name, std::string color_hex);

} // namespace DSKY
