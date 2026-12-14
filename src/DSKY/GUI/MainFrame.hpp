///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2018 - 2023 Oleksandra Iushchenko @YuSanka, Vojtěch Bubník @bubnikv, David Kocík @kocikdav, Enrico Turri @enricoturri1966, Lukáš Matěna @lukasmatena, Tomáš Mészáros @tamasmeszaros, Vojtěch Král @vojtechkral
///|/ Copyright (c) 2019 John Drake @foxox
///|/
///|/ Copyright (c) Prusa Research 2016 - 2019 Vojtěch Bubník @bubnikv, Vojtěch Král @vojtechkral, Oleksandra Iushchenko @YuSanka, Tomáš Mészáros @tamasmeszaros, Enrico Turri @enricoturri1966
///|/ Copyright (c) Slic3r 2014 - 2016 Alessandro Ranellucci @alranel
///|/ Copyright (c) 2014 Mark Hindess
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include "luminary/config/catalog/PrintConfig.hpp"

#include <wx/frame.h>
#include <wx/settings.h>
#include <wx/string.h>
#include <wx/filehistory.h>
#ifdef __APPLE__
#include <wx/taskbar.h>
#endif // __APPLE__

#include <string>
#include <map>
#include <chrono>

#include "GUI_Utils.hpp"
#include "Event.hpp"
#include "UnsavedChangesDialog.hpp"
#include "Search.hpp"

#include "TopBarMenus.hpp"
#include "Widgets/CustomMenuBar.hpp"

class TopBar;
class wxProgressDialog;

namespace Luminary
{
// An entry of the Calibration menu, defined in calibration/CalibrationWindowModel.hpp
struct CalibrationMenuEntry;
} // namespace Luminary

namespace DSKY
{
using namespace Luminary;

class Tab;
class PrintHostQueueDialog;
class Plater;
class MainFrame;
class ModernTabBar;
class PreferencesDialog;
class GalleryDialog;
class PrinterWebViewPanel;

enum QuickSlice
{
    qsUndef = 0,
    qsReslice = 1,
    qsSaveAs = 2,
    qsExportSVG = 4,
    qsExportPNG = 8
};

struct PresetTab
{
    std::string name;
    Tab *panel;
    PrinterTechnology technology;
};

// ----------------------------------------------------------------------------
// SettingsDialog
// ----------------------------------------------------------------------------

class SettingsDialog : public DPIFrame //DPIDialog
{
    TopBar *m_tabpanel{nullptr};
    MainFrame *m_main_frame{nullptr};
    wxMenuBar *m_menubar{nullptr};

public:
    SettingsDialog(MainFrame *mainframe);
    ~SettingsDialog() = default;
    void set_tabpanel(TopBar *tabpanel) { m_tabpanel = tabpanel; }
    wxMenuBar *menubar() { return m_menubar; }

protected:
    void on_dpi_changed(const wxRect &suggested_rect) override;
};

class MainFrame : public DPIFrame
{
    bool m_loaded{false};

    wxString m_qs_last_input_file = wxEmptyString;
    wxString m_qs_last_output_file = wxEmptyString;
    wxString m_last_config = wxEmptyString;
    wxMenuBar *m_menubar{nullptr};
    CustomMenuBar *m_customMenuBar{nullptr};
    TopBarMenus m_bar_menus;

    wxMenuItem *m_menu_item_reslice_now{nullptr};
    wxMenuItem *m_menu_item_reload{nullptr};
    wxSizer *m_main_sizer{nullptr};

    // The Calibration menu as it was built at the start: its entries, each entry's item and the menu itself
    std::vector<Luminary::CalibrationMenuEntry> m_calibration_menu;
    std::vector<wxMenuItem *> m_calibration_menu_items;
    wxMenu *m_calibration_menu_root{nullptr};
    wxMenu *create_calibration_menu();

    size_t m_last_selected_tab;
    Search::OptionsSearcher m_searcher;

    std::string get_base_name(const wxString &full_name, const char *extension = nullptr) const;
    std::string get_dir_name(const wxString &full_name) const;

    void on_presets_changed(SimpleEvent &);

    bool can_export_model() const;
    bool can_export_toolpaths() const;
    bool can_export_supports() const;
    bool can_export_gcode() const;
    bool can_send_gcode() const;
    bool can_export_gcode_sd() const;
    bool can_eject() const;
    bool can_slice() const;
    bool can_change_view() const;
    bool can_select() const;
    bool can_deselect() const;
    bool can_delete() const;
    bool can_delete_all() const;
    bool can_reslice() const;

    void add_connect_webview_tab();
    void remove_connect_webview_tab();
    void on_tab_change_rename_reload_item(int new_tab);
    bool reload_item_condition_cb();
    void reload_item_function_cb();
    // MenuBar items changeable in respect to printer technology
    enum MenuItems
    {
        miExport = 0, // Export G-code
        miSend,       // Send G-code
    };

    // vector of a MenuBar items changeable in respect to printer technology
    std::vector<wxMenuItem *> m_changeable_menu_items;

    wxFileHistory m_recent_projects;

    enum class ESettingsLayout
    {
        Unknown,
        Old,
        Dlg,
        GCodeViewer
    };

    ESettingsLayout m_layout{ESettingsLayout::Unknown};

protected:
    virtual void on_dpi_changed(const wxRect &suggested_rect) override;
    virtual void on_sys_color_changed() override;

public:
    MainFrame(const int font_point_size);
    // Defined where the Calibration menu's entry is a complete type
    ~MainFrame();

    void update_layout();
    void update_mode_markers();

    // Called when closing the application and when switching the application language.
    void shutdown();

    Plater *plater() { return m_plater; }
    GalleryDialog *gallery_dialog();

    void update_title();

    void set_callbacks_for_topbar_menus();
    void update_topbars();
    void init_tabpanel();
    void create_preset_tabs();
    void add_created_tab(Tab *panel, const std::string &bmp_name = "");
    bool is_active_and_shown_tab(Tab *tab);
    // Register Win32 RawInput callbacks (3DConnexion) and removable media insert / remove callbacks.
    // Called from wxEVT_ACTIVATE, as wxEVT_CREATE was not reliable (bug in wxWidgets?).
    void register_win32_callbacks();
    void init_menubar_as_editor();
    void init_menubar_as_gcodeviewer();
    void update_menubar();
#ifdef PREFLIGHT_TEST_HOOKS
    // The Calibration menu as the frame built it, for the calibration test hook, as the fields of one JSON line.
    // entries: each with its label, what the drawn menu shows of it (on the Mac wxMenuItem::GetLabelText of the
    // label), its file, id, the number of its object in the test's submenu, version, and whether it failed with its
    // code; then its family's text and label, the submenu of its test's objects by the test's id and its label, its
    // place as three numbers (its place among the items that are not separators of the Calibration menu, of the
    // submenu there and of the submenu inside that one, -1 past its own depth), and drawn_path, the submenus' items it
    // stands under as the menu shows them, outermost first. separators: one number for each separator of the menu
    // itself, the count of the menu's items that are not separators in front of it. separators_inside: the separators
    // inside its submenus at every depth together.
    std::string calibration_menu_probe() const;
    // The drawn menus for the drawn menu trace, as the fields of one JSON line: frame, the frame's rectangle; screen,
    // the client area of the display it stands on; open, the test the plate holds as its id, # and its object's number,
    // empty for none; bar, the drawn menu bar's entries from the left, each with its label as drawn and its rectangle;
    // menus, the bar's shown menu and its open submenus, outermost first, each with its rectangle, marked (the place in
    // items of the item it marks, or -1) and items (every item that is no separator, with its label as drawn, its
    // rectangle and whether it opens a submenu). Every rectangle is [left, top, width, height] in screen pixels.
    std::string drawn_menu_probe() const;
    // The command of the entry of that file name, sent to its menu and the frame. True where the menu holds the item,
    // it is enabled after its menu's UpdateUI and its command was sent; false with nothing sent, also for an empty
    // name. True says the command was sent, not what it opened.
    bool calibration_menu_run(const std::string &file_name);
#endif
    // Open item in menu by menu and item name (in actual language)
    void open_menubar_item(const wxString &menu_name, const wxString &item_name);
    void update_ui_from_settings();
    bool is_loaded() const { return m_loaded; }
    bool is_last_input_file() const { return !m_qs_last_input_file.IsEmpty(); }
    bool is_dlg_layout() const { return m_layout == ESettingsLayout::Dlg; }

    void reslice_now();
    void repair_stl();
    void export_config();
    // Query user for the config file and open it.
    void load_config_file();
    // Open a config file. Return true if loaded.
    bool load_config_file(const std::string &path);
    void export_configbundle(bool export_physical_printers = false);
    void load_configbundle(wxString file = wxEmptyString);
    void load_config(const DynamicPrintConfig &config);
    void update_search_lines(const std::string search_line);
    // Select tab in m_tabpanel
    // When tab == -1, will be selected last selected tab
    void select_tab(Tab *tab);
    void select_tab(size_t tab = size_t(-1));
    void select_view(const std::string &direction);
    // Propagate changed configuration from the Tab to the Plater and save changes to the AppConfig
    void on_config_changed(DynamicPrintConfig *cfg) const;

    // Public beside the two save predicates: the calibration test hook's probe reads all three
    bool can_start_new_project() const;
    bool can_save() const;
    bool can_save_as() const;
    void save_project();
    bool save_project_as(const wxString &filename = wxString());

    void add_to_recent_projects(const wxString &filename);
    // Re-snapshot the themed File menu so its Recent Projects submenu matches the wxFileHistory
    // (the CustomMenuBar caches the menu and does not observe the history reordering itself).
    void refresh_recent_projects_menu();
    void technology_changed();

    void on_account_login(const std::string &token);
    void on_account_will_refresh();
    void on_account_did_refresh(const std::string &token);
    void on_account_logout();
    void show_connect_tab(const wxString &url);
    // void    show_printables_tab(const std::string& url);

    // void    add_printables_webview_tab();
    // void    remove_printables_webview_tab();

    void show_printer_webview_tab(DynamicPrintConfig *dpc);

    void add_printer_webview_tab(const wxString &url);
    void remove_printer_webview_tab();
    bool get_printer_webview_tab_added() const { return m_printer_webview_tab_added; }
    void set_printer_webview_api_key(const std::string &key);
    void set_printer_webview_credentials(const std::string &usr, const std::string &psk);
    bool is_any_webview_selected();
    void reload_selected_webview();
    void show_printer_webview_content();
    void hide_printer_webview_content();
    // The embedded view's content process died: reload once, and on a second death within a minute
    // tear the panel down so the printer tab opens the system browser from then on
    void on_printer_webview_terminated(const std::string &reason);
    // False when the browser preference is on or the embedded view failed this session
    bool printer_webview_embed_wanted() const;

    void refresh_account_menu(bool avatar = false);

    PrintHostQueueDialog *printhost_queue_dlg() { return m_printhost_queue_dlg; }

    ModernTabBar *m_modern_tabbar{nullptr};

    Plater *m_plater{nullptr};
    wxPanel *m_content_panel{nullptr};
    TopBar *m_tmp_top_bar{nullptr};
    TopBar *m_tabpanel{nullptr};
    SettingsDialog m_settings_dialog;
    DiffPresetDialog diff_dialog;
    wxWindow *m_plater_page{nullptr};
    //    wxProgressDialog*     m_progress_dialog { nullptr };
    PreferencesDialog *preferences_dialog{nullptr};
    PrintHostQueueDialog *m_printhost_queue_dlg;
    GalleryDialog *m_gallery_dialog{nullptr};
    PrinterWebViewPanel *m_printer_webview_panel{nullptr};
    bool m_printer_webview_tab_added{false};
    wxString m_printer_url; // Stored URL for external browser fallback when webview is unavailable
    // The selected physical printer's config with its stored password filled in, for the web view's
    // login and the connection check; the printer's own config keeps "stored"
    DynamicPrintConfig m_printer_webview_config;
    // The embedded view's content process died twice in a minute: the tab opens the system browser
    // for the rest of the session
    bool m_printer_webview_embed_failed{false};
    std::chrono::steady_clock::time_point m_printer_webview_last_termination{};
    // The mode the tab was last built for; a settings change to the other mode rebuilds it
    bool m_printer_webview_built_for_embed{false};

#ifdef __APPLE__
    std::unique_ptr<wxTaskBarIcon> m_taskbar_icon;
#endif // __APPLE__

#ifdef _WIN32
    WXLRESULT MSWWindowProc(WXUINT message, WXWPARAM wParam, WXLPARAM lParam) override;

    void *m_hDeviceNotify{nullptr};
    uint32_t m_ulSHChangeNotifyRegister{0};
    static constexpr int WM_USER_MEDIACHANGED{
        0x7FFF}; // WM_USER from 0x0400 to 0x7FFF, picking the last one to not interfere with wxWidgets allocation
#endif           // _WIN32
};

} // namespace DSKY
