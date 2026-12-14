///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2018 - 2023 Vojtěch Bubník @bubnikv, Oleksandra Iushchenko @YuSanka, Tomáš Mészáros @tamasmeszaros, David Kocík @kocikdav, Lukáš Matěna @lukasmatena, Enrico Turri @enricoturri1966, Filip Sykala @Jony01, Lukáš Hejl @hejllukas, Vojtěch Král @vojtechkral
///|/ Copyright (c) 2021 Li Jiang
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#ifdef _WIN32
#define _MSW_DARK_MODE
#endif

#include <memory>
#include <string>
#include "ImGuiWrapper.hpp"
#include "ConfigWizard.hpp"
#include "OpenGLManager.hpp"
#include "luminary/presets/preset/Preset.hpp"
#include "I18N.hpp"

#include <wx/app.h>
#include <wx/colour.h>
#include <wx/font.h>
#include <wx/string.h>
#include <wx/snglinst.h>

#include <mutex>
#include <stack>

#include "DSKY/Utils/TD1SSensor.hpp"

class wxMenuItem;
class wxMenuBar;
class wxTopLevelWindow;
class wxDataViewCtrl;
class wxBookCtrlBase;
class wxTimer;
class wxHyperlinkCtrlBase;
struct wxLanguageInfo;

namespace Luminary
{
class AppConfig;
class PresetBundle;
class PresetUpdaterWrapper;
class ModelObject;
class PrintHostJobQueue;
class Model;
class AppUpdater;
struct BedType;
struct Nozzle;

namespace Search
{
class OptionsSearcher;
}
} // namespace Luminary

namespace DSKY
{
using namespace Luminary;

class RemovableDriveManager;
class OtherInstanceMessageHandler;
class MainFrame;
class Sidebar;
class ObjectManipulation;
class ObjectSettings;
class ObjectList;
class ObjectLayers;
class Plater;
class NotificationManager;
class Downloader;
struct GUI_InitParams;
class GalleryDialog;
class PresetArchiveDatabase;

enum FileType
{
    FT_STL,
    FT_OBJ,
    FT_OBJECT,
    FT_STEP,
    FT_AMF,
    FT_3MF,
    FT_GCODE,
    FT_MODEL,
    FT_PROJECT,
    FT_FONTS,
    FT_GALLERY,

    FT_INI,
    FT_SVG,

    FT_TEX,

    FT_ZIP,

    FT_SIZE,
};

extern wxString file_wildcards(FileType file_type, const std::string &custom_extension = {});

enum ConfigMenuIDs
{
    ConfigMenuWizard,
    ConfigMenuSnapshots,
    ConfigMenuTakeSnapshot,
    ConfigMenuUpdateConf,
    ConfigMenuUpdateApp,
    ConfigMenuDesktopIntegration,
    ConfigMenuPreferences,
    ConfigMenuModeSimple,
    ConfigMenuModeAdvanced,
    ConfigMenuModeExpert,
    ConfigMenuLanguage,
    ConfigMenuCnt
};

class Tab;
class ConfigWizard;

static wxString dots("…", wxConvUTF8);

// Does our wxWidgets version support markup?
// Fix for locale loading issue
#if wxUSE_MARKUP && wxCHECK_VERSION(3, 1, 1)
#define SUPPORTS_MARKUP
#endif

// A wrapper class to allow ignoring some known warnings
// and not bothering users with redundant messages.
// Fix for application initialization issue
class LogGui : public wxLogGui
{
protected:
    void DoLogText(const wxString &msg) override;
    void DoLogRecord(wxLogLevel level, const wxString &msg, const wxLogRecordInfo &info) override;

private:
    bool ignorred_message(const wxString &msg);
};

class GUI_App : public wxApp
{
public:
    enum class EAppMode : unsigned char
    {
        Editor,
        GCodeViewer
    };

private:
    bool m_initialized{false};
    bool m_post_initialized{false};
    bool m_app_conf_exists{false};
    bool m_last_app_conf_lower_version{false};
    EAppMode m_app_mode{EAppMode::Editor};
    bool m_is_recreating_gui{false};
    bool m_opengl_initialized{false};
    bool m_legacy_prepare_layout{false};

    wxColour m_color_label_modified;
    wxColour m_color_label_sys;
    wxColour m_color_label_default;
    wxColour m_color_window_default;
    //#ifdef _WIN32
    wxColour m_color_highlight_label_default;
    wxColour m_color_hovered_btn_label;
    wxColour m_color_default_btn_label;
    wxColour m_color_highlight_default;
    wxColour m_color_selected_btn_bg;
#ifdef _WIN32
    bool m_force_colors_update{false};
#endif
    std::vector<std::string> m_mode_palette;

    wxFont m_small_font;
    wxFont m_bold_font;
    wxFont m_normal_font;
    wxFont m_code_font;
    wxFont m_link_font;

    int m_em_unit; // width of a "m"-symbol in pixels for current system font
    // Note: for 100% Scale m_em_unit = 10 -> it's a good enough coefficient for a size setting of controls

    std::unique_ptr<wxLocale> m_wxLocale;
    // System language, from locales, owned by wxWidgets.
    const wxLanguageInfo *m_language_info_system = nullptr;
    // Best translation language, provided by Windows or OSX, owned by wxWidgets.
    const wxLanguageInfo *m_language_info_best = nullptr;

    OpenGLManager m_opengl_mgr;

    std::unique_ptr<RemovableDriveManager> m_removable_drive_manager;
    std::unique_ptr<ImGuiWrapper> m_imgui;
    std::unique_ptr<PrintHostJobQueue> m_printhost_job_queue;
    std::unique_ptr<OtherInstanceMessageHandler> m_other_instance_message_handler;
    std::unique_ptr<AppUpdater> m_app_updater;
    wxTimer *m_version_check_timer{nullptr}; // periodic version check (every 4 hours)
    std::string m_version_last_notified;     // prevents repeat notifications for same version
    bool m_startup_update_shown{false};      // first update-available check shows full dialog
    std::unique_ptr<wxSingleInstanceChecker> m_single_instance_checker;
    std::unique_ptr<Downloader> m_downloader;

    TD1SSensor m_td1s_sensor; // TD1S filament color/TD sensor monitor

    std::string m_instance_hash_string;
    size_t m_instance_hash_int;

    Search::OptionsSearcher *m_searcher{nullptr};
    LogGui *m_log_gui{nullptr};

#ifdef _WIN32
    // A restart asked for while the main frame closes: the new process starts once this one leaves its main loop
    bool m_relaunch_pending{false};
    std::vector<std::string> m_relaunch_arguments;
#endif

public:
    bool OnInit() override;
    int OnExit() override;
    bool initialized() const { return m_initialized; }
    // The command line a restart runs preFlight with: this session's data directory, log level, renderer and
    // OpenGL options, the G-code viewer mode and, with `with_project`, the current project if it is saved; files
    // named at launch are not opened again. The crash restart passes its recovery copy instead of the project.
    std::vector<std::string> restart_arguments(bool with_project = true) const;
    // Runs preFlight again in a new process, which a change of the canvas pixel format (MSAA) needs. On Windows the
    // main frame closes first, with its unsaved-changes prompts; a cancelled close keeps this session.
    void restart_application();

    explicit GUI_App(EAppMode mode = EAppMode::Editor);
    ~GUI_App() override;

    EAppMode get_app_mode() const { return m_app_mode; }
    bool is_editor() const { return m_app_mode == EAppMode::Editor; }
    bool is_gcode_viewer() const { return m_app_mode == EAppMode::GCodeViewer; }
    bool is_recreating_gui() const { return m_is_recreating_gui; }
    bool opengl_initialized() const { return m_opengl_initialized; }
    bool legacy_prepare_layout() const { return m_legacy_prepare_layout; }
    std::string logo_name() const { return is_editor() ? "preFlight" : "preFlight-gcodeviewer"; }

    Search::OptionsSearcher &searcher() noexcept { return *m_searcher; }
    void set_searcher(Search::OptionsSearcher *searcher) { m_searcher = searcher; }
    void check_and_update_searcher(ConfigOptionMode mode = comExpert);
    void jump_to_option(size_t selected);
    void jump_to_option(const std::string &opt_key, Preset::Type type, const std::wstring &category);
    // jump to option which is represented by composite key : "opt_key;tab_name"
    void jump_to_option(const std::string &composite_key);
    void update_search_lines();
    void show_search_dialog();

    // To be called after the GUI is fully built up.
    // Process command line parameters cached in this->init_params,
    // load configs, STLs etc.
    void post_init();
    // If formatted for github, plaintext with OpenGL extensions enclosed into <details>.
    // Otherwise HTML formatted for the system info dialog.
    static std::string get_gl_info(bool for_github);
    wxGLContext *init_glcontext(wxGLCanvas &canvas);
    bool init_opengl();

    static unsigned get_colour_approx_luma(const wxColour &colour);
    static bool dark_mode();
    const wxColour get_label_default_clr_system();
    const wxColour get_label_default_clr_modified();
    const std::vector<std::string> get_mode_default_palette();
    void init_ui_colours();
    void update_ui_colours_from_appconfig();
    void update_label_colours();
    // update color mode for window
    void UpdateDarkUI(wxWindow *window, bool highlited = false, bool just_font = false);
    // theme a hyperlink with the primary accent (instead of the default blue).
    // Note: only the owner-drawn wxGenericHyperlinkCtrl honors these colours; the native
    // MSW (SysLink) and GTK (GtkLinkButton) controls ignore them, so create links generic.
    void tint_hyperlink(wxHyperlinkCtrlBase *link);
    // update color mode for whole dialog including all children
    void UpdateDlgDarkUI(wxDialog *dlg, bool just_buttons_update = false);
    // update color mode for DataViewControl
    void UpdateDVCDarkUI(wxDataViewCtrl *dvc, bool highlited = false);
    // update color mode for panel including all static texts controls
    void UpdateAllStaticTextDarkUI(wxWindow *parent);
    void SetWindowVariantForButton(wxButton *btn);
    void init_fonts();
    void update_fonts(const MainFrame *main_frame = nullptr);
    void set_label_clr_modified(const wxColour &clr);
    void set_label_clr_sys(const wxColour &clr);

    const wxColour &get_label_clr_modified() { return m_color_label_modified; }
    const wxColour &get_label_clr_sys() { return m_color_label_sys; }
    const wxColour &get_label_clr_default() { return m_color_label_default; }
    const wxColour &get_window_default_clr() { return m_color_window_default; }

    const std::string get_html_bg_color(wxWindow *html_parent);

    const std::string &get_mode_btn_color(int mode_id);
    std::vector<wxColour> get_mode_palette();
    void set_mode_palette(const std::vector<wxColour> &palette);

    //#ifdef _WIN32
    const wxColour &get_label_highlight_clr() { return m_color_highlight_label_default; }
    const wxColour &get_highlight_default_clr() { return m_color_highlight_default; }
    const wxColour &get_color_hovered_btn_label() { return m_color_hovered_btn_label; }
    const wxColour &get_color_selected_btn_bg() { return m_color_selected_btn_bg; }
    void force_colors_update();
    //#endif

    const wxFont &small_font() { return m_small_font; }
    const wxFont &bold_font() { return m_bold_font; }
    const wxFont &normal_font() { return m_normal_font; }
    const wxFont &code_font() { return m_code_font; }
    const wxFont &link_font() { return m_link_font; }
    int em_unit() const { return m_em_unit; }
    bool suppress_round_corners() const;
    wxSize get_min_size(wxWindow *display_win) const;
    int get_max_font_pt_size();
    float toolbar_icon_scale(bool &is_custom) const;
    void set_auto_toolbar_icon_scale(float scale) const;
    void check_printer_presets();

    void recreate_GUI(const wxString &message);
    void system_info();
    void keyboard_shortcuts();
    // Whether the running release has release notes, read from the file at each call
    bool has_release_notes() const;
    // The running release's notes, from the Help menu
    void release_notes();
    void load_project(wxWindow *parent, wxString &input_file) const;
    void import_model(wxWindow *parent, wxArrayString &input_files) const;
    void import_zip(wxWindow *parent, wxString &input_file) const;
    void load_gcode(wxWindow *parent, wxString &input_file) const;

    static bool catch_error(std::function<void()> cb, const std::string &err);

    void persist_window_geometry(wxTopLevelWindow *window, bool default_maximized = false);
    void update_ui_from_settings();

    bool switch_language();
    bool load_language(wxString language, bool initial);

    Tab *get_tab(Preset::Type type);
    ConfigOptionMode get_mode();
    bool save_mode(const /*ConfigOptionMode*/ int mode);
    void update_mode();

    wxMenu *get_config_menu(MainFrame *main_frame);
    bool has_unsaved_preset_changes() const;
    bool has_current_preset_changes() const;
    void update_saved_preset_from_current_preset();
    std::vector<const PresetCollection *> get_active_preset_collections() const;
    bool check_and_save_current_preset_changes(const wxString &caption, const wxString &header,
                                               bool remember_choice = true,
                                               bool use_dont_save_insted_of_discard = false);
    void apply_keeped_preset_modifications();
    bool check_and_keep_current_preset_changes(const wxString &caption, const wxString &header, int action_buttons,
                                               bool *postponed_apply_of_keeped_changes = nullptr);
    bool can_load_project();
    bool check_print_host_queue();
    // Ends every running modal dialog (Cancel). Their loops return before the next event, so the main
    // frame, deleted after that, never deletes a dialog its caller still holds on the stack.
    void end_modal_dialogs();
    bool checked_tab(Tab *tab);
    void load_current_presets(bool check_printer_presets = true);
    // Whether the selected printer preset's bed types can be saved: it is the user's own profile. Otherwise
    // tells the user to save the printer as their own profile first and returns false.
    bool check_bed_types_editable();
    // Saves an edited build plate list and the installed plate into the selected printer preset: its file on disk
    // and both copies in memory, the same list and the same installed plate in each, so neither shows as a
    // modification. installed_name is the plate to install (its name after the edit; a name the list lacks installs
    // the first entry). Writes nothing when the list and the installed plate already match the edited copy.
    // Refuses on a system preset. A change records the edited copy's list and installed plate before it, for
    // undo_bed_types. Refreshes both selectors and the marks.
    void commit_bed_types(const std::vector<Luminary::BedType> &types, const std::string &installed_name);
    // Installs a plate as the editor's OK would: the entry with its name, else the plate appended to the list
    // (nothing when the list is full), recorded for undo_bed_types. The page line's lock installs the system
    // preset's plate through it.
    void install_bed_type(const Luminary::BedType &plate);
    // Whether the selected printer preset has a commit_bed_types change of this session to take back.
    bool can_undo_bed_types() const;
    // Takes back the selected printer preset's last commit_bed_types change of this session, applied as a commit
    // is: the list it replaced and the plate installed before it, into both copies and the file. Refuses on a
    // system preset.
    void undo_bed_types();
    // Whether the selected printer preset's nozzles can be saved: it is a printer profile of the user's, not the
    // built-in default placeholder. Otherwise tells the user to set up a printer profile first and returns false.
    bool check_nozzles_editable();
    // The one place the edited printer's nozzle list and installed nozzles agree: normalizes the edited copy, appends
    // to the saved copy the entries it lacks, and copies each extruder's identifier and hardened flag into the saved
    // copy where the saved copy has that extruder's diameter and high-flow flag, so neither copy shows as a
    // modification. Where the saved facts differ (a project's nozzle) the saved identity stays, so the profile never
    // pairs an identifier with other facts. Refreshes every nozzle selector.
    void sync_nozzle_list();
    // Saves an edited nozzle list and the installed nozzles into the selected printer preset: its file on disk and
    // both copies in memory, so neither shows as a modification. installed_after holds, per extruder, the index into
    // nozzles of the entry to install, or -1 to leave the extruder as it is. Writes nothing when the list and every
    // installed identity already match the edited copy. Refuses on a system preset. A change records the edited
    // copy's list and installed nozzles before it, for undo_nozzles.
    void commit_nozzles(const std::vector<Luminary::Nozzle> &nozzles, const std::vector<int> &installed_after);
    // Whether the selected printer preset has a commit_nozzles change of this session to take back.
    bool can_undo_nozzles() const;
    // Takes back the selected printer preset's last commit_nozzles change of this session, applied as a commit is:
    // the list it replaced, and per extruder the nozzle installed before it (extruders beyond that change's count keep
    // theirs). Refuses on a system preset.
    void undo_nozzles();
    // Installs a nozzle identity on one extruder as the editor's OK would (the list gains an entry for it when it
    // has none; nothing when the list is full), recorded for undo_nozzles. The Nozzle line's lock reverts with it.
    void install_nozzle_identity(size_t extruder, const Luminary::Nozzle &identity);
    // Installs extruder 1's nozzle on every other extruder through commit_nozzles (a snapshot, both copies, the profile
    // file), so undo_nozzles takes it back. Returns false and changes nothing when the printer has fewer than two
    // extruders, when extruder 1 has no entry, or when check_nozzles_editable refuses (it shows its message); true
    // otherwise, also when the nozzles already agree.
    bool equalize_nozzles_to_first();

    wxString current_language_code() const { return m_wxLocale->GetCanonicalName(); }
    // Translate the language code to a supported translation code. Defaults to "en_US".
    wxString current_language_code_safe() const;
    bool is_localized() const { return m_wxLocale->GetLocale() != "English"; }

    void open_preferences(const std::string &highlight_option = std::string(),
                          const std::string &tab_name = std::string());

    virtual bool OnExceptionInMainLoop() override;
    // Calls wxLaunchDefaultBrowser if user confirms in dialog.
    // Add "Rememeber my choice" checkbox to question dialog, when it is forced or a "suppress_hyperlinks" option has empty value
    bool open_browser_with_warning_dialog(const wxString &url, wxWindow *parent = nullptr,
                                          bool force_remember_choice = true, int flags = 0);
    bool open_login_browser_with_dialog(const wxString &url, wxWindow *parent = nullptr, int flags = 0);
#ifdef __APPLE__
    void OSXStoreOpenFiles(const wxArrayString &files); // not virtual in wxWidgets base, cannot use override
    // wxWidgets override to get an event on open files.
    void MacOpenFiles(const wxArrayString &fileNames) override;
    void MacOpenURL(const wxString &url) override;
#endif /* __APPLE */

    Sidebar &sidebar();
    ObjectManipulation *obj_manipul();
    ObjectSettings *obj_settings();
    ObjectList *obj_list();
    ObjectLayers *obj_layers();
    Plater *plater();
    const Plater *plater() const;
    Model &model();
    NotificationManager *notification_manager();
    GalleryDialog *gallery_dialog();
    Downloader *downloader();

    // Parameters extracted from the command line to be passed to GUI after initialization.
    GUI_InitParams *init_params{nullptr};

    AppConfig *app_config{nullptr};
    PresetBundle *preset_bundle{nullptr};
    MainFrame *mainframe{nullptr};
    Plater *plater_{nullptr};
    PresetUpdaterWrapper *get_preset_updater_wrapper() { return m_preset_updater_wrapper.get(); }

    wxBookCtrlBase *tab_panel() const;
    int extruders_cnt() const;
    int extruders_edited_cnt() const;
    // The largest value an option naming an extruder may take: for a role extruder (perimeter,
    // infill, support, wipe tower, ...) the edited printer's extruder count, else `def_max`
    int extruder_role_max(const std::string &opt_key, int def_max) const;

    std::vector<Tab *> tabs_list;

    RemovableDriveManager *removable_drive_manager() { return m_removable_drive_manager.get(); }
    OtherInstanceMessageHandler *other_instance_message_handler() { return m_other_instance_message_handler.get(); }
    wxSingleInstanceChecker *single_instance_checker() { return m_single_instance_checker.get(); }

    void init_single_instance_checker(const std::string &name, const std::string &path);
    void set_instance_hash(const size_t hash)
    {
        m_instance_hash_int = hash;
        m_instance_hash_string = std::to_string(hash);
    }
    std::string get_instance_hash_string() { return m_instance_hash_string; }
    size_t get_instance_hash_int() { return m_instance_hash_int; }

    ImGuiWrapper *imgui() { return m_imgui.get(); }

    PrintHostJobQueue &printhost_job_queue() { return *m_printhost_job_queue.get(); }

    void open_web_page_localized(const std::string &http_address);
    bool run_wizard(ConfigWizard::RunReason reason, ConfigWizard::StartPage start_page = ConfigWizard::SP_WELCOME);
    void update_wizard_login_page();
    void show_desktop_integration_dialog();
    void show_downloader_registration_dialog();

#if ENABLE_THUMBNAIL_GENERATOR_DEBUG
    // temporary and debug only -> extract thumbnails from selected gcode and save them as png files
    void gcode_thumbnails_debug();
#endif // ENABLE_THUMBNAIL_GENERATOR_DEBUG

    GLShaderProgram *get_shader(const std::string &shader_name) { return m_opengl_mgr.get_shader(shader_name); }
    GLShaderProgram *get_current_shader() { return m_opengl_mgr.get_current_shader(); }
    void request_phong_shaders() { m_opengl_mgr.request_phong_shaders(); }
    void compile_pending_shaders() { m_opengl_mgr.compile_pending_shaders(); }

    // Per-pixel lit utility shader (phong_light) respecting the user preference, with gouraud_light fallback
    GLShaderProgram *get_utility_shader();
    // Per-pixel lit model shader (phong) respecting the user preference, with gouraud fallback
    GLShaderProgram *get_model_shader();

    bool is_gl_version_greater_or_equal_to(unsigned int major, unsigned int minor) const
    {
        return m_opengl_mgr.get_gl_info().is_version_greater_or_equal_to(major, minor);
    }
    bool is_glsl_version_greater_or_equal_to(unsigned int major, unsigned int minor) const
    {
        return m_opengl_mgr.get_gl_info().is_glsl_version_greater_or_equal_to(major, minor);
    }
    int GetSingleChoiceIndex(const wxString &message, const wxString &caption, const wxArrayString &choices,
                             int initialSelection);

#ifdef __WXMSW__
    void associate_3mf_files();
    void associate_stl_files();
    void associate_gcode_files();
    void associate_bgcode_files();
#endif // __WXMSW__

    // URL download - preFlight gets system call to open preflight:// URL which should contain address of download
    void start_download(std::string url);

    bool select_printer_from_connect(const std::string &cmd);
    void select_filament_from_connect(const std::string &cmd);
    void handle_connect_request_printer_select(const std::string &cmd);
    void handle_connect_request_printer_select_inner(const std::string &cmd);
    void show_printer_webview_tab();
    // return true if preset vas invisible and we have to installed it to make it selectable
    bool select_printer_preset(const Preset *printer_preset);
    bool select_filament_preset(const Preset *filament_preset, size_t extruder_index);
    void search_and_select_filaments(const std::string &material, bool avoid_abrasive, size_t extruder_index,
                                     std::string &out_message);
    void handle_script_message(std::string msg) {}
    void request_model_download(std::string import_json) {}
    void download_project(std::string project_id) {}
    void request_project_download(std::string project_id) {}
    void request_open_project(std::string project_id) {}
    void request_remove_project(std::string project_id) {}
    void printables_download_request(const std::string &download_url, const std::string &model_url);
    void printables_slice_request(const std::string &download_url, const std::string &model_url);
    void printables_login_request();

    bool is_account_logged_in() const;

private:
    bool on_init_inner();
    void init_app_config();
    // returns old config path to copy from if such exists,
    // returns an empty string if such config path does not exists or if it cannot be loaded.
    std::string check_older_app_config(Semver current_version, bool backup);
    void window_pos_save(wxTopLevelWindow *window, const std::string &name);
    void window_pos_restore(wxTopLevelWindow *window, const std::string &name, bool default_maximized = false);
    void window_pos_sanitize(wxTopLevelWindow *window);
    bool select_language();
    // After a nozzle commit: both tabs show the facts and their modified state, the sidebar's rows and settings panel
    // follow, and the plater gets the new config
    void refresh_after_nozzle_change();
    // Writes a nozzle list into the selected printer preset: both copies take the list and each extruder with a pick
    // (an entry of nozzles, nullptr to leave the extruder as it is) that entry's identity, the profile file is
    // rewritten, the project is marked modified, and every nozzle selector, tab and mark follows
    void apply_nozzles(const std::vector<Luminary::Nozzle> &nozzles,
                       const std::vector<const Luminary::Nozzle *> &picks);

    // The edited printer's nozzles before one commit_nozzles change: the list, and per extruder the installed identity
    struct NozzleSnapshot
    {
        std::vector<Luminary::Nozzle> list;
        std::vector<Luminary::Nozzle> installed;
    };
    // This session's commit_nozzles changes per printer preset name, the latest last
    std::map<std::string, std::vector<NozzleSnapshot>> m_nozzle_undo;
    // The edited printer's build plates before one commit_bed_types change: the list and the installed plate's name
    struct BedTypeSnapshot
    {
        std::vector<Luminary::BedType> list;
        std::string installed;
    };
    // This session's commit_bed_types changes per printer preset name, the latest last
    std::map<std::string, std::vector<BedTypeSnapshot>> m_bed_type_undo;

    bool config_wizard_startup();
    // Returns true if the configuration is fine.
    // Returns true if the configuration is not compatible and the user decided to rather close the slicer instead of reconfiguring.
    bool check_updates(const bool invoked_automatically);
    void on_version_read(wxCommandEvent &evt);
    // if the data from version file are already downloaded, shows dialogs to start download of new version of app
    void app_updater(bool from_user);
    // inititate read of version file online in separate thread
    void app_version_check(bool from_user);
#if defined(__linux__) && !defined(PREFLIGHT_DESKTOP_INTEGRATION)
    void remove_desktop_files_dialog();
#endif //(__linux__) && !defined(PREFLIGHT_DESKTOP_INTEGRATION)

    // change to vector of items when adding more items that require update
    //wxMenuItem*    m_login_config_menu_item { nullptr };
    std::map<ConfigMenuIDs, wxMenuItem *> m_config_menu_updatable_items;

    ConfigWizard *m_config_wizard{nullptr};
    std::unique_ptr<PresetUpdaterWrapper> m_preset_updater_wrapper;
};

DECLARE_APP(GUI_App)

} // namespace DSKY
