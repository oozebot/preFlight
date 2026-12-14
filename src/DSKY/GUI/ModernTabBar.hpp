///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <wx/panel.h>
#include <wx/timer.h>
#include <wx/weakref.h>
#include <chrono>
#include <vector>
#include <functional>
#include <memory>

#include "PrinterConnectionChecker.hpp"

namespace Luminary
{
class DynamicPrintConfig;
} // namespace Luminary

namespace DSKY
{
using namespace Luminary;

class MainFrame;
class CustomMenu;

class ModernTabBar : public wxPanel
{
public:
    ModernTabBar(wxWindow *parent);
    ~ModernTabBar() override;

    // Tab types
    enum TabType
    {
        TAB_PREPARE = 0,
        TAB_PREVIEW,
        TAB_PRINT_SETTINGS,
        TAB_FILAMENTS,
        TAB_PRINTERS,
        TAB_PRINTER_WEBVIEW, // Dynamic printer interface tab
        TAB_COUNT
    };

    // Add a button/tab
    void AddButton(TabType type, const wxString &label, std::function<void()> callback);

    // Add Settings dropdown button (replaces individual Print Settings, Filaments, Printers buttons)
    void AddSettingsDropdownButton(std::function<void(TabType)> callback);

    // Select a tab programmatically
    void SelectTab(TabType type);

    // Enable/disable tabs
    void EnableTab(TabType type, bool enable = true);

    // Check if a tab is selected
    bool IsSelected(TabType type) const { return m_selected_tab == type; }

    void AddSliceButton(std::function<void()> slice_callback, std::function<void()> export_callback);
    void UpdateSliceButtonState(bool has_sliced_object);
    void HideSliceButton();
    void ShowSliceButton();

    void UpdateSliceButtonVisibility();  // Updates visibility based on current tab
    void EnableSliceButton(bool enable); // Enable/disable based on platter contents
    bool IsPrinterConnected() const;     // Check if physical printer with print_host is configured

    // Report which export destinations are available, so the right-click menus can mirror them. The Export
    // button's own list (ExportActions) starts from these and applies the button's preference.
    bool CanSendToPrinter() const
    {
        return IsPrinterConnected() && m_connection_state == PrinterConnectionChecker::State::Online;
    }
    bool CanExportToScript() const { return m_show_export_script; }
    bool HasSlicedObject() const { return m_has_sliced_object; }
    bool IsSliceButtonEnabled() const { return m_slice_button_enabled; }
    // The tooltip the Slice button sets for its state as it is now, from the export actions as last read; empty
    // where it sets none.
    wxString SliceButtonToolTip() const;
    // The tooltip the Slice button's control holds now; empty where it holds none.
    wxString SliceButtonHeldToolTip() const;
    // Run the slice-button's slice action (used by the editor right-click "Slice Platter" item).
    void TriggerSlice()
    {
        if (m_slice_callback)
            m_slice_callback();
    }
    void SetSendToPrinterCallback(std::function<void()> callback);  // Set callback for Send to Printer
    void SetExportToScriptCallback(std::function<void()> callback); // Set callback for Export to Script
    void RefreshPrinterConnectionState(); // Re-evaluate printer connection and update dropdown
    void RefreshExportScriptState();      // Re-evaluate export script availability

    // Printer webview tab methods
    void ShowPrinterWebViewTab(const wxString &printerName, std::function<void()> callback);
    void SetPrinterWebViewName(const wxString &printerName); // Relabel the existing tab for a newly selected printer
    void HidePrinterWebViewTab();
    void UpdatePrinterConnectionState(PrinterConnectionChecker::State state);
    bool HasPrinterWebViewTab() const { return m_printer_webview_btn != nullptr; }
    void SelectPrinterWebViewTab();
    void SetPrinterConfig(const DynamicPrintConfig *config);

    void sys_color_changed();
    void msw_rescale();

private:
    struct TabButton
    {
        wxPanel *button;
        TabType type;
        std::function<void()> callback;
        bool enabled;
    };

    void OnButtonClick(TabType type);
    void UpdateButtonStyles();
    wxPanel *CreateStyledButton(const wxString &label);
    void FitPrinterWebViewButton(); // Size the printer tab to its name, never narrower than a standard tab

    void UpdateColors();

    std::vector<TabButton> m_tabs;
    TabType m_selected_tab{TAB_PREPARE};

    wxPanel *m_slice_button{nullptr};
    std::function<void()> m_slice_callback;
    std::function<void()> m_export_callback;
    std::function<void()> m_send_to_printer_callback;
    std::function<void()> m_export_to_script_callback;
    bool m_has_sliced_object{false};
    bool m_slice_button_pressed{false};
    bool m_slice_button_enabled{true};
    bool m_show_export_script{false}; // Whether Export to Script option is available

    // What the Export button offers, in menu order. One action: the button is labelled with it and runs it on a
    // click. Two or more: the button opens the export menu.
    enum class ExportAction
    {
        SaveLocally,
        SendToPrinter,
        ExportToScript
    };
    std::vector<ExportAction> ExportActions() const; // The one source: slice state, printer, script, preferences
    bool UpdateExportActions();                      // Re-reads ExportActions() and the label; true when changed
    bool ShowsExportMenu() const { return m_export_actions.size() >= 2; }
    bool ExportButtonSaveLocallyEnabled() const;
    wxString SliceButtonLabel() const;
    void UpdateSliceButtonToolTip();
    static wxString ExportActionLabel(ExportAction action);
    std::function<void()> ExportActionCallback(ExportAction action) const;
    std::vector<ExportAction> m_export_actions; // ExportActions() as last read by UpdateExportActions()

    // The slice button's export menu, opened by a click or, with export_menu_on_hover, by resting the pointer on it
    void ShowExportMenu(bool opened_by_hover);
    bool ExportMenuOnHoverEnabled() const;
    void StartExportMenuHover();
    void OnExportMenuHoverTimer();
    void OnExportMenuWatchTimer();
    void FinishExportMenuWatch();
    // The watch of a shown export menu: one OnExportMenuWatchTimer() tick every EXPORT_MENU_WATCH_INTERVAL_MS
    void StartExportMenuWatch();
    void StopExportMenuWatch();
    bool ExportMenuWatchRunning() const;
    bool SlicePressTogglesExportMenu(const wxMouseEvent &event);
    long m_slice_button_press_stamp{0}; // Time stamp of the slice button's last press, to drop its repeat
    bool PointerOnSliceButton() const;
    const char *ExportMenuHoverSuppressReason() const;

    wxTimer m_export_menu_hover_timer; // One shot: the hover delay before the menu opens
#ifdef __WXGTK__
    // A GLib timeout, not a wxTimer: every wxTimer tick on GTK starts wx's idle processing over every window, while
    // a tick that only reads the pointer starts none. 0 while no watch runs.
    unsigned int m_export_menu_watch_source{0};
    // The GLib callback: one watch tick for the tab bar it was given; returns whether the watch goes on
    static int ExportMenuWatchSource(void *bar);
#else
    wxTimer m_export_menu_watch_timer; // Repeating while a menu opened with the preference on is shown
#endif
    std::weak_ptr<CustomMenu> m_export_menu;   // The watched menu; the menu owns itself until dismissed
    bool m_export_menu_by_hover{false};        // The watched menu was opened by hover, so it closes on leave
    bool m_export_menu_hover_armed{true};      // The pointer has been off the button since a menu last opened
    bool m_export_menu_pointer_outside{false}; // The pointer is outside both the button and the hover menu
    std::chrono::steady_clock::time_point m_export_menu_outside_since{};

    // Escape closes an open export menu: the popup never takes the keyboard on Windows, so the key reaches the
    // top-level window, whose char hook this is
    void OnTopLevelCharHook(wxKeyEvent &evt);
    std::weak_ptr<CustomMenu> m_export_menu_shown; // Every menu ShowExportMenu showed, watched or not
    wxWeakRef<wxWindow> m_char_hook_window;        // The top-level window the char hook is bound on

    wxColour m_color_bg_normal;
    wxColour m_color_bg_hover;
    wxColour m_color_bg_selected;
    wxColour m_color_text_normal;
    wxColour m_color_text_selected;
    wxColour m_color_text_disabled;
    wxColour m_color_border;

    // Settings dropdown button (shown when collapsed)
    wxPanel *m_settings_dropdown_btn{nullptr};
    std::function<void(TabType)> m_settings_callback;

    // Individual settings buttons (shown when expanded)
    wxPanel *m_print_settings_btn{nullptr};
    wxPanel *m_filament_settings_btn{nullptr};
    wxPanel *m_printer_settings_btn{nullptr};
    wxPanel *m_search_btn{nullptr};
    bool m_settings_expanded{false};

    void UpdateSettingsLayout(bool force = false);

    // Printer webview tab members
    wxPanel *m_printer_webview_btn{nullptr};
    std::unique_ptr<PrinterConnectionChecker> m_connection_checker;
    PrinterConnectionChecker::State m_connection_state{PrinterConnectionChecker::State::Unknown};
    wxString m_printer_webview_name;
    std::function<void()> m_printer_webview_callback;
    int m_printer_webview_sizer_index{-1}; // Index in sizer for insertion/removal
};

} // namespace DSKY
