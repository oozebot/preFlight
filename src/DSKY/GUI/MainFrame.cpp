///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2018 - 2023 Oleksandra Iushchenko @YuSanka, Lukáš Matěna @lukasmatena, David Kocík @kocikdav, Vojtěch Bubník @bubnikv, Tomáš Mészáros @tamasmeszaros, Enrico Turri @enricoturri1966, Filip Sykala @Jony01, Lukáš Hejl @hejllukas, Vojtěch Král @vojtechkral
///|/ Copyright (c) 2021 Jason Scurtu @xarbit
///|/ Copyright (c) 2019 John Drake @foxox
///|/
///|/ Copyright (c) Prusa Research 2016 - 2019 Vojtěch Bubník @bubnikv, Vojtěch Král @vojtechkral, Oleksandra Iushchenko @YuSanka, Tomáš Mészáros @tamasmeszaros, Enrico Turri @enricoturri1966
///|/ Copyright (c) Slic3r 2014 - 2016 Alessandro Ranellucci @alranel
///|/ Copyright (c) 2014 Mark Hindess
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include "MainFrame.hpp"

#include <wx/panel.h>
#include <wx/notebook.h>
#include <wx/listbook.h>
#include <wx/simplebook.h>
#include <wx/icon.h>
#include <wx/sizer.h>
#include <wx/menu.h>
#include <wx/progdlg.h>
#include <wx/tooltip.h>
#include <wx/accel.h>
//#include <wx/glcanvas.h>
#include <wx/filename.h>
#include <wx/debug.h>
#include <wx/dialog.h>
#include <wx/modalhook.h>
#include <wx/spinctrl.h>
#include <wx/textctrl.h>
#include <wx/uilocale.h>
#include <wx/display.h>
#if wxUSE_SECRETSTORE
#include <wx/secretstore.h>
#endif

#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/replace.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>

#ifdef _WIN32
#define _MSW_DARK_MODE
#include "DarkMode.hpp"
#endif

#include "luminary/layer/print/Print.hpp"
#include "luminary/geometry/contours/Polygon.hpp"
#include "luminary/presets/bundle/PresetBundle.hpp"
#include "luminary/platform/process/Process.hpp"
// The Calibration menu's entries, made from the release's table of tests
#include "luminary/calibration/CalibrationCodes.hpp"
#include "luminary/calibration/CalibrationWindowModel.hpp"
#ifdef PREFLIGHT_TEST_HOOKS
#include "luminary/platform/instance/InstanceMessage.hpp"
#endif

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>

#include "Tab.hpp"
#include "3DScene.hpp"
#include "PhysicalPrinterDialog.hpp"
#include "PrintHostDialogs.hpp"
#include "wxExtensions.hpp"
#include "GUI_ObjectList.hpp"
#include "Mouse3DController.hpp"
#include "OrcaImportDialog.hpp"
#include "RemovableDriveManager.hpp"
#include "InstanceCheck.hpp"
#include "I18N.hpp"
#include "GLCanvas3D.hpp"
#include "Plater.hpp"
#include "../Utils/Process.hpp"
#include "format.hpp"
#include "DSKY/GUI/InstanceCheck.hpp" // IWYU pragma: keep

#include <atomic>
#include <fstream>
#include <string_view>
#include <vector>

#ifdef __linux__
#include <boost/filesystem.hpp>
#include <dlfcn.h>
#endif

#include "GUI_App.hpp"
#include "GuiBudget.hpp"
#include "UnsavedChangesDialog.hpp"
#include "MsgDialog.hpp"
#include "TopBar.hpp"
#include "ModernTabBar.hpp"
#include "Widgets/CustomMenu.hpp"
#include "PrinterWebViewPanel.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
// A close after a fault ends the process at once; the recovery stops at shutdown
#include "luminary/platform/crash/CrashReport.hpp"
#include "CrashRecovery.hpp"
#include "RenderCrashGuard.hpp"
#include "GUI_Factories.hpp"
#include "GUI_ObjectList.hpp"
#include "GalleryDialog.hpp"
#include "NotificationManager.hpp"
#include "Preferences.hpp"
// #include "WebViewPanel.hpp"
// #include "UserAccount.hpp"

#ifdef _WIN32
#include <wx/msw/wrapwin.h>
#include <dbt.h>
#include <shlobj.h>
#endif // _WIN32

namespace DSKY
{
using namespace Luminary;

enum class ERescaleTarget
{
    Mainframe,
    SettingsDialog
};

#ifdef __APPLE__
class preFlightTaskBarIcon : public wxTaskBarIcon
{
public:
    preFlightTaskBarIcon(wxTaskBarIconType iconType = wxTBI_DEFAULT_TYPE) : wxTaskBarIcon(iconType) {}
    wxMenu *CreatePopupMenu() override
    {
        wxMenu *menu = new wxMenu;
        if (wxGetApp().app_config->get("single_instance") == "0")
        {
            // Only allow opening a new preFlight instance on OSX if "single_instance" is disabled,
            // as starting new instances would interfere with the locking mechanism of "single_instance" support.
            append_menu_item(
                menu, wxID_ANY, _L("Open new instance"), _L("Open a new preFlight instance"),
                [](wxCommandEvent &) { start_new_slicer(); }, "", nullptr);
        }
        append_menu_item(
            menu, wxID_ANY, _L("G-code preview") + dots, _L("Open G-code viewer"),
            [](wxCommandEvent &) { start_new_gcodeviewer_open_file(); }, "", nullptr);
        return menu;
    }
};
class GCodeViewerTaskBarIcon : public wxTaskBarIcon
{
public:
    GCodeViewerTaskBarIcon(wxTaskBarIconType iconType = wxTBI_DEFAULT_TYPE) : wxTaskBarIcon(iconType) {}
    wxMenu *CreatePopupMenu() override
    {
        wxMenu *menu = new wxMenu;
        append_menu_item(
            menu, wxID_ANY, _L("Open preFlight"), _L("Open a new preFlight instance"),
            [](wxCommandEvent &) { start_new_slicer(nullptr, true); }, "", nullptr);
        append_menu_item(
            menu, wxID_ANY, _L("G-code preview") + dots, _L("Open new G-code viewer"),
            [](wxCommandEvent &) { start_new_gcodeviewer_open_file(); }, "", nullptr);
        return menu;
    }
};
#endif // __APPLE__

// Load the icon either from the exe, or from the ico file.
static wxIcon main_frame_icon(GUI_App::EAppMode app_mode)
{
#if _WIN32
    std::wstring path(size_t(MAX_PATH), wchar_t(0));
    int len = int(::GetModuleFileName(nullptr, path.data(), MAX_PATH));
    if (len > 0 && len < MAX_PATH)
    {
        path.erase(path.begin() + len, path.end());
        if (app_mode == GUI_App::EAppMode::GCodeViewer)
        {
            // Only in case the slicer was started with --gcodeviewer parameter try to load the icon from preflight-gcodeviewer.exe
            // Otherwise load it from the exe.
            for (const std::wstring_view exe_name :
                 {std::wstring_view(L"preFlight.exe"), std::wstring_view(L"preFlight-console.exe")})
                if (boost::iends_with(path, exe_name))
                {
                    path.erase(path.end() - exe_name.size(), path.end());
                    path += L"preFlight-gcodeviewer.exe";
                    break;
                }
        }
    }
    return wxIcon(path, wxBITMAP_TYPE_ICO);
#else  // _WIN32
    // Window icons intentionally use fixed 128x128 - OS handles DPI scaling for system icons
    wxBitmap bmp = get_bmp_bundle(app_mode == GUI_App::EAppMode::Editor ? "preFlight" : "preFlight-gcodeviewer", 128)
                       ->GetBitmap(wxSize(128, 128));
    wxIcon icon;
    icon.CopyFromBitmap(bmp);
    return icon;
#endif // _WIN32
}

namespace
{
// The close's counters that no expected run raises. They are registered when the frame is built, so the exit
// block lists them at zero whether or not their sites ran
struct CloseCounters
{
    std::atomic<uint64_t> &field_kept_focus;
    std::atomic<uint64_t> &under_modal_returned;
};

CloseCounters &close_counters()
{
    static CloseCounters counters{::Luminary::DbgCounters::inst().reg("CLOSE_FIELD_KEPT_FOCUS", true),
                                  ::Luminary::DbgCounters::inst().reg("CLOSE_UNDER_MODAL_RETURNED", true)};
    return counters;
}

// Whether a wx dialog is shown modal
bool modal_dialog_shown()
{
    for (wxWindow *window : wxTopLevelWindows)
        if (auto *dialog = dynamic_cast<wxDialog *>(window); dialog != nullptr && dialog->IsModal())
            return true;
    return false;
}

// The window holding the keyboard focus when it is a text or spin field, else null
wxWindow *focused_text_field()
{
    wxWindow *focused = wxWindow::FindFocus();
    if (focused != nullptr && (focused->IsKindOf(CLASSINFO(wxTextCtrl)) || focused->IsKindOf(CLASSINFO(wxSpinCtrl)) ||
                               focused->IsKindOf(CLASSINFO(wxSpinCtrlDouble))))
        return focused;
    return nullptr;
}

#ifdef _WIN32
// Whether a close arrives under a modal window: a wx dialog shown modal, or the frame disabled, which a native
// modal dialog and an application-modal progress window leave
bool closing_under_modal(const MainFrame &frame)
{
    return modal_dialog_shown() || !::IsWindowEnabled(static_cast<HWND>(frame.GetHWND()));
}
#endif

// Stops the plater's scheduled update; its timer handler does nothing from then on
void stop_scheduled_update(Plater &plater)
{
    if (plater.is_background_process_update_scheduled())
        DBG_COUNT_LOAD("CLOSE_BACKGROUND_UPDATE_STOPPED");
    plater.suppress_background_process(true);
}

// Whether the frame's teardown has run: its plater is no longer the application's
bool teardown_has_run(MainFrame &frame)
{
    return frame.plater() != nullptr && wxGetApp().plater() != frame.plater();
}

// A close that reached a frame already torn down: nothing is asked and nothing is torn down again. The default
// handling runs and the close reports closed
bool absorbed_after_teardown(MainFrame &frame, wxCloseEvent &event)
{
    if (!teardown_has_run(frame))
        return false;
    DBG_COUNT_LOAD("CLOSE_AFTER_TEARDOWN");
    event.Skip();
    return true;
}

// Notes whether a modal dialog shown while it lives ended with Cancel; every dialog is shown as usual
class CancelledDialogWatch : public wxModalDialogHook
{
public:
    CancelledDialogWatch() { Register(); }
    bool cancelled() const { return m_cancelled; }

protected:
    int Enter(wxDialog *) override { return wxID_NONE; }
    void Exit(wxDialog *dialog) override
    {
        if (dialog != nullptr && dialog->GetReturnCode() == wxID_CANCEL)
            m_cancelled = true;
    }

private:
    bool m_cancelled{false};
};
} // namespace

MainFrame::MainFrame(const int font_point_size)
    : DPIFrame(NULL, wxID_ANY, "", wxDefaultPosition, wxDefaultSize, wxDEFAULT_FRAME_STYLE, "mainframe",
               font_point_size)
    , m_printhost_queue_dlg(new PrintHostQueueDialog(this))
    , m_recent_projects(9)
    , m_settings_dialog(this)
    , diff_dialog(this)
{
    // Fonts were created by the DPIFrame constructor for the monitor, on which the window opened.
    wxGetApp().update_fonts(this);
    /*
#ifndef __WXOSX__ // Don't call SetFont under OSX to avoid name cutting in ObjectList 
    this->SetFont(this->normal_font());
#endif
    // Font is already set in DPIFrame constructor
*/

#ifdef __APPLE__
    // Initialize the docker task bar icon.
    switch (wxGetApp().get_app_mode())
    {
    default:
    case GUI_App::EAppMode::Editor:
        // Don't call SetIcon - let macOS use the .icns from the app bundle for proper squircle clipping
        m_taskbar_icon = std::make_unique<preFlightTaskBarIcon>(wxTBI_DOCK);
        break;
    case GUI_App::EAppMode::GCodeViewer:
        m_taskbar_icon = std::make_unique<GCodeViewerTaskBarIcon>(wxTBI_DOCK);
        break;
    }
#endif // __APPLE__

    // Load the icon either from the exe, or from the ico file.
    SetIcon(main_frame_icon(wxGetApp().get_app_mode()));

#ifdef _MSW_DARK_MODE
    // Allow dark mode for this window before creating menus
    NppDarkMode::AllowDarkModeForWindow(GetHWND());
    NppDarkMode::SetDarkTitleBar(GetHWND());
#endif

    wxGetApp().set_searcher(&m_searcher);

    // initialize tabpanel and menubar
    init_tabpanel();
    if (wxGetApp().is_gcode_viewer())
        init_menubar_as_gcodeviewer();
    else
        init_menubar_as_editor();

#ifdef _MSW_DARK_MODE
    NppDarkMode::SetSystemMenuForApp(true);
    // Subclass window to handle UAH menu messages for dark menu bar
    NppDarkMode::EnableDarkMenuForWindow(GetHWND());
    // Force a complete refresh of the non-client area to apply dark theme
    NppDarkMode::RefreshTitleBarThemeColor(GetHWND());
#endif

#ifndef __APPLE__
    std::vector<wxAcceleratorEntry *> &entries_cache = accelerator_entries_cache();
    assert(entries_cache.size() + 6 < 100);
    wxAcceleratorEntry entries[100];

    int id = 0;
    //for (const auto* entry : entries_cache)
    //    entries[id++].Set(entry->GetFlags(), entry->GetKeyCode(), entry->GetMenuItem()->GetId());

#if _WIN32
    // This is needed on Windows to fake the CTRL+# of the window menu when using the numpad
    entries[id++].Set(wxACCEL_CTRL, WXK_NUMPAD1, wxID_HIGHEST + 1);
    entries[id++].Set(wxACCEL_CTRL, WXK_NUMPAD2, wxID_HIGHEST + 2);
    entries[id++].Set(wxACCEL_CTRL, WXK_NUMPAD3, wxID_HIGHEST + 3);
    entries[id++].Set(wxACCEL_CTRL, WXK_NUMPAD4, wxID_HIGHEST + 4);
    entries[id++].Set(wxACCEL_CTRL, WXK_NUMPAD5, wxID_HIGHEST + 5);
    entries[id++].Set(wxACCEL_CTRL, WXK_NUMPAD6, wxID_HIGHEST + 6);
#endif // _WIN32

    wxAcceleratorTable accel(id, entries);
    SetAcceleratorTable(accel);

    // clear cache with wxAcceleratorEntry, because it's no need anymore
    for (auto entry : entries_cache)
        delete entry;
    entries_cache.clear();
#endif

    // set default tooltip timer in msec
    // SetAutoPop supposedly accepts long integers but some bug doesn't allow for larger values
    // (SetAutoPop is not available on GTK.)
    wxToolTip::SetAutoPop(32767);
#ifdef __WXOSX__
    // Cocoa waits about two seconds before a tooltip; match the half second Windows uses. wx
    // writes this into the app's own defaults domain, so it holds for every tooltip in the app.
    wxToolTip::SetDelay(500);
#endif

    m_loaded = true;

    // initialize layout
    m_main_sizer = new wxBoxSizer(wxVERTICAL);
    wxSizer *sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add(m_main_sizer, 1, wxEXPAND);
    SetSizer(sizer);
    // initialize layout from config
    update_layout();
    sizer->SetSizeHints(this);
    Fit();

    const wxSize min_size = wxGetApp().get_min_size(this);
#ifdef __APPLE__
    // Using SetMinSize() on Mac messes up the window position in some cases
    // cf. https://groups.google.com/forum/#!topic/wx-users/yUKPBBfXWO0
    SetSize(min_size /*wxSize(760, 490)*/);
#else
    SetMinSize(min_size /*wxSize(760, 490)*/);
    SetSize(GetMinSize());
#endif
    Layout();

    update_title();

    // declare events
    close_counters();
    Bind(wxEVT_CLOSE_WINDOW,
         [this](wxCloseEvent &event)
         {
             // After a fault nothing is saved or torn down in the damaged process: its report is on disk and the
             // next launch shows it. Checked again after every prompt below, since the fault can come while one
             // is open.
             const auto end_if_tainted = []()
             {
                 if (!Luminary::crash::tainted())
                     return;
                 // A close during the capture waits for the report (at most 2 s) so ending does not cut it
                 for (int i = 0; i < 40 && !Luminary::crash::report_written(); ++i)
                     wxMilliSleep(50);
                 Luminary::crash::terminate_now(1);
             };
             end_if_tainted();
             // A close that reaches a frame already torn down asks nothing and tears nothing down again
             if (absorbed_after_teardown(*this, event))
                 return;
#ifdef _WIN32
             // Whether the close arrives under a modal window, read before any question of the close: a question
             // enables the frame again when it closes, also under a native dialog that had disabled it
             const bool under_modal = closing_under_modal(*this);
#endif
             GuiBudget::snapshot("frame.close");
             if (event.CanVeto() && m_plater->canvas3D()->get_gizmos_manager().is_in_editing_mode(true))
             {
                 // prevents to open the save dirty project dialog
                 event.Veto();
                 return;
             }

             // A field being edited is stored first, as a press on another control stores it, so the close's
             // questions list its value. A store that was refused, or asked a question answered Cancel, refuses
             // the close.
             if (event.CanVeto() && m_plater != nullptr && !modal_dialog_shown() && focused_text_field() != nullptr)
             {
                 CancelledDialogWatch watch;
                 const bool refused = m_plater->sidebar().CommitFocusedField();
                 // A field still holds the focus (the sidebar is not on screen, or a question of the store gave
                 // the focus back to it): the frame itself takes the focus
                 if (!refused && focused_text_field() != nullptr)
                     this->SetFocus();
                 // Whether neither move took, read before the pending events, which may move the focus again
                 const bool kept_focus = !refused && focused_text_field() != nullptr;
                 // What the store queued runs now, on a whole application
                 wxTheApp->ProcessPendingEvents();
                 end_if_tainted();
                 if (kept_focus)
                     close_counters().field_kept_focus.fetch_add(1, std::memory_order_relaxed);
                 else
                     DBG_COUNT_LOAD("CLOSE_FIELD_COMMITTED");
                 // A close queued behind this one may have run in those events and torn the frame down
                 if (absorbed_after_teardown(*this, event))
                     return;
                 if (refused || watch.cancelled())
                 {
                     DBG_COUNT_LOAD("CLOSE_REFUSED_BY_FIELD");
                     event.Veto();
                     return;
                 }
             }

             if (m_plater != nullptr)
             {
                 int saved_project = m_plater->save_project_if_dirty(
                     _L("Closing preFlight. Current project is modified."));
                 end_if_tainted();
                 if (saved_project == wxID_CANCEL)
                 {
                     event.Veto();
                     return;
                 }
                 // check unsaved changes only if project wasn't saved
                 else if (plater()->is_project_dirty() && saved_project == wxID_NO && event.CanVeto() &&
                          plater()->is_presets_dirty())
                 {
                     const bool presets_handled = wxGetApp().check_and_save_current_preset_changes(
                         _L("preFlight is closing"), _L("Closing preFlight while some presets are modified."));
                     end_if_tainted();
                     if (!presets_handled)
                     {
                         event.Veto();
                         return;
                     }
                 }
             }

             if (event.CanVeto())
             {
                 const bool uploads_handled = wxGetApp().check_print_host_queue();
                 end_if_tainted();
                 if (!uploads_handled)
                 {
                     event.Veto();
                     return;
                 }
             }
#ifdef _WIN32
             // A modal dialog running now (the session is ending, or a close reached the disabled
             // frame) ends first: its loop returns before this frame is deleted, which would delete
             // the dialog its caller holds on the stack
             wxGetApp().end_modal_dialogs();
#endif
             // The application is closing: a fault from here on writes its report and ends the process
             end_if_tainted();
             // A close that ran inside one of the questions above may have torn the frame down
             if (absorbed_after_teardown(*this, event))
                 return;
             CrashRecovery::on_shutdown();
             this->shutdown();
#ifdef _WIN32
             // Under a modal window the process ends here by the session-end path, so nothing returns to that
             // window's caller: wx deletes every window of the top-level list, runs OnExit and exits
             if (under_modal)
             {
                 DBG_COUNT_LOAD("CLOSE_ENDED_UNDER_MODAL");
                 // Every other top-level window leaves its parent and the top-level list, so this frame is deleted
                 // alone: a dialog object its caller holds on the stack, shown modal or not, is not deleted with it
                 std::vector<wxWindow *> others;
                 for (wxWindow *window : wxTopLevelWindows)
                     if (window != this)
                         others.push_back(window);
                 for (wxWindow *window : others)
                 {
                     if (wxWindow *parent = window->GetParent())
                         parent->RemoveChild(window);
                     wxTopLevelWindows.DeleteObject(window);
                 }
                 wxCloseEvent end(wxEVT_END_SESSION, wxID_ANY);
                 end.SetEventObject(wxTheApp);
                 end.SetCanVeto(false);
                 wxTheApp->ProcessEvent(end);
                 // Not reached; if it ever is, the close goes on as below
                 close_counters().under_modal_returned.fetch_add(1, std::memory_order_relaxed);
             }
#endif
#ifdef __APPLE__
             // wxWidgets' SetDrawingEnabled calls enableFlushWindow
             // (deprecated since 10.14), which throws on macOS 26+.  The exception
             // fires inside the noexcept wxWidgetCocoaImpl destructor during the
             // window destruction chain, triggering std::terminate / abort.
             // All important state is already saved by shutdown() above, so
             // exit cleanly instead of running the crashy Cocoa teardown.
             // That exit skips OnExit(), so what OnExit() does for a clean exit runs here: the budget
             // trace's end line, the render guard's session end, and the crash report's clean-exit
             // marker, without which the next launch would report this close as a crash.
             GuiBudget::finish();
             RenderCrashGuard::get().end_session();
             Luminary::crash::clean_exit();
             _exit(0);
#endif
             // propagate event
             event.Skip();
         });

    Bind(wxEVT_ACTIVATE,
         [this](wxActivateEvent &event)
         {
             if (m_plater != nullptr)
                 m_plater->on_activate(event.GetActive());
             event.Skip();
         });

    // Pause rendering when minimized, resume when restored.
    // wxEVT_ACTIVATE does not fire on minimize - wxEVT_ICONIZE is the only
    // notification. Without this, on_idle keeps rendering offscreen frames
    // because IsShownOnScreen() returns true for iconized windows on Windows.
    Bind(wxEVT_ICONIZE,
         [this](wxIconizeEvent &event)
         {
             event.Skip();
             if (m_plater)
                 m_plater->on_activate(!event.IsIconized());
         });

    Bind(wxEVT_SIZE,
         [this](wxSizeEvent &event)
         {
             event.Skip();
#ifdef _WIN32
             // Update window property to mainframe so other instances can indentify it.
             wxGetApp().other_instance_message_handler()->update_windows_properties(this);
#endif //WIN32
             if (m_layout == ESettingsLayout::Dlg || m_layout == ESettingsLayout::Old)
             {
                 if (m_layout == ESettingsLayout::Old)
                     m_tabpanel->UpdateSearchSizeAndPosition();
                 else
                     m_tmp_top_bar->UpdateSearchSizeAndPosition();
             }
         });

    Bind(wxEVT_MOVE,
         [](wxMoveEvent &event)
         {
// OSX specific issue:
// When we move application between Retina and non-Retina displays, The legend on a canvas doesn't redraw
// So, redraw explicitly canvas, when application is moved
#if __APPLE__
             wxGetApp().plater()->get_current_canvas3D()->set_as_dirty();
             wxGetApp().plater()->get_current_canvas3D()->request_extra_frame();
#endif
             wxGetApp().searcher().update_dialog_position();
             event.Skip();
         });

#ifdef _WIN32
    // Pause OpenGL canvas rendering during window drag to prevent sluggish movement on high-DPI displays.
    // The DPIAware template already suppresses DPI rescaling during drag; this extends that to skip the
    // continuous idle-driven GL renders that are expensive at 4K resolution.
    Bind(wxEVT_MOVE_START,
         [this](wxMoveEvent &event)
         {
             event.Skip();
             if (m_plater)
             {
                 if (auto *c = m_plater->canvas3D())
                     c->pause_rendering();
                 if (auto *c = m_plater->get_current_canvas3D())
                     c->pause_rendering();
             }
         });

    Bind(wxEVT_MOVE_END,
         [this](wxMoveEvent &event)
         {
             event.Skip();
             // Propagate DPIAware's updated em_unit to GUI_App's cached copy.
             // DPIAware's MOVE_END handler updates m_em_unit for the new DPI.
             // Use CallAfter so DPIAware's handler runs first (it was bound earlier,
             // so it fires after this handler in wxWidgets' LIFO bind order).
             CallAfter([this]() { wxGetApp().update_fonts(this); });
             if (m_plater)
             {
                 if (auto *c = m_plater->canvas3D())
                     c->resume_rendering();
                 if (auto *c = m_plater->get_current_canvas3D())
                     c->resume_rendering();
             }
         });
#endif

    wxGetApp().persist_window_geometry(this, true);
    wxGetApp().persist_window_geometry(&m_settings_dialog, true);

    update_ui_from_settings();

    if (m_plater != nullptr)
    {
#if ENABLE_HACK_GCODEVIEWER_SLOW_ON_MAC
        // When the application is run as GCodeViewer the collapse toolbar is set as enabled, but rendered outside of the screen
        m_plater->get_collapse_toolbar().set_enabled(
            wxGetApp().is_gcode_viewer() ? true : wxGetApp().app_config->get_bool("show_collapse_button"));
#else
        m_plater->get_collapse_toolbar().set_enabled(wxGetApp().app_config->get_bool("show_collapse_button"));
#endif // ENABLE_HACK_GCODEVIEWER_SLOW_ON_MAC
        m_plater->show_action_buttons(true);

        // Don't create here - create on first use in GUI_App::open_preferences()
        // Creating during MainFrame construction causes GCodeViewer hang because
        // window handles may not be fully valid yet
        // preferences_dialog = new PreferencesDialog(this);
    }

    if (wxGetApp().is_editor())
    {
        // jump to found option from SearchDialog
        Bind(wxCUSTOMEVT_JUMP_TO_OPTION, [](wxCommandEvent &evt) { wxGetApp().jump_to_option(evt.GetInt()); });
    }
}

void MainFrame::update_layout()
{
    auto restore_to_creation = [this]()
    {
        auto clean_sizer = [](wxSizer *sizer)
        {
            while (!sizer->GetChildren().IsEmpty())
            {
                sizer->Detach(0);
            }
        };

        // On Linux m_plater needs to be removed from m_tabpanel before to reparent it
        int plater_page_id = m_tabpanel->FindPage(m_plater);
        if (plater_page_id != wxNOT_FOUND)
            m_tabpanel->RemovePage(plater_page_id);

        if (m_plater->GetParent() != this)
            m_plater->Reparent(this);

        if (m_tabpanel->GetParent() != this)
            m_tabpanel->Reparent(this);

        plater_page_id = (m_plater_page != nullptr) ? m_tabpanel->FindPage(m_plater_page) : wxNOT_FOUND;
        if (plater_page_id != wxNOT_FOUND)
        {
            m_tabpanel->DeletePage(plater_page_id);
            m_plater_page = nullptr;
        }

        clean_sizer(m_main_sizer);
        clean_sizer(m_settings_dialog.GetSizer());

        if (m_settings_dialog.IsShown())
            m_settings_dialog.Close();

        m_tabpanel->Hide();
        m_tmp_top_bar->Hide();
        m_plater->Hide();
        if (m_customMenuBar != nullptr)
            m_customMenuBar->Hide();

        Layout();
    };

    ESettingsLayout layout = wxGetApp().is_gcode_viewer()
                                 ? ESettingsLayout::GCodeViewer
                                 : (wxGetApp().app_config->get_bool("old_settings_layout_mode") ? ESettingsLayout::Old
                                    : wxGetApp().app_config->get_bool("dlg_settings_layout_mode")
                                        ? ESettingsLayout::Dlg
                                        : ESettingsLayout::Old);

    if (m_layout == layout)
        return;

    wxBusyCursor busy;

    Freeze();

    // Remove old settings
    if (m_layout != ESettingsLayout::Unknown)
        restore_to_creation();

#ifdef __WXMSW__
    enum class State
    {
        noUpdate,
        fromDlg,
        toDlg
    };
    State update_scaling_state = //m_layout == ESettingsLayout::Unknown   ? State::noUpdate   : // don't scale settings dialog from the application start
        m_layout == ESettingsLayout::Dlg ? State::fromDlg
        : layout == ESettingsLayout::Dlg ? State::toDlg
                                         : State::noUpdate;
#endif //__WXMSW__

    m_layout = layout;

    // From the very beginning the Print settings should be selected
    m_last_selected_tab = m_layout == ESettingsLayout::Dlg ? 0 : 1;

    // Set new settings
    switch (m_layout)
    {
    case ESettingsLayout::Unknown:
    {
        break;
    }
    case ESettingsLayout::Old:
    {
        m_plater->Reparent(this);
        m_plater->Layout();

        // Add custom menu bar at the top
        if (m_customMenuBar != nullptr)
        {
            m_main_sizer->Add(m_customMenuBar, 0, wxEXPAND);
            m_customMenuBar->Show();
        }

        if (m_modern_tabbar != nullptr)
        {
            m_main_sizer->Add(static_cast<wxWindow *>(m_modern_tabbar), 0, wxEXPAND);
        }
        // Create a panel to hold either plater or individual tab pages
        m_content_panel = new wxPanel(this, wxID_ANY);
        wxBoxSizer *content_sizer = new wxBoxSizer(wxVERTICAL);
        m_content_panel->SetSizer(content_sizer);

        // Add plater to content
        m_plater->Reparent(m_content_panel);
        content_sizer->Add(m_plater, 1, wxEXPAND);

        // Add all tab pages to content (initially hidden)
        for (size_t i = 0; i < m_tabpanel->GetPageCount(); ++i)
        {
            wxWindow *page = m_tabpanel->GetPage(i);
            page->Reparent(m_content_panel);
            content_sizer->Add(page, 1, wxEXPAND);
            page->Hide();
        }

        m_main_sizer->Add(m_content_panel, 1, wxEXPAND | wxTOP, 1);

        // Initially show only plater
        m_plater->Show();
        // Keep tabpanel itself always hidden
        m_tabpanel->Hide();
        m_tmp_top_bar->Hide();
        break;
    }
    case ESettingsLayout::Dlg:
    {
        const int sel = m_tabpanel->GetSelection();

        m_plater->Reparent(this);
        // Add custom menu bar at the top
        if (m_customMenuBar != nullptr)
        {
            m_main_sizer->Add(m_customMenuBar, 0, wxEXPAND);
            m_customMenuBar->Show();
        }
        m_main_sizer->Add(m_tmp_top_bar, 0, wxEXPAND | wxTOP, 1);
        m_main_sizer->Add(m_plater, 1, wxEXPAND | wxTOP, 1);
        m_plater->Layout();
        m_tmp_top_bar->ShowFull();
        m_plater->Show();

        m_tabpanel->Reparent(&m_settings_dialog);
        m_tabpanel->SetSelection(sel > 0 ? (sel - 1) : 0);
        m_tabpanel->ShowJustMode();
        m_settings_dialog.GetSizer()->Add(m_tabpanel, 1, wxEXPAND | wxTOP, 2);
        m_settings_dialog.Layout();
        break;
    }
    case ESettingsLayout::GCodeViewer:
    {
        // Add custom menu bar at the top
        if (m_customMenuBar != nullptr)
        {
            m_main_sizer->Add(m_customMenuBar, 0, wxEXPAND);
            m_customMenuBar->Show();
        }
        m_main_sizer->Add(m_plater, 1, wxEXPAND);
        m_plater->set_default_bed_shape();
#if ENABLE_HACK_GCODEVIEWER_SLOW_ON_MAC
        m_plater->get_collapse_toolbar().set_enabled(true);
#else
        m_plater->get_collapse_toolbar().set_enabled(false);
#endif // !ENABLE_HACK_GCODEVIEWER_SLOW_ON_MAC
        m_plater->collapse_sidebar(true);
        m_plater->Show();
        break;
    }
    }

#ifdef __WXMSW__
    if (update_scaling_state != State::noUpdate)
    {
        int mainframe_dpi = get_dpi_for_window(this);
        int dialog_dpi = get_dpi_for_window(&m_settings_dialog);
        if (mainframe_dpi != dialog_dpi)
        {
            wxSize oldDPI = update_scaling_state == State::fromDlg ? wxSize(dialog_dpi, dialog_dpi)
                                                                   : wxSize(mainframe_dpi, mainframe_dpi);
            wxSize newDPI = update_scaling_state == State::toDlg ? wxSize(dialog_dpi, dialog_dpi)
                                                                 : wxSize(mainframe_dpi, mainframe_dpi);

            if (update_scaling_state == State::fromDlg)
                this->enable_force_rescale();
            else
                (&m_settings_dialog)->enable_force_rescale();

            wxWindow *win{nullptr};
            if (update_scaling_state == State::fromDlg)
                win = this;
            else
                win = &m_settings_dialog;

#if wxVERSION_EQUAL_OR_GREATER_THAN(3, 1, 3)
            m_tabpanel->MSWUpdateOnDPIChange(oldDPI, newDPI);
            win->GetEventHandler()->AddPendingEvent(wxDPIChangedEvent(oldDPI, newDPI));
#else
            win->GetEventHandler()->AddPendingEvent(DpiChangedEvent(EVT_DPI_CHANGED_SLICER, newDPI, win->GetRect()));
#endif // wxVERSION_EQUAL_OR_GREATER_THAN
        }
    }
#endif //__WXMSW__

    if (m_layout == ESettingsLayout::Old)
    {
        m_tabpanel->InsertNewPage(0, m_plater, _L("Plater"), "", true);
    }

    update_topbars();

    Layout();
    Thaw();
}

// Called when closing the application and when switching the application language.
void MainFrame::shutdown()
{
    // Clean up custom popup menus before any window destruction starts
    CustomMenu::CleanupAllMenus();

#ifdef __linux__
    // Destroy the WebKit2GTK webview early so its sub-processes
    // (WebKitWebProcess, WebKitNetworkProcess) shut down cleanly
    // before the rest of the window hierarchy is torn down.
    if (m_printer_webview_panel)
    {
        if (m_content_panel && m_content_panel->GetSizer())
            m_content_panel->GetSizer()->Detach(m_printer_webview_panel);
        m_printer_webview_panel->Destroy();
        m_printer_webview_panel = nullptr;
        m_printer_webview_tab_added = false;
    }
#endif

#ifdef _WIN32
    if (m_hDeviceNotify)
    {
        ::UnregisterDeviceNotification(HDEVNOTIFY(m_hDeviceNotify));
        m_hDeviceNotify = nullptr;
    }
    if (m_ulSHChangeNotifyRegister)
    {
        SHChangeNotifyDeregister(m_ulSHChangeNotifyRegister);
        m_ulSHChangeNotifyRegister = 0;
    }
#endif // _WIN32

    if (m_plater != nullptr)
    {
        m_plater->get_ui_job_worker().cancel_all();

        // Unbinding of wxWidgets event handling in canvases needs to be done here because on MAC,
        // when closing the application using Command+Q, a mouse event is triggered after this lambda is completed,
        // causing a crash
        m_plater->unbind_canvas_event_handlers();

        // Cleanup of canvases' volumes needs to be done here or a crash may happen on some Linux Debian flavours
        // Fix for save project dialog issue
        m_plater->reset_canvas_volumes();

        // No update of the plater runs once the teardown has started
        stop_scheduled_update(*m_plater);
    }

    // The field being edited stores nothing from here on: its control handles no event, so the focus loss the
    // hide causes stores nothing, asks nothing and queues nothing
    if (wxWindow *field = focused_text_field())
    {
        field->SetEvtHandlerEnabled(false);
        DBG_COUNT_LOAD("CLOSE_FIELD_DROPPED");
    }

    // Weird things happen as the Paint messages are floating around the windows being destructed.
    // Avoid the Paint messages by hiding the main window.
    // Also the application closes much faster without these unnecessary screen refreshes.
    // In addition, there were some crashes due to the Paint events sent to already destructed windows.
    this->Show(false);

    if (m_settings_dialog.IsShown())
        // call Close() to trigger call to lambda defined into GUI_App::persist_window_geometry()
        m_settings_dialog.Close();

    if (m_plater != nullptr)
    {
        // Stop the background thread (Windows and Linux).
        // Disconnect from a 3DConnextion driver (OSX).
        m_plater->get_mouse3d_controller().shutdown();
        // Store the device parameter database back to appconfig.
        m_plater->get_mouse3d_controller().save_config(*wxGetApp().app_config);
    }

    // Stop the background thread of the removable drive manager, so that no new updates will be sent to the Plater.
    wxGetApp().removable_drive_manager()->shutdown();
    //stop listening for messages from other instances
    wxGetApp().other_instance_message_handler()->shutdown(this);
    // Save preFlight.ini. Usually the ini file is saved from the "on idle" callback,
    // but in rare cases it may not have been called yet.
    if (wxGetApp().app_config->dirty())
        wxGetApp().app_config->save();
    //         if (m_plater)
    //             m_plater->print = undef;
    //         DSKY::deregister_on_request_update_callback();

    // set to null tabs and a plater
    // to avoid any manipulations with them from App->wxEVT_IDLE after of the mainframe closing
    wxGetApp().tabs_list.clear();
    wxGetApp().plater_ = nullptr;
}

MainFrame::~MainFrame() = default;

GalleryDialog *MainFrame::gallery_dialog()
{
    if (!m_gallery_dialog)
        m_gallery_dialog = new GalleryDialog(this);
    return m_gallery_dialog;
}

void MainFrame::update_title()
{
    wxString title = wxEmptyString;
    if (m_plater != nullptr && m_plater->is_calibration_open())
    {
        // A test is never saved: its title stands in the place of the project's name, with no mark of a change
        const wxString test = from_u8(m_plater->calibration_title());
        if (!test.empty())
            title = test + " - ";
    }
    else if (m_plater != nullptr)
    {
        // m_plater->get_project_filename() produces file name including path, but excluding extension.
        // Don't try to remove the extension, it would remove part of the file name after the last dot!
        wxString project = from_path(into_path(m_plater->get_project_filename()).filename());
        //        wxString dirty_marker = (!m_plater->model().objects.empty() && m_plater->is_project_dirty()) ? "*" : "";
        wxString dirty_marker = m_plater->is_project_dirty() ? "*" : "";
        if (!dirty_marker.empty() || !project.empty())
        {
            if (!dirty_marker.empty() && project.empty())
                project = _L("Untitled");
            title = dirty_marker + project + " - ";
        }
    }

    std::string build_id = PREFLIGHT_BUILD_ID;
    if (!wxGetApp().is_editor())
        boost::replace_first(build_id, PREFLIGHT_APP_NAME, GCODEVIEWER_APP_NAME);
    size_t idx_plus = build_id.find('+');
    if (idx_plus != build_id.npos)
    {
        // Parse what is behind the '+'. If there is a number, then it is a build number after the label, and full build ID is shown.
        int commit_after_label;
        if (!boost::starts_with(build_id.data() + idx_plus + 1, "UNKNOWN") &&
            (build_id.at(idx_plus + 1) == '-' ||
             sscanf(build_id.data() + idx_plus + 1, "%d-", &commit_after_label) == 0))
        {
            // It is a release build.
            build_id.erase(build_id.begin() + idx_plus, build_id.end());
#if defined(_WIN32) && !defined(_WIN64)
            // People are using 32bit slicer on a 64bit machine by mistake. Make it explicit.
            build_id += " 32 bit";
#endif
        }
    }

    title += wxString(build_id);

    if (wxGetApp().opengl_initialized())
    {
        const std::string &gpu = OpenGLManager::get_gl_info().get_renderer();
        if (!gpu.empty())
            title += " [" + gpu + "]";
    }

    SetTitle(title);
}

static wxString GetTooltipForSettingsButton(PrinterTechnology pt)
{
    std::string tooltip = _u8L("Switch to Settings") + "\n" + "[" + shortkey_ctrl_prefix() + "2] - " +
                          _u8L("Print Settings Tab") + "\n" + "[" + shortkey_ctrl_prefix() + "3] - " +
                          (pt == ptFFF ? _u8L("Filament Settings Tab") : _u8L("Material Settings Tab")) + "\n" + "[" +
                          shortkey_ctrl_prefix() + "4] - " + _u8L("Printer Settings Tab");
    return from_u8(tooltip);
}

void MainFrame::update_topbars()
{
    if (wxGetApp().is_gcode_viewer())
        return;

    const bool show_login = !wxGetApp().app_config->has("show_login_button") ||
                            wxGetApp().app_config->get_bool("show_login_button");
    m_tmp_top_bar->ShowUserAccount(show_login);
    m_tabpanel->ShowUserAccount(show_login);
}

void MainFrame::set_callbacks_for_topbar_menus()
{
    m_bar_menus.set_workspaces_menu_callbacks([]() -> int { return wxGetApp().get_mode(); },
                                              [](/*ConfigOptionMode*/ int mode) -> void { wxGetApp().save_mode(mode); },
                                              [](/*ConfigOptionMode*/ int mode) -> std::string
                                              { return wxGetApp().get_mode_btn_color(mode); });

    m_bar_menus.set_account_menu_callbacks(
        []() -> void { wxGetApp().plater()->act_with_user_account(); },
        [this]() -> void
        {
            wxString preferences_item = _L("Show Log in button in application top bar");
            wxString msg = _L("preFlight will remember your choice.") + "\n\n" +
                           format_wxstr(_L("Visit \"Preferences\" and check \"%1%\"\nto changes your choice."),
                                        preferences_item);

            MessageDialog msg_dlg(this, msg, _L("preFlight: Don't ask me again"), wxOK | wxCANCEL | wxICON_INFORMATION);
            if (msg_dlg.ShowModal() == wxID_OK)
            {
                wxGetApp().app_config->set("show_login_button", "0");

                m_bar_menus.RemoveHideLoginItem();
                update_topbars();
            }
        },
        []() -> TopBarMenus::UserAccountInfo { return TopBarMenus::UserAccountInfo(); });

    // we need "Hide Log in button" menu item only till "show_login_button" wasn't changed
    if (wxGetApp().app_config->has("show_login_button"))
        m_bar_menus.RemoveHideLoginItem();
}

void MainFrame::init_tabpanel()
{
    wxGetApp().update_ui_colours_from_appconfig();

    set_callbacks_for_topbar_menus();

    if (wxGetApp().is_editor())
    {
        m_tmp_top_bar = new TopBar(this, &m_bar_menus, [this]() -> void { select_tab(); });
        m_tmp_top_bar->SetFont(DSKY::wxGetApp().normal_font());
        m_tmp_top_bar->Hide();
    }

    // Create modern tab bar
    m_modern_tabbar = new ModernTabBar(this);
    m_modern_tabbar->SetFont(DSKY::wxGetApp().normal_font());

    // Keep old tabpanel for compatibility but hide it
    m_tabpanel = new TopBar(this, &m_bar_menus);
    m_tabpanel->SetFont(DSKY::wxGetApp().normal_font());
    m_tabpanel->Hide();
    m_settings_dialog.set_tabpanel(m_tabpanel);

    m_tabpanel->Bind(wxEVT_BOOKCTRL_PAGE_CHANGED,
                     [this](wxBookCtrlEvent &e)
                     {
                         if (int old_selection = e.GetOldSelection();
                             old_selection != wxNOT_FOUND &&
                             old_selection < static_cast<int>(m_tabpanel->GetPageCount()))
                         {
                             Tab *old_tab = dynamic_cast<Tab *>(m_tabpanel->GetPage(old_selection));
                             if (old_tab)
                                 old_tab->validate_custom_gcodes();
                         }

#ifndef __APPLE__
                         on_tab_change_rename_reload_item(e.GetSelection());
#endif // !__APPLE__

                         wxWindow *panel = m_tabpanel->GetCurrentPage();
                         Tab *tab = dynamic_cast<Tab *>(panel);

                         // There shouldn't be a case, when we try to select a tab, which doesn't support a printer technology
                         if (panel == nullptr ||
                             (tab != nullptr && !tab->supports_printer_technology(m_plater->printer_technology())))
                             return;

                         // temporary fix - WebViewPanel is not inheriting from Tab -> would jump to select Plater
                         if (panel && !tab)
                             return;

                         auto &tabs_list = wxGetApp().tabs_list;
                         if (tab && std::find(tabs_list.begin(), tabs_list.end(), tab) != tabs_list.end())
                         {
                             // On GTK, the wxEVT_NOTEBOOK_PAGE_CHANGED event is triggered
                             // before the MainFrame is fully set up.
                             tab->OnActivate();
                             m_last_selected_tab = m_tabpanel->GetSelection();
                         }
                         else
                             select_tab(size_t(0)); // select Plater
                     });

    m_plater = new Plater(this, this);
    wxGetApp().plater_ = m_plater;
    m_plater->Hide();

    if (wxGetApp().is_editor())
        create_preset_tabs();

    if (m_modern_tabbar && wxGetApp().is_editor())
    {
        // Add Prepare button
        m_modern_tabbar->AddButton(ModernTabBar::TAB_PREPARE, _L("Prepare"),
                                   [this]()
                                   {
                                       if (m_plater)
                                       {
                                           bool was_hidden = !m_plater->IsShown();
                                           if (was_hidden)
                                           {
                                               // Hide all tab pages
                                               for (size_t i = 0; i < m_tabpanel->GetPageCount(); ++i)
                                               {
                                                   m_tabpanel->GetPage(i)->Hide();
                                               }
                                               // Show plater
                                               m_plater->Show();
                                           }
                                           // If slicing is in progress, show the Preview progress animation
                                           // instead of the static 3D platter
                                           if (m_plater->is_slicing())
                                               m_plater->select_view_3D("Preview");
                                           else
                                               m_plater->select_view_3D("3D");
                                           // Recalculate layout so the canvas resizes to current window dimensions
                                           if (was_hidden)
                                               Layout();
                                       }
                                   });

        // Add Preview button
        m_modern_tabbar->AddButton(ModernTabBar::TAB_PREVIEW, _L("Preview"),
                                   [this]()
                                   {
                                       if (m_plater)
                                       {
                                           bool was_hidden = !m_plater->IsShown();
                                           if (was_hidden)
                                           {
                                               // Hide all tab pages
                                               for (size_t i = 0; i < m_tabpanel->GetPageCount(); ++i)
                                               {
                                                   m_tabpanel->GetPage(i)->Hide();
                                               }
                                               // Show plater
                                               m_plater->Show();
                                           }
                                           m_plater->select_view_3D("Preview");
                                           // Recalculate layout so the canvas resizes to current window dimensions
                                           if (was_hidden)
                                               Layout();
                                       }
                                   });

        // Add Settings dropdown button (combines Print Settings, Filaments, Printers)
        m_modern_tabbar->AddSettingsDropdownButton(
            [this](ModernTabBar::TabType type)
            {
                // Hide plater
                m_plater->Hide();

                Preset::Type preset_type;
                switch (type)
                {
                case ModernTabBar::TAB_PRINT_SETTINGS:
                    preset_type = Preset::TYPE_PRINT;
                    break;
                case ModernTabBar::TAB_FILAMENTS:
                    preset_type = Preset::TYPE_FILAMENT;
                    break;
                case ModernTabBar::TAB_PRINTERS:
                    preset_type = Preset::TYPE_PRINTER;
                    break;
                default:
                    return;
                }

                // Find and show only the selected tab content
                for (size_t i = 0; i < m_tabpanel->GetPageCount(); ++i)
                {
                    wxWindow *page = m_tabpanel->GetPage(i);
                    if (Tab *tab = dynamic_cast<Tab *>(page))
                    {
                        if (tab->type() == preset_type)
                        {
                            // Hide all pages first
                            for (size_t j = 0; j < m_tabpanel->GetPageCount(); ++j)
                            {
                                m_tabpanel->GetPage(j)->Hide();
                            }
                            // Show only this page
                            page->Show();
                            m_tabpanel->SetSelection(i);
                            break;
                        }
                    }
                }
                Layout();
            });

        // Initially disable Preview button
        m_modern_tabbar->EnableTab(ModernTabBar::TAB_PREVIEW, false);

        m_modern_tabbar->AddSliceButton(
            // Slice callback
            [this]()
            {
                if (m_plater)
                {
                    // Ignore clicks while slicing is already in progress
                    if (m_plater->is_slicing())
                        return;

                    // Ensure plater is visible (may be hidden when on settings tabs)
                    if (!m_plater->IsShown())
                    {
                        for (size_t i = 0; i < m_tabpanel->GetPageCount(); ++i)
                            m_tabpanel->GetPage(i)->Hide();
                        m_plater->Show();
                        Layout();
                    }
                    m_modern_tabbar->EnableTab(ModernTabBar::TAB_PREVIEW, true);
                    m_modern_tabbar->SelectTab(ModernTabBar::TAB_PREVIEW);
                    m_plater->reslice();
                }
            },
            // Export callback
            [this]()
            {
                if (m_plater)
                {
                    m_plater->export_gcode(false);
                }
            });
        m_modern_tabbar->SetSendToPrinterCallback(
            [this]()
            {
                if (m_plater)
                {
                    m_plater->send_gcode();
                }
            });
        m_modern_tabbar->SetExportToScriptCallback(
            [this]()
            {
                if (m_plater)
                {
                    m_plater->export_to_script();
                }
            });
    }

    if (m_plater)
    {
        // load initial config
        auto full_config = wxGetApp().preset_bundle->full_config();
        m_plater->on_config_change(full_config);

        // Show a correct number of filament fields.
        if (full_config.has("nozzle_diameter"))
        {
            m_plater->sidebar().set_extruders_count(
                full_config.option<ConfigOptionFloats>("nozzle_diameter")->values.size());
        }

        if (wxGetApp().is_editor())
            m_tmp_top_bar->SetSettingsButtonTooltip(GetTooltipForSettingsButton(m_plater->printer_technology()));
    }
}

#ifdef WIN32
void MainFrame::register_win32_callbacks()
{
    //static GUID GUID_DEVINTERFACE_USB_DEVICE  = { 0xA5DCBF10, 0x6530, 0x11D2, 0x90, 0x1F, 0x00, 0xC0, 0x4F, 0xB9, 0x51, 0xED };
    //static GUID GUID_DEVINTERFACE_DISK        = { 0x53f56307, 0xb6bf, 0x11d0, 0x94, 0xf2, 0x00, 0xa0, 0xc9, 0x1e, 0xfb, 0x8b };
    //static GUID GUID_DEVINTERFACE_VOLUME      = { 0x71a27cdd, 0x812a, 0x11d0, 0xbe, 0xc7, 0x08, 0x00, 0x2b, 0xe2, 0x09, 0x2f };
    static GUID GUID_DEVINTERFACE_HID = {0x4D1E55B2, 0xF16F, 0x11CF, 0x88, 0xCB, 0x00, 0x11, 0x11, 0x00, 0x00, 0x30};

    // Register USB HID (Human Interface Devices) notifications to trigger the 3DConnexion enumeration.
    DEV_BROADCAST_DEVICEINTERFACE NotificationFilter = {0};
    NotificationFilter.dbcc_size = sizeof(DEV_BROADCAST_DEVICEINTERFACE);
    NotificationFilter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
    NotificationFilter.dbcc_classguid = GUID_DEVINTERFACE_HID;
    m_hDeviceNotify = ::RegisterDeviceNotification(this->GetHWND(), &NotificationFilter, DEVICE_NOTIFY_WINDOW_HANDLE);

    // or register for file handle change?
    //      DEV_BROADCAST_HANDLE NotificationFilter = { 0 };
    //      NotificationFilter.dbch_size = sizeof(DEV_BROADCAST_HANDLE);
    //      NotificationFilter.dbch_devicetype = DBT_DEVTYP_HANDLE;

    // Using Win32 Shell API to register for media insert / removal events.
    LPITEMIDLIST ppidl;
    if (SHGetSpecialFolderLocation(this->GetHWND(), CSIDL_DESKTOP, &ppidl) == NOERROR)
    {
        SHChangeNotifyEntry shCNE;
        shCNE.pidl = ppidl;
        shCNE.fRecursive = TRUE;
        // Returns a positive integer registration identifier (ID).
        // Returns zero if out of memory or in response to invalid parameters.
        m_ulSHChangeNotifyRegister = SHChangeNotifyRegister(
            this->GetHWND(),  // Hwnd to receive notification
            SHCNE_DISKEVENTS, // Event types of interest (sources)
            SHCNE_MEDIAINSERTED | SHCNE_MEDIAREMOVED,
            //SHCNE_UPDATEITEM,                                                     // Events of interest - use SHCNE_ALLEVENTS for all events
            WM_USER_MEDIACHANGED,                // Notification message to be sent upon the event
            1,                                   // Number of entries in the pfsne array
            &shCNE);                             // Array of SHChangeNotifyEntry structures that
                                                 // contain the notifications. This array should
                                                 // always be set to one when calling SHChnageNotifyRegister
                                                 // or SHChangeNotifyDeregister will not work properly.
        assert(m_ulSHChangeNotifyRegister != 0); // Shell notification failed
    }
    else
    {
        // Failed to get desktop location
        assert(false);
    }

    {
        static constexpr int device_count = 1;
        RAWINPUTDEVICE devices[device_count] = {0};
        // multi-axis mouse (SpaceNavigator, etc.)
        devices[0].usUsagePage = 0x01;
        devices[0].usUsage = 0x08;
        if (!RegisterRawInputDevices(devices, device_count, sizeof(RAWINPUTDEVICE)))
            BOOST_LOG_TRIVIAL(error) << "RegisterRawInputDevices failed";
    }
}
#endif // _WIN32

#ifdef _WIN32
WXLRESULT MainFrame::MSWWindowProc(WXUINT message, WXWPARAM wParam, WXLPARAM lParam)
{
    // The native menu is detached, so Windows cannot refresh an item before an accelerator reaches it.
    // The owning menu is refreshed here, as showing it would, before wx judges the item's enabled state.
    if (message == WM_COMMAND && HIWORD(wParam) == 1 && lParam == 0)
    {
        if (wxMenuItem *item = FindItemInMenuBar((signed short) LOWORD(wParam)))
        {
            if (wxMenu *menu = item->GetMenu())
                menu->UpdateUI(GetEventHandler());
        }
    }
    return DPIFrame::MSWWindowProc(message, wParam, lParam);
}
#endif // _WIN32

void MainFrame::create_preset_tabs()
{
    add_created_tab(new TabPrint(m_tabpanel), "cog");
    add_created_tab(new TabFilament(m_tabpanel), "spool");
    add_created_tab(new TabPrinter(m_tabpanel), "printer");
}

void MainFrame::on_account_login(const std::string & /*token*/) {}
void MainFrame::on_account_will_refresh() {}
void MainFrame::on_account_did_refresh(const std::string & /*token*/) {}
void MainFrame::on_account_logout() {}

void MainFrame::add_connect_webview_tab() {}
void MainFrame::remove_connect_webview_tab() {}

void MainFrame::show_connect_tab(const wxString & /*url*/) {}
// void MainFrame::show_printables_tab(const std::string& url)
// {
//      if (!m_printables_webview_added) {
//         return;
//     }
//     // we have to set next url first, than show the tab
//     // printables_tab has to reload on show everytime
//     // so it is not possible load_url right after show
//     m_printables_webview->set_load_default_url_on_next_error(true);
//     m_printables_webview->set_next_show_url(url);
//     m_tabpanel->SetSelection(m_tabpanel->FindPage(m_printables_webview));
// }
// void MainFrame::add_printables_webview_tab()
// {
//     if (m_printables_webview_added) {
//         return;
//     }
//
//     int n = m_tabpanel->FindPage(wxGetApp().get_tab(Preset::TYPE_PRINTER)) + 1;
//     wxWindow* page = m_printables_webview;
//     const wxString text(L"Printables");
//     const std::string bmp_name = "";
//     m_tabpanel->InsertNewPage(n, page, text, bmp_name, false);
//     m_printables_webview->set_create_browser();
//     m_printables_webview_added = true;
// }
//
// // no longer needed?
// void MainFrame::remove_printables_webview_tab()
// {
//     if (!m_printables_webview_added) {
//         return;
//     }
//     int n = m_tabpanel->FindPage(m_printables_webview);
//     if (m_tabpanel->GetSelection() == n)
//         m_tabpanel->SetSelection(0);
//     m_tabpanel->RemovePage(size_t(n));
//     m_printables_webview_added = false;
//     m_printables_webview->destroy_browser();
// }

void MainFrame::show_printer_webview_tab(DynamicPrintConfig *dpc)
{
    // No physical printer selected - remove existing tab
    if (!dpc)
    {
        remove_printer_webview_tab();
        return;
    }

    // The web view and the connection check log in with the password the system store holds; the
    // printer's own config keeps "stored". A store that cannot be read is logged, not shown: this
    // runs on every printer selection.
    const std::string printer_name = wxGetApp().preset_bundle->physical_printers.get_selected_printer_name();
    m_printer_webview_config = PhysicalPrinter::with_stored_credentials(
        *dpc, [&printer_name](std::string &user, std::string &password)
        { return load_secret(printer_name, "printhost_password", user, password, false); });
    dpc = &m_printer_webview_config;

    // A Klipper printer's web interface may live apart from Moonraker; uploads keep using the print host
    std::string url = PhysicalPrinter::web_interface_host(*dpc);
    if (url.find("http://") != 0 && url.find("https://") != 0)
        url = "http://" + url;
    wxString wx_url = from_u8(url);

    // Null-safe auth option access (raw dynamic_cast can return nullptr)
    auto auth_opt = dpc->option<ConfigOptionEnum<AuthorizationType>>("printhost_authorization_type");

    // If the tab already exists in the mode the settings ask for, update auth/URL in place.
    // Destroying and recreating a wxWebView while WebKit is mid-navigation
    // can trigger use-after-free crashes in WebKit2GTK on some GPU drivers.
    // A mode change (the browser preference, or the embedded view failing for the session)
    // falls through and rebuilds the tab.
    if (m_printer_webview_tab_added && m_printer_webview_built_for_embed == printer_webview_embed_wanted())
    {
        if (auth_opt && auth_opt->value == AuthorizationType::atKeyPassword)
            set_printer_webview_api_key(dpc->opt_string("printhost_apikey"));
        else
            set_printer_webview_credentials(dpc->opt_string("printhost_user"), dpc->opt_string("printhost_password"));

        if (wx_url != m_printer_url)
        {
            m_printer_url = wx_url;
            if (m_printer_webview_panel)
                m_printer_webview_panel->LoadURL(wx_url);
        }

        if (m_modern_tabbar)
        {
            // The tab is reused across physical printer switches, so its label follows the selection
            m_modern_tabbar->SetPrinterWebViewName(
                from_u8(wxGetApp().preset_bundle->physical_printers.get_selected_printer_name()));
            m_modern_tabbar->SetPrinterConfig(dpc);
        }

        return;
    }

    remove_printer_webview_tab();

    if (auth_opt && auth_opt->value == AuthorizationType::atKeyPassword)
        set_printer_webview_api_key(dpc->opt_string("printhost_apikey"));
    else
        set_printer_webview_credentials(dpc->opt_string("printhost_user"), dpc->opt_string("printhost_password"));

    add_printer_webview_tab(wx_url);
}

void MainFrame::add_printer_webview_tab(const wxString &url)
{
    if (m_printer_webview_tab_added)
        return;

    if (!m_content_panel)
        return;

    // Store URL for external browser fallback
    m_printer_url = url;

    // Get printer name and config from physical_printers
    auto &phys_printers = wxGetApp().preset_bundle->physical_printers;
    wxString printer_name = from_u8(phys_printers.get_selected_printer_name());
    // The selected printer's config with its stored password filled in (show_printer_webview_tab)
    DynamicPrintConfig *dpc = &m_printer_webview_config;

    // On Linux without working EGL (VMs, RDP, software renderers, etc.),
    // WebKit2GTK's GPU process calls abort() during EGL initialization.
    // Probe EGL before creating the WebView to avoid a fatal crash.
    // Fall back to opening the URL in the system's default browser.
    // The browser preference and a content process that died twice this session both mean no
    // embedded view; the tab then opens the system browser
    bool webview_available = printer_webview_embed_wanted();
    m_printer_webview_built_for_embed = webview_available;
#ifdef __linux__
    if (webview_available)
    {
        // Quick check: no render node means no GPU at all
        namespace fs = boost::filesystem;
        bool has_render_node = false;
        if (fs::exists("/dev/dri"))
        {
            for (auto &entry : fs::directory_iterator("/dev/dri"))
            {
                if (entry.path().filename().string().find("renderD") == 0)
                {
                    has_render_node = true;
                    break;
                }
            }
        }
        if (!has_render_node)
        {
            webview_available = false;
            BOOST_LOG_TRIVIAL(warning) << "PrinterWebView: No GPU render node detected (/dev/dri/renderD* missing). "
                                       << "Embedded printer webview disabled - use external browser instead.";
        }

        // Render node exists but EGL might still be broken (e.g. VM with SVGA3D).
        // Probe EGL to verify it actually works before letting WebKit use it.
        if (webview_available)
        {
            bool egl_works = false;
            void *egl_lib = dlopen("libEGL.so.1", RTLD_LAZY);
            if (egl_lib)
            {
                // EGL types: EGLDisplay = void*, EGLBoolean = unsigned int
                typedef void *(*eglGetDisplay_fn)(void *);
                typedef unsigned int (*eglInitialize_fn)(void *, int *, int *);
                typedef unsigned int (*eglTerminate_fn)(void *);

                auto get_display = (eglGetDisplay_fn) dlsym(egl_lib, "eglGetDisplay");
                auto initialize = (eglInitialize_fn) dlsym(egl_lib, "eglInitialize");
                auto terminate = (eglTerminate_fn) dlsym(egl_lib, "eglTerminate");

                if (get_display && initialize && terminate)
                {
                    void *display = get_display(nullptr); // EGL_DEFAULT_DISPLAY
                    if (display)                          // EGL_NO_DISPLAY = nullptr
                    {
                        int major = 0, minor = 0;
                        if (initialize(display, &major, &minor))
                        {
                            egl_works = true;
                            terminate(display);
                        }
                    }
                }
                dlclose(egl_lib);
            }

            if (!egl_works)
            {
                webview_available = false;
                BOOST_LOG_TRIVIAL(warning) << "PrinterWebView: EGL display initialization failed. "
                                           << "Embedded printer webview disabled - use external browser instead.";
            }
        }
    }
#endif

    if (webview_available)
    {
        // Create the PrinterWebViewPanel
        m_printer_webview_panel = new PrinterWebViewPanel(m_content_panel);
        if (m_printer_webview_panel->IsLoaded())
        {
            m_content_panel->GetSizer()->Add(m_printer_webview_panel, 1, wxEXPAND);
            m_printer_webview_panel->Hide(); // Initially hidden

            // A content process that dies takes the page with it; the handler reloads once and
            // hands the tab to the system browser if it dies again.
            m_printer_webview_panel->SetTerminationHandler([this](const std::string &reason)
                                                           { on_printer_webview_terminated(reason); });

            // Set authentication on panel before loading URL
            if (dpc)
            {
                auto auth_opt = dpc->option<ConfigOptionEnum<AuthorizationType>>("printhost_authorization_type");
                if (auth_opt && auth_opt->value == AuthorizationType::atKeyPassword)
                {
                    m_printer_webview_panel->SetAPIKey(dpc->opt_string("printhost_apikey"));
                }
                else
                {
                    m_printer_webview_panel->SetCredentials(dpc->opt_string("printhost_user"),
                                                            dpc->opt_string("printhost_password"));
                }
            }
        }
        else
        {
            // Webview backend failed to initialize
            m_printer_webview_panel->Destroy();
            m_printer_webview_panel = nullptr;
            webview_available = false;
            BOOST_LOG_TRIVIAL(warning) << "PrinterWebView: WebView backend failed to initialize. "
                                       << "Embedded printer webview disabled.";
        }
    }

    // Add tab to ModernTabBar with callback - works regardless of webview availability
    // (shows printer name + connection status dot)
    if (m_modern_tabbar)
    {
        if (m_printer_webview_panel)
        {
            // Webview available: clicking tab shows embedded webview
            m_modern_tabbar->ShowPrinterWebViewTab(printer_name, [this]() { show_printer_webview_content(); });
        }
        else
        {
            // No webview: clicking tab opens URL in default browser directly
            // (skip the hyperlink suppression dialog, the user explicitly clicked the printer tab)
            m_modern_tabbar->ShowPrinterWebViewTab(printer_name,
                                                   [this]()
                                                   {
                                                       if (!m_printer_url.empty())
                                                           wxLaunchDefaultBrowser(m_printer_url);
                                                   });
        }

        // Connection checker works regardless of webview
        m_modern_tabbar->SetPrinterConfig(dpc);
    }

    // Load URL in webview if available
    if (m_printer_webview_panel)
        m_printer_webview_panel->LoadURL(url);

    m_printer_webview_tab_added = true;
}

void MainFrame::remove_printer_webview_tab()
{
    if (!m_printer_webview_tab_added)
        return;

    // Hide tab from ModernTabBar
    if (m_modern_tabbar)
    {
        m_modern_tabbar->HidePrinterWebViewTab();
    }

    // Remove and destroy panel
    if (m_printer_webview_panel)
    {
        // If webview was shown, make sure to show something else first
        if (m_printer_webview_panel->IsShown())
        {
            hide_printer_webview_content();
        }

        if (m_content_panel && m_content_panel->GetSizer())
        {
            m_content_panel->GetSizer()->Detach(m_printer_webview_panel);
        }
        m_printer_webview_panel->Destroy();
        m_printer_webview_panel = nullptr;
    }

    m_printer_url.clear();
    m_printer_webview_tab_added = false;
}

void MainFrame::set_printer_webview_api_key(const std::string &key)
{
    if (m_printer_webview_panel)
    {
        m_printer_webview_panel->SetAPIKey(key);
    }
}

void MainFrame::set_printer_webview_credentials(const std::string &usr, const std::string &psk)
{
    if (m_printer_webview_panel)
    {
        m_printer_webview_panel->SetCredentials(usr, psk);
    }
}

bool MainFrame::is_any_webview_selected()
{
    if (m_modern_tabbar && m_modern_tabbar->HasPrinterWebViewTab())
    {
        return m_modern_tabbar->IsSelected(ModernTabBar::TAB_PRINTER_WEBVIEW);
    }
    return false;
}

void MainFrame::reload_selected_webview()
{
    if (is_any_webview_selected() && m_printer_webview_panel)
    {
        m_printer_webview_panel->Reload();
    }
}

void MainFrame::show_printer_webview_content()
{
    if (!m_printer_webview_panel || !m_content_panel)
        return;

    // Navigating to the printer web view closes the search dialog if it is open
    if (Search::SearchDialog *dlg = m_searcher.get_dialog(); dlg && dlg->IsShown())
        dlg->Hide();

    // Hide all children of m_content_panel except the webview panel
    wxWindowList &children = m_content_panel->GetChildren();
    for (wxWindow *child : children)
    {
        if (child != m_printer_webview_panel)
        {
            child->Hide();
        }
    }

    // Show webview panel
    m_printer_webview_panel->Show();
    m_printer_webview_panel->OnBecameVisible();
    m_content_panel->Layout();
}

void MainFrame::hide_printer_webview_content()
{
    if (!m_printer_webview_panel)
        return;

    m_printer_webview_panel->Hide();

    // Show plater by default (other tabs will be shown by their respective callbacks)
    if (m_plater)
        m_plater->Show();

    if (m_content_panel)
        m_content_panel->Layout();
}

bool MainFrame::printer_webview_embed_wanted() const
{
    return !m_printer_webview_embed_failed && !wxGetApp().app_config->get_bool("printer_webview_external_browser");
}

void MainFrame::on_printer_webview_terminated(const std::string &reason)
{
    DBG_COUNT_LOAD("PRINTER_WEBVIEW_PROCESS_TERMINATED");

    // One death is recoverable: the content process relaunches on the next load. A second one
    // within a minute means the view cannot hold the page, and the tab gives it to the browser.
    const auto now = std::chrono::steady_clock::now();
    const bool repeated = m_printer_webview_last_termination != std::chrono::steady_clock::time_point{} &&
                          now - m_printer_webview_last_termination < std::chrono::minutes(1);
    m_printer_webview_last_termination = now;

    if (!repeated)
    {
        BOOST_LOG_TRIVIAL(warning) << "PrinterWebView: web process terminated (" << reason << "); reloading.";
        // Called from inside the backend's signal dispatch: the load starts on the next event-loop pass
        CallAfter(
            [this]()
            {
                if (m_printer_webview_panel && !m_printer_url.empty())
                    m_printer_webview_panel->LoadURL(m_printer_url);
            });
        return;
    }

    BOOST_LOG_TRIVIAL(warning) << "PrinterWebView: web process terminated (" << reason
                               << ") twice in a minute; the printer tab opens the external browser from now on.";
    m_printer_webview_embed_failed = true;

    // The view is torn down on the next event-loop pass, never underneath the emitter. The tab is
    // rebuilt in browser mode (Prepare is selected if the printer tab was) and, if the user was
    // looking at the page, it opens in the browser.
    CallAfter(
        [this]()
        {
            if (!m_printer_webview_panel)
                return;
            const bool was_visible = m_printer_webview_panel->IsShown();
            const wxString url = m_printer_url;

            remove_printer_webview_tab();
            show_printer_webview_tab(wxGetApp().preset_bundle->physical_printers.get_selected_printer_config());

            if (was_visible && !url.empty())
                wxLaunchDefaultBrowser(url);
        });
}

void MainFrame::on_tab_change_rename_reload_item(int /*new_tab*/)
{
    if (!m_tabpanel)
    {
        return;
    }
    m_menu_item_reload->SetItemLabel(_L("Re&load from Disk") + "\tF5");
    m_menu_item_reload->SetHelp(_L("Reload the plater from disk"));
}

bool MainFrame::reload_item_condition_cb()
{
    return is_any_webview_selected() ? true : !m_plater->model().objects.empty();
}
void MainFrame::reload_item_function_cb()
{
    is_any_webview_selected() ? reload_selected_webview() : m_plater->reload_all_from_disk();
}

void DSKY::MainFrame::refresh_account_menu(bool avatar /* = false */)
{
    // Update User name in TopBar
    m_bar_menus.UpdateAccountMenu();

    m_tabpanel->GetTopBarItemsCtrl()->UpdateAccountButton(avatar);
    m_tmp_top_bar->GetTopBarItemsCtrl()->UpdateAccountButton(avatar);
}

void MainFrame::add_created_tab(Tab *panel, const std::string &bmp_name /*= ""*/)
{
    panel->create_preset_tab();

    const auto printer_tech = wxGetApp().preset_bundle->printers.get_edited_preset().printer_technology();

    if (panel->supports_printer_technology(printer_tech))
        m_tabpanel->AddNewPage(panel, panel->title(), bmp_name);

    if (m_content_panel && m_layout == ESettingsLayout::Old)
    {
        panel->Reparent(m_content_panel);
        m_content_panel->GetSizer()->Add(panel, 1, wxEXPAND);
        panel->Hide();
    }
}

bool MainFrame::is_active_and_shown_tab(Tab *tab)
{
    int page_id = m_tabpanel->FindPage(tab);

    if (m_tabpanel->GetSelection() != page_id)
        return false;

    if (m_layout == ESettingsLayout::Dlg)
        return m_settings_dialog.IsShown();

    return true;
}

bool MainFrame::can_start_new_project() const
{
    // New Project is the way out of a calibration test, whose plate may be empty
    return m_plater && (m_plater->is_calibration_open() || !m_plater->get_project_filename(".3mf").IsEmpty() ||
                        GetTitle().StartsWith('*') || wxGetApp().has_current_preset_changes() ||
                        !m_plater->model().objects.empty());
}

bool MainFrame::can_save() const
{
    // A calibration test is never saved
    return (m_plater != nullptr) && !m_plater->is_calibration_open() &&
           !m_plater->canvas3D()->get_gizmos_manager().is_in_editing_mode(false) && m_plater->is_project_dirty();
}

bool MainFrame::can_save_as() const
{
    // A calibration test is never saved, so ending one asks nothing about saving
    return (m_plater != nullptr) && !m_plater->is_calibration_open() &&
           !m_plater->canvas3D()->get_gizmos_manager().is_in_editing_mode(false);
}

void MainFrame::save_project()
{
    save_project_as(m_plater->get_project_filename(".3mf"));
}

bool MainFrame::save_project_as(const wxString &filename)
{
    // A process a fault has damaged never writes the user's project
    if (Luminary::crash::tainted())
        return false;
    // Refused while a calibration test is open, before the save dialog
    if (m_plater != nullptr && m_plater->calibration_refuses("save_project"))
        return false;
    // A recovery copy is never saved over by name (Ctrl+S, the close prompt's Save): its first save is a Save As
    const bool ask = m_plater != nullptr && m_plater->is_recovery_copy_open();
#ifdef PREFLIGHT_TEST_HOOKS
    // The test hooks' dismissal cannot answer the system file dialog: the save is declined, so a close goes on
    if (ask && auto_dismiss_dialogs())
        return false;
#endif
    bool ret = (m_plater != nullptr) ? m_plater->export_3mf(ask ? boost::filesystem::path() : into_path(filename))
                                     : false;
    if (ret)
    {
        // Make a copy of the active presets for detecting changes in preset values.
        wxGetApp().update_saved_preset_from_current_preset();
        // Save the names of active presets and project specific config into ProjectDirtyStateManager.
        // Reset ProjectDirtyStateManager's state as saved, mark active UndoRedo step as saved with project.
        m_plater->reset_project_dirty_after_save();
    }
    return ret;
}

bool MainFrame::can_export_model() const
{
    return (m_plater != nullptr) && !m_plater->model().objects.empty();
}

bool MainFrame::can_export_toolpaths() const
{
    return (m_plater != nullptr) && (m_plater->printer_technology() == ptFFF) && m_plater->is_preview_shown() &&
           m_plater->is_preview_loaded() && m_plater->has_toolpaths_to_export();
}

bool MainFrame::can_export_supports() const
{
    return false;
}

bool MainFrame::can_export_gcode() const
{
    if (m_plater == nullptr)
        return false;

    if (m_plater->model().objects.empty())
        return false;

    if (m_plater->is_export_gcode_scheduled())
        return false;

    return true;
}

bool MainFrame::can_send_gcode() const
{
    if (m_plater && !m_plater->model().objects.empty())
        if (const DynamicPrintConfig *cfg = wxGetApp().preset_bundle->physical_printers.get_selected_printer_config();
            cfg)
            if (const auto *print_host_opt = cfg->option<ConfigOptionString>("print_host"); print_host_opt)
                return !print_host_opt->value.empty();
    return false;
}

bool MainFrame::can_export_gcode_sd() const
{
    if (m_plater == nullptr)
        return false;

    if (m_plater->model().objects.empty())
        return false;

    if (m_plater->is_export_gcode_scheduled())
        return false;

    return wxGetApp().removable_drive_manager()->status().has_removable_drives;
}

bool MainFrame::can_eject() const
{
    return wxGetApp().removable_drive_manager()->status().has_eject;
}

bool MainFrame::can_slice() const
{
    return m_plater != nullptr && !m_plater->model().objects.empty();
}

bool MainFrame::can_change_view() const
{
    switch (m_layout)
    {
    default:
    {
        return false;
    }
    case ESettingsLayout::Dlg:
    {
        return true;
    }
    case ESettingsLayout::Old:
    {
        int page_id = m_tabpanel->GetSelection();
        return page_id != wxNOT_FOUND &&
               dynamic_cast<const DSKY::Plater *>(m_tabpanel->GetPage((size_t) page_id)) != nullptr;
    }
    case ESettingsLayout::GCodeViewer:
    {
        return true;
    }
    }
}

bool MainFrame::can_select() const
{
    return (m_plater != nullptr) && !m_plater->model().objects.empty();
}

bool MainFrame::can_deselect() const
{
    return (m_plater != nullptr) && !m_plater->is_selection_empty();
}

bool MainFrame::can_delete() const
{
    // The Preview shows the selection but does not edit the platter: the menu's Delete key removes nothing there
    return (m_plater != nullptr) && !m_plater->is_selection_empty() && !m_plater->is_preview_shown();
}

bool MainFrame::can_delete_all() const
{
    return (m_plater != nullptr) && !m_plater->model().objects.empty();
}

bool MainFrame::can_reslice() const
{
    return (m_plater != nullptr) && !m_plater->model().objects.empty();
}

void MainFrame::on_dpi_changed(const wxRect &suggested_rect)
{
    wxGetApp().update_fonts(this);
    this->SetFont(this->normal_font());

#ifdef _WIN32
    if (m_tmp_top_bar && m_tmp_top_bar->IsShown())
        m_tmp_top_bar->Rescale();
    m_tabpanel->Rescale();
#endif

    // update ModernTabBar for DPI scaling
    if (m_modern_tabbar)
        m_modern_tabbar->msw_rescale();

    // update CustomMenuBar for DPI scaling
    if (m_customMenuBar)
        m_customMenuBar->msw_rescale();

    // update Plater
    wxGetApp().plater()->msw_rescale();

    // update Tabs
    if (m_layout != ESettingsLayout::Dlg) // Do not update tabs if the Settings are in the separated dialog
        for (auto tab : wxGetApp().tabs_list)
            tab->msw_rescale();

    wxGetApp().searcher().dlg_msw_rescale();
}

void MainFrame::on_sys_color_changed()
{
    wxBusyCursor wait;

    // update label colors in respect to the system mode
    wxGetApp().init_ui_colours();

    // Refresh ImGui colors to match new theme
    if (wxGetApp().imgui())
        wxGetApp().imgui()->refresh_style();

    if (wxGetApp().is_gcode_viewer())
    {
        MenuFactory::sys_color_changed(m_menubar);
        return;
    }

    // but if there are some ui colors in appconfig, they have to be applied
    wxGetApp().update_ui_colours_from_appconfig();
#ifdef __WXMSW__
    wxGetApp().UpdateDarkUI(m_tabpanel);
    wxGetApp().UpdateDarkUI(m_tmp_top_bar);
#endif
    m_tabpanel->OnColorsChanged();
    m_tmp_top_bar->OnColorsChanged();

    // update Plater
    wxGetApp().plater()->sys_color_changed();

    // update Tabs
    for (Tab *tab : wxGetApp().tabs_list)
        tab->sys_color_changed();

    // if (m_printables_webview)
    //     m_printables_webview->sys_color_changed();
    MenuFactory::sys_color_changed(m_menubar);

    this->Refresh();

    wxGetApp().searcher().dlg_sys_color_changed();
}

void MainFrame::update_mode_markers()
{
    // update markers in common mode sizer
    m_tmp_top_bar->UpdateModeMarkers();
    m_tabpanel->UpdateModeMarkers();

    // update mode markers in tabs
    for (auto tab : wxGetApp().tabs_list)
        tab->update_mode_markers();
}

// On Windows the text after a tab in a menu label becomes a frame-wide accelerator. The non-breaking
// space makes that text unparsable, so the key stays with the window that has the focus (the 3D view,
// the object list, a text field) while the menu still shows the shortcut. sep_live keeps the
// accelerator for an item the frame itself must run.
#ifdef _MSC_VER
static const wxString sep = L"\t\u00A0";
static const wxString sep_space = L"\u00A0";
static const wxString sep_live = L"\t";
#else
static const wxString sep = " - ";
static const wxString sep_space = "";
static const wxString sep_live = " - ";
#endif

static void append_about_menu_item(wxMenu *target_menu, int insert_pos = wxNOT_FOUND)
{
    if (wxGetApp().is_editor())
        append_menu_item(
            target_menu, wxID_ANY, wxString::Format(_L("&About %s"), PREFLIGHT_APP_NAME), _L("Show about dialog"),
            [](wxCommandEvent &) { DSKY::about(); }, nullptr, nullptr, []() { return true; }, nullptr, insert_pos);
    else
        append_menu_item(
            target_menu, wxID_ANY, wxString::Format(_L("&About %s"), GCODEVIEWER_APP_NAME), _L("Show about dialog"),
            [](wxCommandEvent &) { DSKY::about(); }, nullptr, nullptr, []() { return true; }, nullptr, insert_pos);
}

#ifdef __APPLE__
static void init_macos_application_menu(wxMenuBar *menu_bar, MainFrame *main_frame)
{
    wxMenu *apple_menu = menu_bar->OSXGetAppleMenu();
    if (apple_menu != nullptr)
    {
        append_about_menu_item(apple_menu, 0);

        // On macOS the quit command does not emit window close events, so close the frame here.
        // wx bug: https://trac.wxwidgets.org/ticket/18328
        apple_menu->Bind(wxEVT_MENU, [main_frame](wxCommandEvent &) { main_frame->Close(); }, wxID_EXIT);
    }
}
#endif // __APPLE__

static wxMenu *generate_help_menu()
{
    wxMenu *helpMenu = new wxMenu();

    append_menu_item(helpMenu, wxID_ANY, wxString::Format(_L("%s &Website"), PREFLIGHT_APP_NAME),
                     wxString::Format(_L("Open the %s website in your browser"), PREFLIGHT_APP_NAME),
                     [](wxCommandEvent &)
                     { wxGetApp().open_browser_with_warning_dialog("https://preflight3d.com/", nullptr, false); });
    // // TRN Item from "Help" menu
    // append_menu_item(helpMenu, wxID_ANY, wxString::Format(_L("&Quick Start"), PREFLIGHT_APP_NAME),
    //     wxString::Format(_L("Open the %s website in your browser"), PREFLIGHT_APP_NAME),
    // First print help link removed
    // // TRN Item from "Help" menu
    // append_menu_item(helpMenu, wxID_ANY, wxString::Format(_L("Sample &G-codes and Models"), PREFLIGHT_APP_NAME),
    //     wxString::Format(_L("Open the %s website in your browser"), PREFLIGHT_APP_NAME),
    // Sample G-codes help link removed
    // helpMenu->AppendSeparator();
    // Drivers download link removed
    helpMenu->AppendSeparator();
    append_menu_item(helpMenu, wxID_ANY, _L("Software &Releases"),
                     _L("Open the software releases page in your browser"),
                     [](wxCommandEvent &)
                     {
                         wxGetApp().open_browser_with_warning_dialog("https://github.com/oozebot/preFlight/releases",
                                                                     nullptr, false);
                     });
    // The editor's only, and only when this release has notes; the file does not change while the app runs
    if (wxGetApp().is_editor() && wxGetApp().has_release_notes())
        append_menu_item(helpMenu, wxID_ANY, _L("I&mportant Changes"), wxEmptyString,
                         [](wxCommandEvent &) { wxGetApp().release_notes(); });
    helpMenu->AppendSeparator();
    append_menu_item(helpMenu, wxID_ANY, _L("System &Info"), _L("Show system information"),
                     [](wxCommandEvent &) { wxGetApp().system_info(); });
    append_menu_item(helpMenu, wxID_ANY, _L("Show &Configuration Folder"),
                     _L("Show user configuration folder (datadir)"),
                     [](wxCommandEvent &) { DSKY::desktop_open_datadir_folder(); });
    append_menu_item(helpMenu, wxID_ANY, _L("Report an I&ssue"),
                     wxString::Format(_L("Report an issue on %s"), PREFLIGHT_APP_NAME),
                     [](wxCommandEvent &)
                     {
                         wxGetApp().open_browser_with_warning_dialog("https://github.com/oozebot/preFlight/issues/new",
                                                                     nullptr, false);
                     });
#ifndef __APPLE__
    append_about_menu_item(helpMenu);
#endif // __APPLE__
    // append_menu_item(helpMenu, wxID_ANY, _L("Show Tip of the Day")
    // #if 0//debug
    //     + "\tCtrl+Shift+T"
    // #endif
    //     ,_L("Opens Tip of the day notification in bottom right corner or shows another tip if already opened."),
    //     [](wxCommandEvent&) { wxGetApp().plater()->get_notification_manager()->push_hint_notification(false); });
    // helpMenu->AppendSeparator();
    append_menu_item(helpMenu, wxID_ANY, _L("Keyboard Shortcuts") + "\tF1",
                     _L("Show the list of the keyboard shortcuts"),
                     [](wxCommandEvent &) { wxGetApp().keyboard_shortcuts(); });
#if ENABLE_THUMBNAIL_GENERATOR_DEBUG
    helpMenu->AppendSeparator();
    append_menu_item(helpMenu, wxID_ANY, "DEBUG gcode thumbnails",
                     "DEBUG ONLY - read the selected gcode file and generates png for the contained thumbnails",
                     [](wxCommandEvent &) { wxGetApp().gcode_thumbnails_debug(); });
#endif // ENABLE_THUMBNAIL_GENERATOR_DEBUG

    return helpMenu;
}

static void add_common_view_menu_items(wxMenu *view_menu, MainFrame *mainFrame,
                                       std::function<bool(void)> can_change_view)
{
    // The digit keys are handled by the 3D view on the Prepare and Preview tabs; the labels show them
    // as shortcuts without installing accelerators.
    append_menu_item(
        view_menu, wxID_ANY, _L("Iso") + sep + "0", _L("Iso View"), [mainFrame](wxCommandEvent &)
        { mainFrame->select_view("iso"); }, "", nullptr, [can_change_view]() { return can_change_view(); }, mainFrame);
    view_menu->AppendSeparator();
    //TRN Main menu: View->Top
    append_menu_item(
        view_menu, wxID_ANY, _L("Top") + sep + "1", _L("Top View"), [mainFrame](wxCommandEvent &)
        { mainFrame->select_view("top"); }, "", nullptr, [can_change_view]() { return can_change_view(); }, mainFrame);
    //TRN Main menu: View->Bottom
    append_menu_item(
        view_menu, wxID_ANY, _L("Bottom") + sep + "2", _L("Bottom View"),
        [mainFrame](wxCommandEvent &) { mainFrame->select_view("bottom"); }, "", nullptr,
        [can_change_view]() { return can_change_view(); }, mainFrame);
    append_menu_item(
        view_menu, wxID_ANY, _L("Front") + sep + "3", _L("Front View"),
        [mainFrame](wxCommandEvent &) { mainFrame->select_view("front"); }, "", nullptr,
        [can_change_view]() { return can_change_view(); }, mainFrame);
    append_menu_item(
        view_menu, wxID_ANY, _L("Rear") + sep + "4", _L("Rear View"), [mainFrame](wxCommandEvent &)
        { mainFrame->select_view("rear"); }, "", nullptr, [can_change_view]() { return can_change_view(); }, mainFrame);
    append_menu_item(
        view_menu, wxID_ANY, _L("Left") + sep + "5", _L("Left View"), [mainFrame](wxCommandEvent &)
        { mainFrame->select_view("left"); }, "", nullptr, [can_change_view]() { return can_change_view(); }, mainFrame);
    append_menu_item(
        view_menu, wxID_ANY, _L("Right") + sep + "6", _L("Right View"),
        [mainFrame](wxCommandEvent &) { mainFrame->select_view("right"); }, "", nullptr,
        [can_change_view]() { return can_change_view(); }, mainFrame);
}

wxMenu *MainFrame::create_calibration_menu()
{
    // The entries are the files of the release's table, each read from this folder. The files of one test are the
    // objects of its submenu, and the tests of one family are the entries of the family's submenu, where a test of
    // several files has its own submenu inside the family's. A file that is
    // missing or refused fails and is counted by calibration_menu_entries: in a test's own submenu it keeps its place
    // while another file of the test reads, and otherwise it gets a line after the tests that says it cannot be opened.
    const boost::filesystem::path folder = m_plater->calibration_menu_folder();
    // The menu's items are ordered as the system orders names in the language the application runs in
    const CalibrationLabelOrder collated = [](const std::string &a, const std::string &b)
    {
        return wxUILocale::GetCurrent().CompareStrings(from_u8(a), from_u8(b), wxCompare_CaseInsensitive) < 0;
    };
    m_calibration_menu = calibration_menu_entries(folder.string(), calibration_supported_tests(),
                                                  m_plater->calibration_language(), collated);
    m_calibration_menu_items.clear();

    wxMenu *menu = new wxMenu();
    m_calibration_menu_root = menu;
    // The submenus open for the entry before, outermost first. The entries of one submenu stand together in the list,
    // so each submenu is appended once, titled by the family or the test, at the place of its first entry.
    std::vector<wxMenu *> open;
    for (size_t i = 0; i < m_calibration_menu.size(); ++i)
    {
        const CalibrationMenuEntry &entry = m_calibration_menu[i];
        const std::vector<std::string> labels = calibration_menu_submenus(entry);
        // The entry before stands in every submenu the two share, so no more than those are kept open
        open.resize(i > 0 ? calibration_menu_shared(m_calibration_menu[i - 1], entry) : 0);
        while (open.size() < labels.size())
        {
            wxMenu *submenu = new wxMenu();
            append_submenu(open.empty() ? menu : open.back(), submenu, wxID_ANY, from_u8(labels[open.size()]), "");
            open.push_back(submenu);
        }
        // No entry is greyed: a change of printer can make a test usable. Every entry opens its test by its id with its
        // object's number, and so does an entry that cannot be opened: its file is read again when it is picked, so it
        // opens if it reads now, and otherwise a box names the file and says why.
        m_calibration_menu_items.push_back(append_menu_item(
            open.empty() ? menu : open.back(), wxID_ANY, from_u8(entry.label), "",
            [this, id = entry.id, object = entry.object_number](wxCommandEvent &)
            {
                if (m_plater != nullptr)
                    m_plater->open_calibration_test(id, object);
            },
            "", nullptr, []() { return true; }, this));
    }
    return menu;
}

#ifdef PREFLIGHT_TEST_HOOKS
// Finds item in menu or in its submenus at any depth. Where it is found, place ends with the item's place among the
// items that are not separators at each depth from menu inward, and passed holds the submenus' items walked through.
static bool calibration_place_of(const wxMenu &menu, const wxMenuItem *item, std::vector<int> &place,
                                 std::vector<const wxMenuItem *> &passed)
{
    int k = 0;
    for (const wxMenuItem *inner : menu.GetMenuItems())
    {
        if (inner->IsSeparator())
            continue;
        if (inner == item)
        {
            place.push_back(k);
            return true;
        }
        if (const wxMenu *sub = inner->GetSubMenu(); sub != nullptr)
        {
            place.push_back(k);
            passed.push_back(inner);
            if (calibration_place_of(*sub, item, place, passed))
                return true;
            place.pop_back();
            passed.pop_back();
        }
        ++k;
    }
    return false;
}

// The separators in menu and in its submenus at any depth
static int calibration_separators_in(const wxMenu &menu)
{
    int count = 0;
    for (const wxMenuItem *inner : menu.GetMenuItems())
    {
        if (inner->IsSeparator())
            ++count;
        else if (const wxMenu *sub = inner->GetSubMenu(); sub != nullptr)
            count += calibration_separators_in(*sub);
    }
    return count;
}

std::string MainFrame::calibration_menu_probe() const
{
    const auto text = [](const std::string &value)
    {
        return "\"" + escape_json_string(value) + "\"";
    };
    const auto yes_no = [](bool value)
    {
        return std::string(value ? "\"yes\"" : "\"no\"");
    };
    const auto drawn_of = [](const wxString &label)
    {
#ifdef __APPLE__
        // The Mac draws no menu of its own: the native one shows the label's text, && as one &
        return into_u8(wxMenuItem::GetLabelText(label));
#else
        // The drawn menu reads this text as it builds its own item from it
        return into_u8(CustomMenuItem(wxID_ANY, label).displayLabel);
#endif
    };
    // The text the menu shows an item from: on the Mac the item's whole label, elsewhere the text the drawn menu builds
    // its own item from, so that the probe reads a submenu's item as the drawn menu does
    const auto source_of = [](const wxMenuItem &item)
    {
#ifdef __APPLE__
        return item.GetItemLabel();
#else
        return CustomMenuItem::SourceLabel(item);
#endif
    };
    // Where an item stands, found by walking the menus from the Calibration menu: its place among the items that are
    // not separators at each depth, outermost first, -1 past the item's own depth; with the submenus' items passed
    struct Place
    {
        std::vector<int> at;
        std::vector<const wxMenuItem *> submenu_items;
    };
    const auto place_of = [this](const wxMenuItem *item)
    {
        Place place;
        if (item != nullptr && m_calibration_menu_root != nullptr)
            calibration_place_of(*m_calibration_menu_root, item, place.at, place.submenu_items);
        if (place.at.size() < 3)
            place.at.resize(3, -1);
        return place;
    };
    std::string entries = "[";
    for (size_t i = 0; i < m_calibration_menu.size(); ++i)
    {
        const CalibrationMenuEntry &entry = m_calibration_menu[i];
        const wxMenuItem *item = i < m_calibration_menu_items.size() ? m_calibration_menu_items[i] : nullptr;
        const wxString label = item != nullptr ? source_of(*item) : from_u8(entry.label);
        const Place place = place_of(item);
        std::string at;
        for (const int k : place.at)
            at += std::string(at.empty() ? "" : ", ") + std::to_string(k);
        std::string drawn_path;
        for (const wxMenuItem *submenu_item : place.submenu_items)
            drawn_path += std::string(drawn_path.empty() ? "" : ", ") + text(drawn_of(source_of(*submenu_item)));
        entries += std::string(i > 0 ? ", " : "") + "{\"label\": " + text(entry.label) +
                   ", \"label_drawn\": " + text(drawn_of(label)) + ", \"file\": " + text(entry.path) +
                   ", \"id\": " + text(entry.id) + ", \"object\": " + std::to_string(entry.object_number) +
                   ", \"version\": " + text(entry.version) + ", \"failed\": " + yes_no(entry.failed) +
                   ", \"code\": " + text(entry.failed ? entry.refused.code : std::string()) +
                   ", \"family\": " + text(entry.family) + ", \"family_label\": " + text(entry.family_label) +
                   ", \"submenu\": " + text(entry.group) + ", \"submenu_label\": " + text(entry.group_label) +
                   ", \"place\": [" + at + "], \"drawn_path\": [" + drawn_path + "]}";
    }
    entries += "]";
    // The Calibration menu's own separators, each by the count of the menu's items that are not separators in front of
    // it, as a place counts them; and the separators inside its submenus at every depth together
    std::string separators = "[";
    int separators_inside = 0;
    if (m_calibration_menu_root != nullptr)
    {
        int k = 0;
        for (const wxMenuItem *top : m_calibration_menu_root->GetMenuItems())
        {
            if (top->IsSeparator())
            {
                separators += std::string(separators.size() > 1 ? ", " : "") + std::to_string(k);
                continue;
            }
            if (const wxMenu *sub = top->GetSubMenu(); sub != nullptr)
                separators_inside += calibration_separators_in(*sub);
            ++k;
        }
    }
    separators += "]";
    return ", \"entries\": " + entries + ", \"separators\": " + separators +
           ", \"separators_inside\": " + std::to_string(separators_inside);
}

bool MainFrame::calibration_menu_run(const std::string &file_name)
{
    if (file_name.empty())
        return false;
    wxMenuItem *item = nullptr;
    for (size_t i = 0; item == nullptr && i < m_calibration_menu.size() && i < m_calibration_menu_items.size(); ++i)
        if (m_calibration_menu[i].file_name == file_name)
            item = m_calibration_menu_items[i];
    if (item == nullptr || item->GetMenu() == nullptr)
        return false;
    // The item's state as its condition gives it now: a disabled item is sent nothing
    item->GetMenu()->UpdateUI(GetEventHandler());
    if (!item->IsEnabled())
        return false;
    // The item's command goes to its menu and then to the frame
    item->GetMenu()->SendEvent(item->GetId());
    return true;
}

std::string MainFrame::drawn_menu_probe() const
{
    const auto text = [](const wxString &value)
    {
        return "\"" + escape_json_string(into_u8(value)) + "\"";
    };
    const auto rect_of = [](const wxRect &rect)
    {
        return "[" + std::to_string(rect.x) + ", " + std::to_string(rect.y) + ", " + std::to_string(rect.width) + ", " +
               std::to_string(rect.height) + "]";
    };
    // The client area of the display the frame stands on, or of the first display where none is found
    wxRect screen;
    if (wxDisplay::GetCount() > 0)
    {
        const int found = wxDisplay::GetFromWindow(this);
        screen = wxDisplay(found == wxNOT_FOUND || found >= (int) wxDisplay::GetCount() ? 0u : unsigned(found))
                     .GetClientArea();
    }
    // The test the plate holds, as the plate's probe reads it
    std::string open;
    if (m_plater != nullptr)
        if (const CalibrationPtr &calibration = m_plater->model().calibration(); calibration != nullptr)
            open = calibration->recipe().id + "#" + std::to_string(calibration->recipe().object_number);
    // The bar's entries, and the chain of the one whose menu is shown
    std::string bar;
    std::string menus;
    bool shown = false;
    if (m_customMenuBar != nullptr)
        for (const CustomMenuBar::DrawnEntry &entry : m_customMenuBar->DrawnEntries())
        {
            bar += std::string(bar.empty() ? "" : ", ") + "{\"label\": " + text(entry.label) +
                   ", \"rect\": " + rect_of(entry.rect) + "}";
            // A menu not yet opened has no window, and wx reports such a window as shown
            if (shown || entry.menu == nullptr || entry.menu->GetHandle() == nullptr || !entry.menu->IsShown())
                continue;
            shown = true;
            for (const CustomMenu::DrawnMenu &menu : entry.menu->DrawnChain())
            {
                std::string items;
                for (const CustomMenu::DrawnItem &item : menu.items)
                    items += std::string(items.empty() ? "" : ", ") + "{\"label\": " + text(item.label) +
                             ", \"rect\": " + rect_of(item.rect) +
                             ", \"submenu\": " + (item.submenu ? "\"yes\"" : "\"no\"") + "}";
                menus += std::string(menus.empty() ? "" : ", ") + "{\"rect\": " + rect_of(menu.rect) +
                         ", \"marked\": " + std::to_string(menu.marked) + ", \"items\": [" + items + "]}";
            }
        }
    return "\"frame\": " + rect_of(GetScreenRect()) + ", \"screen\": " + rect_of(screen) + ", \"open\": \"" +
           escape_json_string(open) + "\", \"bar\": [" + bar + "], \"menus\": [" + menus + "]";
}
#endif

void MainFrame::init_menubar_as_editor()
{
#ifdef __APPLE__
    wxMenuBar::SetAutoWindowMenu(false);
#endif

    // File menu
    wxMenu *fileMenu = new wxMenu;
    {
        append_menu_item(
            fileMenu, wxID_ANY, _L("&New Project") + "\tCtrl+N", _L("Start a new project"),
            [this](wxCommandEvent &)
            {
                if (m_plater)
                    m_plater->new_project();
            },
            "", nullptr, [this]() { return m_plater != nullptr && can_start_new_project(); }, this);
        append_menu_item(
            fileMenu, wxID_ANY, _L("&Open Project") + dots + "\tCtrl+O", _L("Open a project file"),
            [this](wxCommandEvent &)
            {
                if (m_plater)
                    m_plater->load_project();
            },
            "open", nullptr, [this]() { return m_plater != nullptr; }, this);

        wxMenu *recent_projects_menu = new wxMenu();
        wxMenuItem *recent_projects_submenu = append_submenu(fileMenu, recent_projects_menu, wxID_ANY,
                                                             _L("Recent projects"), "");
        m_recent_projects.UseMenu(recent_projects_menu);
        Bind(
            wxEVT_MENU,
            [this](wxCommandEvent &evt)
            {
                size_t file_id = evt.GetId() - wxID_FILE1;
                wxString filename = m_recent_projects.GetHistoryFile(file_id);
                if (wxFileExists(filename))
                {
                    if (wxGetApp().can_load_project())
                        m_plater->load_project(filename);
                }
                else
                {
                    //wxMessageDialog msg(this, _L("The selected project is no longer available.\nDo you want to remove it from the recent projects list?"), _L("Error"), wxYES_NO | wxYES_DEFAULT);
                    MessageDialog msg(
                        this,
                        _L("The selected project is no longer available.\nDo you want to remove it from the recent projects list?"),
                        _L("Error"), wxYES_NO | wxYES_DEFAULT);
                    if (msg.ShowModal() == wxID_YES)
                    {
                        m_recent_projects.RemoveFileFromHistory(file_id);
                        std::vector<std::string> recent_projects;
                        size_t count = m_recent_projects.GetCount();
                        for (size_t i = 0; i < count; ++i)
                        {
                            recent_projects.push_back(into_u8(m_recent_projects.GetHistoryFile(i)));
                        }
                        wxGetApp().app_config->set_recent_projects(recent_projects);
                        refresh_recent_projects_menu();
                    }
                }
            },
            wxID_FILE1, wxID_FILE9);

        std::vector<std::string> recent_projects = wxGetApp().app_config->get_recent_projects();
        std::reverse(recent_projects.begin(), recent_projects.end());
        for (const std::string &project : recent_projects)
        {
            m_recent_projects.AddFileToHistory(from_u8(project));
        }

        Bind(
            wxEVT_UPDATE_UI, [this](wxUpdateUIEvent &evt) { evt.Enable(m_recent_projects.GetCount() > 0); },
            recent_projects_submenu->GetId());

        append_menu_item(
            fileMenu, wxID_ANY, _L("&Save Project") + "\tCtrl+S", _L("Save current project file"),
            [this](wxCommandEvent &) { save_project(); }, "save", nullptr,
            [this]() { return m_plater != nullptr && can_save(); }, this);
#ifdef __APPLE__
        append_menu_item(
            fileMenu, wxID_ANY, _L("Save Project &as") + dots + "\tCtrl+Shift+S", _L("Save current project file as"),
#else
        append_menu_item(
            fileMenu, wxID_ANY, _L("Save Project &as") + dots + "\tCtrl+Alt+S", _L("Save current project file as"),
#endif // __APPLE__
            [this](wxCommandEvent &) { save_project_as(); }, "save", nullptr,
            [this]() { return m_plater != nullptr && can_save_as(); }, this);

        fileMenu->AppendSeparator();

        wxMenu *import_menu = new wxMenu();
        append_menu_item(
            import_menu, wxID_ANY, _L("Import STL/3MF/STEP/OBJ/AM&F") + dots + "\tCtrl+I", _L("Load a model"),
            [this](wxCommandEvent &)
            {
                if (m_plater)
                    m_plater->add_model();
            },
            "import_plater", nullptr, [this]() { return m_plater != nullptr; }, this);

        append_menu_item(
            import_menu, wxID_ANY, _L("Import STL (Imperial Units)"), _L("Load an model saved with imperial units"),
            [this](wxCommandEvent &)
            {
                if (m_plater)
                    m_plater->add_model(true);
            },
            "import_plater", nullptr, [this]() { return m_plater != nullptr; }, this);

        append_menu_item(
            import_menu, wxID_ANY, _L("Import ZIP Archive") + dots, _L("Load a ZIP archive"),
            [this](wxCommandEvent &)
            {
                if (m_plater)
                    m_plater->import_zip_archive();
            },
            "import_plater", nullptr, [this]() { return m_plater != nullptr; }, this);

        import_menu->AppendSeparator();
        append_menu_item(
            import_menu, wxID_ANY, _L("Import &Config") + dots + "\tCtrl+L", _L("Load exported configuration file"),
            [this](wxCommandEvent &) { load_config_file(); }, "import_config", nullptr, []() { return true; }, this);
        append_menu_item(
            import_menu, wxID_ANY, _L("Import Config from &Project") + dots + "\tCtrl+Alt+L",
            _L("Load configuration from project file"),
            [this](wxCommandEvent &)
            {
                if (m_plater)
                    m_plater->extract_config_from_project();
            },
            "import_config", nullptr, []() { return true; }, this);
        import_menu->AppendSeparator();
        append_menu_item(
            import_menu, wxID_ANY, _L("Import Config &Bundle") + dots, _L("Load presets from a bundle"),
            [this](wxCommandEvent &) { load_configbundle(); }, "import_config_bundle", nullptr, []() { return true; },
            this);
        append_menu_item(
            import_menu, wxID_ANY, _L("Import &OrcaSlicer Bundle") + dots,
            _L("Import printer/filament/process profiles from an OrcaSlicer bundle"), [this](wxCommandEvent &)
            { import_orca_bundle(this); }, "import_config_bundle", nullptr, []() { return true; }, this);
        append_submenu(fileMenu, import_menu, wxID_ANY, _L("&Import"), "");

        wxMenu *export_menu = new wxMenu();
        wxMenuItem *item_export_gcode = append_menu_item(
            export_menu, wxID_ANY, _L("Export &G-code") + dots + "\tCtrl+G", _L("Export current plate as G-code"),
            [this](wxCommandEvent &)
            {
                if (m_plater)
                    m_plater->export_gcode(false);
            },
            "export_gcode", nullptr, [this]() { return can_export_gcode(); }, this);
        m_changeable_menu_items.push_back(item_export_gcode);
        wxMenuItem *item_send_gcode = append_menu_item(
            export_menu, wxID_ANY, _L("S&end G-code") + dots + "\tCtrl+Shift+G",
            _L("Send to print current plate as G-code"),
            [this](wxCommandEvent &)
            {
                if (m_plater)
                    m_plater->send_gcode();
            },
            "export_gcode", nullptr, [this]() { return can_send_gcode(); }, this);
        m_changeable_menu_items.push_back(item_send_gcode);
        append_menu_item(
            export_menu, wxID_ANY, _L("Export G-code to SD Card / Flash Drive") + dots + "\tCtrl+U",
            _L("Export current plate as G-code to SD card / Flash drive"),
            [this](wxCommandEvent &)
            {
                if (m_plater)
                    m_plater->export_gcode(true);
            },
            "export_to_sd", nullptr, [this]() { return can_export_gcode_sd(); }, this);
        export_menu->AppendSeparator();
        append_menu_item(
            export_menu, wxID_ANY, _L("Export Plate as &STL/OBJ") + dots, _L("Export current plate as STL/OBJ"),
            [this](wxCommandEvent &)
            {
                if (m_plater)
                    m_plater->export_stl_obj();
            },
            "export_plater", nullptr, [this]() { return can_export_model(); }, this);
        append_menu_item(
            export_menu, wxID_ANY, _L("Export Plate as STL/OBJ &Including Supports") + dots,
            _L("Export current plate as STL/OBJ including supports"),
            [this](wxCommandEvent &)
            {
                if (m_plater)
                    m_plater->export_stl_obj(true);
            },
            "export_plater", nullptr, [this]() { return can_export_supports(); }, this);
        export_menu->AppendSeparator();
        append_menu_item(
            export_menu, wxID_ANY, _L("Export &Toolpaths as OBJ") + dots, _L("Export toolpaths as OBJ"),
            [this](wxCommandEvent &)
            {
                if (m_plater)
                    m_plater->export_toolpaths_to_obj();
            },
            "export_plater", nullptr, [this]() { return can_export_toolpaths(); }, this);
        export_menu->AppendSeparator();
        append_menu_item(
            export_menu, wxID_ANY, _L("Export &Config") + dots + "\tCtrl+E", _L("Export current configuration to file"),
            [this](wxCommandEvent &) { export_config(); }, "export_config", nullptr, []() { return true; }, this);
        append_menu_item(
            export_menu, wxID_ANY, _L("Export Config &Bundle") + dots, _L("Export all presets to file"),
            [this](wxCommandEvent &) { export_configbundle(); }, "export_config_bundle", nullptr, []() { return true; },
            this);
        append_menu_item(
            export_menu, wxID_ANY, _L("Export Config Bundle With Physical Printers") + dots,
            _L("Export all presets including physical printers to file"), [this](wxCommandEvent &)
            { export_configbundle(true); }, "export_config_bundle", nullptr, []() { return true; }, this);
        append_submenu(fileMenu, export_menu, wxID_ANY, _L("&Export"), "");

        wxMenu *convert_menu = new wxMenu();
        append_menu_item(
            convert_menu, wxID_ANY, _L("Convert ASCII G-code to &binary") + dots,
            _L("Convert a G-code file from ASCII to binary format"),
            [this](wxCommandEvent &)
            {
                if (m_plater != nullptr)
                    m_plater->convert_gcode_to_binary();
            },
            "convert_file", nullptr, []() { return true; }, this);
        append_menu_item(
            convert_menu, wxID_ANY, _L("Convert binary G-code to &ASCII") + dots,
            _L("Convert a G-code file from binary to ASCII format"),
            [this](wxCommandEvent &)
            {
                if (m_plater != nullptr)
                    m_plater->convert_gcode_to_ascii();
            },
            "convert_file", nullptr, []() { return true; }, this);
        append_submenu(fileMenu, convert_menu, wxID_ANY, _L("&Convert"), "");

        append_menu_item(
            fileMenu, wxID_ANY, _L("Ejec&t SD Card / Flash Drive") + dots + "\tCtrl+T",
            _L("Eject SD card / Flash drive after the G-code was exported to it."),
            [this](wxCommandEvent &)
            {
                if (m_plater)
                    m_plater->eject_drive();
            },
            "eject_sd", nullptr, [this]() { return can_eject(); }, this);

        fileMenu->AppendSeparator();

        m_menu_item_reslice_now = append_menu_item(
            fileMenu, wxID_ANY, _L("(Re)Slice No&w") + "\tCtrl+R", _L("Start new slicing process"),
            [this](wxCommandEvent &) { reslice_now(); }, "re_slice", nullptr,
            [this]() { return m_plater != nullptr && can_reslice(); }, this);
        fileMenu->AppendSeparator();
        append_menu_item(
            fileMenu, wxID_ANY, _L("&Repair STL file") + dots, _L("Automatically repair an STL file"),
            [this](wxCommandEvent &) { repair_stl(); }, "wrench", nullptr, []() { return true; }, this);
        fileMenu->AppendSeparator();
        append_menu_item(
            fileMenu, wxID_ANY, _L("&G-code Preview") + dots, _L("Open G-code viewer"),
            [this](wxCommandEvent &) { start_new_gcodeviewer_open_file(this); }, "", nullptr);
        fileMenu->AppendSeparator();
#ifdef _WIN32
        append_menu_item(
            fileMenu, wxID_EXIT, _L("E&xit"), wxString::Format(_L("Exit %s"), PREFLIGHT_APP_NAME),
#else
        append_menu_item(
            fileMenu, wxID_EXIT, _L("&Quit"), wxString::Format(_L("Quit %s"), PREFLIGHT_APP_NAME),
#endif
            [this](wxCommandEvent &) { Close(false); }, "exit");
    }

    // Edit menu
    wxMenu *editMenu = nullptr;
    if (m_plater != nullptr)
    {
        editMenu = new wxMenu();
#ifdef __APPLE__
        // Backspace sign
        wxString hotkey_delete = "\u232b";
#else
        wxString hotkey_delete = "Del";
#endif
        append_menu_item(
            editMenu, wxID_ANY, _L("&Select All") + sep + DSKY::shortkey_ctrl_prefix() + sep_space + "A",
            _L("Selects all objects"), [this](wxCommandEvent &) { m_plater->select_all(); }, "", nullptr,
            [this]() { return can_select(); }, this);
        append_menu_item(
            editMenu, wxID_ANY, _L("D&eselect All") + sep + "Esc", _L("Deselects all objects"), [this](wxCommandEvent &)
            { m_plater->deselect_all(); }, "", nullptr, [this]() { return can_deselect(); }, this);
        editMenu->AppendSeparator();
        append_menu_item(
            editMenu, wxID_ANY, _L("&Delete Selected") + sep + hotkey_delete, _L("Deletes the current selection"),
            [this](wxCommandEvent &)
            {
                // The item's enabled state can be older than the selection when the command runs
                if (can_delete())
                    m_plater->remove_selected();
            },
            "remove_menu", nullptr, [this]() { return can_delete(); }, this);
        // Ctrl+Del stays a frame accelerator so it runs this item and asks for confirmation
        append_menu_item(
            editMenu, wxID_ANY, _L("Delete &All") + sep_live + DSKY::shortkey_ctrl_prefix() + hotkey_delete,
            _L("Deletes all objects"), [this](wxCommandEvent &) { m_plater->reset_with_confirm(); }, "delete_all_menu",
            nullptr, [this]() { return can_delete_all(); }, this);

        editMenu->AppendSeparator();
        append_menu_item(
            editMenu, wxID_ANY, _L("&Undo") + sep + DSKY::shortkey_ctrl_prefix() + sep_space + "Z", _L("Undo"),
            [this](wxCommandEvent &) { m_plater->undo(); }, "undo_menu", nullptr,
            [this]() { return m_plater->can_undo(); }, this);
        append_menu_item(
            editMenu, wxID_ANY, _L("&Redo") + sep + DSKY::shortkey_ctrl_prefix() + sep_space + "Y", _L("Redo"),
            [this](wxCommandEvent &) { m_plater->redo(); }, "redo_menu", nullptr,
            [this]() { return m_plater->can_redo(); }, this);

        editMenu->AppendSeparator();
        append_menu_item(
            editMenu, wxID_ANY, _L("&Copy") + sep + DSKY::shortkey_ctrl_prefix() + sep_space + "C",
            _L("Copy selection to clipboard"), [this](wxCommandEvent &) { m_plater->copy_selection_to_clipboard(); },
            "copy_menu", nullptr, [this]() { return m_plater->can_copy_to_clipboard(); }, this);
        append_menu_item(
            editMenu, wxID_ANY, _L("&Paste") + sep + DSKY::shortkey_ctrl_prefix() + sep_space + "V",
            _L("Paste clipboard"), [this](wxCommandEvent &) { m_plater->paste_from_clipboard(); }, "paste_menu",
            nullptr, [this]() { return m_plater->can_paste_from_clipboard(); }, this);

        editMenu->AppendSeparator();
#ifdef __APPLE__
        append_menu_item(
            editMenu, wxID_ANY, _L("Re&load from Disk") + dots + "\tCtrl+Shift+R", _L("Reload the plater from disk"),
            [this](wxCommandEvent &) { m_plater->reload_all_from_disk(); }, "", nullptr,
            [this]() { return !m_plater->model().objects.empty(); }, this);
        m_menu_item_reload = append_menu_item(
            editMenu, wxID_ANY, _L("Re&load Web Content") + "\tF5", _L("Reload Web Content"), [this](wxCommandEvent &)
            { reload_selected_webview(); }, "", nullptr, [this]() { return is_any_webview_selected(); }, this);
#else
        m_menu_item_reload = append_menu_item(
            editMenu, wxID_ANY, _L("Re&load from Disk") + "\tF5", _L("Reload the plater from disk"),
            [this](wxCommandEvent &) { reload_item_function_cb(); }, "", nullptr,
            [this]() { return reload_item_condition_cb(); }, this);
#endif // __APPLE__

        editMenu->AppendSeparator();
        append_menu_item(
            editMenu, wxID_ANY, _L("Searc&h") + "\tCtrl+F", _L("Search in settings"), [this](wxCommandEvent &)
            { m_tabpanel->GetTopBarItemsCtrl()->TriggerSearch(); }, "search", nullptr, []() { return true; }, this);
    }

    // View menu
    wxMenu *viewMenu = nullptr;
    if (m_plater)
    {
        viewMenu = new wxMenu();
        add_common_view_menu_items(viewMenu, this, std::bind(&MainFrame::can_change_view, this));
        viewMenu->AppendSeparator();
        append_menu_item(
            viewMenu, wxID_ANY, _L("Shape Gallery"), _L("Open the dialog to modify shape gallery"),
            [this](wxCommandEvent &)
            {
                if (gallery_dialog()->show(true) == wxID_OK)
                {
                    wxArrayString input_files;
                    m_gallery_dialog->get_input_files(input_files);
                    if (!input_files.IsEmpty())
                        m_plater->sidebar().obj_list()->load_shape_object_from_gallery(input_files);
                }
            },
            "shape_gallery", nullptr, []() { return true; }, this);
        append_menu_item(
            viewMenu, wxID_ANY, _L("Print &Host Upload Queue") + "\tCtrl+J",
            _L("Display the Print Host Upload Queue window"), [this](wxCommandEvent &)
            { m_printhost_queue_dlg->Show(); }, "upload_queue", nullptr, []() { return true; }, this);
        viewMenu->AppendSeparator();
        append_menu_check_item(
            viewMenu, wxID_ANY, _L("Show &Labels") + "\tCtrl+Shift+E", _L("Show object/instance labels in 3D scene"),
            [this](wxCommandEvent &) { m_plater->show_view3D_labels(!m_plater->are_view3D_labels_shown()); }, this,
            [this]() { return m_plater->is_view3D_shown(); }, [this]() { return m_plater->are_view3D_labels_shown(); },
            this);
        append_menu_check_item(
            viewMenu, wxID_ANY, _L("&Collapse Sidebar") + sep + "Shift+" + sep_space + "Tab", _L("Collapse sidebar"),
            [this](wxCommandEvent &) { m_plater->collapse_sidebar(!m_plater->is_sidebar_collapsed()); }, this,
            []() { return true; }, [this]() { return m_plater->is_sidebar_collapsed(); }, this);
#ifndef __APPLE__
        // OSX adds its own menu item to toggle fullscreen.
        append_menu_check_item(
            viewMenu, wxID_ANY, _L("&Fullscreen") + "\t" + "F11", _L("Fullscreen"),
            [this](wxCommandEvent &)
            {
                this->ShowFullScreen(
                    !this->IsFullScreen(),
                    // wxFULLSCREEN_ALL: wxFULLSCREEN_NOMENUBAR | wxFULLSCREEN_NOTOOLBAR | wxFULLSCREEN_NOSTATUSBAR | wxFULLSCREEN_NOBORDER | wxFULLSCREEN_NOCAPTION
                    wxFULLSCREEN_NOSTATUSBAR | wxFULLSCREEN_NOBORDER | wxFULLSCREEN_NOCAPTION);
            },
            this, []() { return true; }, [this]() { return this->IsFullScreen(); }, this);
#endif // __APPLE__
    }

    // Calibration menu: the tests of the calibration folder, listed once at the start
    wxMenu *calibrationMenu = m_plater != nullptr ? create_calibration_menu() : nullptr;

    // Help menu
    auto helpMenu = generate_help_menu();

    // menubar
    // assign menubar to frame after appending items, otherwise special items
    // will not be handled correctly
    m_menubar = new wxMenuBar();
    m_menubar->SetFont(this->normal_font());
    m_menubar->Append(fileMenu, _L("&File"));
    if (editMenu)
        m_menubar->Append(editMenu, _L("&Edit"));
    if (viewMenu)
        m_menubar->Append(viewMenu, _L("&View"));
    // Right of View; its letter is A, since C is Configuration's
    if (calibrationMenu)
        m_menubar->Append(calibrationMenu, _L("C&alibration"));
    // Add additional menus from C++
    m_menubar->Append(wxGetApp().get_config_menu(this), _L("&Configuration"));
    m_menubar->Append(helpMenu, _L("&Help"));

    SetMenuBar(m_menubar);

#ifdef __APPLE__
    init_macos_application_menu(m_menubar, this);
#endif // __APPLE__

#ifndef __APPLE__
    // Hide native menu bar visually but keep it for keyboard accelerators
#ifdef _WIN32
    ::SetMenu(GetHWND(), NULL);
#else
    // On GTK, hide the native menu bar; accelerators still work via the attached GtkAccelGroup
    m_menubar->Show(false);
#endif

    // Create custom menu bar (fully themed popup menus)
    m_customMenuBar = new CustomMenuBar(this);
    m_customMenuBar->SetEventHandler(this);
    m_customMenuBar->Append(fileMenu, _L("&File"));
    if (editMenu)
        m_customMenuBar->Append(editMenu, _L("&Edit"));
    if (viewMenu)
        m_customMenuBar->Append(viewMenu, _L("&View"));
    if (calibrationMenu)
        m_customMenuBar->Append(calibrationMenu, _L("C&alibration"));
    m_customMenuBar->Append(wxGetApp().get_config_menu(this), _L("&Configuration"));
    m_customMenuBar->Append(helpMenu, _L("&Help"));
    m_customMenuBar->Hide(); // Will be shown in update_layout()
#endif                       // !__APPLE__
}

void MainFrame::open_menubar_item(const wxString &menu_name, const wxString &item_name)
{
    if (m_menubar == nullptr)
        return;
    // Get menu object from menubar
    int menu_index = m_menubar->FindMenu(menu_name);
    wxMenu *menu = m_menubar->GetMenu(menu_index);
    if (menu == nullptr)
    {
        BOOST_LOG_TRIVIAL(error) << "Mainframe open_menubar_item function couldn't find menu: " << menu_name;
        return;
    }
    // Get item id from menu
    int item_id = menu->FindItem(item_name);
    if (item_id == wxNOT_FOUND)
    {
        // try adding three dots char
        item_id = menu->FindItem(item_name + dots);
    }
    if (item_id == wxNOT_FOUND)
    {
        BOOST_LOG_TRIVIAL(error) << "Mainframe open_menubar_item function couldn't find item: " << item_name;
        return;
    }
    // wxEVT_MENU will trigger item
    wxPostEvent((wxEvtHandler *) menu, wxCommandEvent(wxEVT_MENU, item_id));
}

void MainFrame::init_menubar_as_gcodeviewer()
{
    wxMenu *fileMenu = new wxMenu;
    {
        append_menu_item(
            fileMenu, wxID_ANY, _L("&Open G-code") + dots + "\tCtrl+O", _L("Open a G-code file"),
            [this](wxCommandEvent &)
            {
                if (m_plater != nullptr)
                    m_plater->load_gcode();
            },
            "open", nullptr, [this]() { return m_plater != nullptr; }, this);
#ifdef __APPLE__
        append_menu_item(
            fileMenu, wxID_ANY, _L("Re&load from Disk") + dots + "\tCtrl+Shift+R", _L("Reload the plater from disk"),
            [this](wxCommandEvent &) { m_plater->reload_gcode_from_disk(); }, "", nullptr,
            [this]() { return !m_plater->get_last_loaded_gcode().empty(); }, this);
#else
        append_menu_item(
            fileMenu, wxID_ANY, _L("Re&load from Disk") + sep + "F5", _L("Reload the plater from disk"),
            [this](wxCommandEvent &) { m_plater->reload_gcode_from_disk(); }, "", nullptr,
            [this]() { return !m_plater->get_last_loaded_gcode().empty(); }, this);
#endif // __APPLE__
        fileMenu->AppendSeparator();
        append_menu_item(
            fileMenu, wxID_ANY, _L("Convert ASCII G-code to &binary") + dots,
            _L("Convert a G-code file from ASCII to binary format"),
            [this](wxCommandEvent &)
            {
                if (m_plater != nullptr)
                    m_plater->convert_gcode_to_binary();
            },
            "convert_file", nullptr, []() { return true; }, this);
        append_menu_item(
            fileMenu, wxID_ANY, _L("Convert binary G-code to &ASCII") + dots,
            _L("Convert a G-code file from binary to ASCII format"),
            [this](wxCommandEvent &)
            {
                if (m_plater != nullptr)
                    m_plater->convert_gcode_to_ascii();
            },
            "convert_file", nullptr, []() { return true; }, this);
        fileMenu->AppendSeparator();
        append_menu_item(
            fileMenu, wxID_ANY, _L("Export &Toolpaths as OBJ") + dots, _L("Export toolpaths as OBJ"),
            [this](wxCommandEvent &)
            {
                if (m_plater != nullptr)
                    m_plater->export_toolpaths_to_obj();
            },
            "export_plater", nullptr, [this]() { return can_export_toolpaths(); }, this);
        append_menu_item(
            fileMenu, wxID_ANY, _L("Open &preFlight") + dots, _L("Open preFlight"),
            [](wxCommandEvent &) { start_new_slicer(); }, "", nullptr, []() { return true; }, this);
        fileMenu->AppendSeparator();
        append_menu_item(fileMenu, wxID_EXIT, _L("&Quit"), wxString::Format(_L("Quit %s"), PREFLIGHT_APP_NAME),
                         [this](wxCommandEvent &) { Close(false); });
    }

    // View menu
    wxMenu *viewMenu = nullptr;
    if (m_plater != nullptr)
    {
        viewMenu = new wxMenu();
        add_common_view_menu_items(viewMenu, this, std::bind(&MainFrame::can_change_view, this));
    }

    // helpmenu
    auto helpMenu = generate_help_menu();

    m_menubar = new wxMenuBar();
    m_menubar->Append(fileMenu, _L("&File"));
    if (viewMenu != nullptr)
        m_menubar->Append(viewMenu, _L("&View"));
    // Add additional menus from C++
    m_menubar->Append(wxGetApp().get_config_menu(this), _L("&Configuration"));
    m_menubar->Append(helpMenu, _L("&Help"));
    SetMenuBar(m_menubar);

#ifdef __APPLE__
    init_macos_application_menu(m_menubar, this);
#endif // __APPLE__

#ifndef __APPLE__
    // Hide native menu bar visually but keep it for keyboard accelerators
#ifdef _WIN32
    ::SetMenu(GetHWND(), NULL);
#else
    // On GTK, hide the native menu bar; accelerators still work via the attached GtkAccelGroup
    m_menubar->Show(false);
#endif

    // Create custom menu bar (fully themed popup menus)
    m_customMenuBar = new CustomMenuBar(this);
    m_customMenuBar->SetEventHandler(this);
    m_customMenuBar->Append(fileMenu, _L("&File"));
    if (viewMenu != nullptr)
        m_customMenuBar->Append(viewMenu, _L("&View"));
    m_customMenuBar->Append(wxGetApp().get_config_menu(this), _L("&Configuration"));
    m_customMenuBar->Append(helpMenu, _L("&Help"));
    m_customMenuBar->Hide(); // Will be shown in update_layout()
#endif                       // !__APPLE__
}

void MainFrame::update_menubar()
{
    if (wxGetApp().is_gcode_viewer())
        return;

    const bool is_fff = plater()->printer_technology() == ptFFF;

    m_changeable_menu_items[miExport]->SetItemLabel((is_fff ? _L("Export &G-code") : _L("E&xport")) + dots +
                                                    "\tCtrl+G");
    m_changeable_menu_items[miSend]->SetItemLabel((is_fff ? _L("S&end G-code") : _L("S&end to print")) + dots +
                                                  "\tCtrl+Shift+G");
}

void MainFrame::reslice_now()
{
    if (m_plater)
        m_plater->reslice();
}

void MainFrame::repair_stl()
{
    wxString input_file;
    {
        wxFileDialog dlg(this, _L("Select the STL file to repair:"), wxGetApp().app_config->get_last_dir(), "",
                         file_wildcards(FT_STL), wxFD_OPEN | wxFD_FILE_MUST_EXIST);
        if (dlg.ShowModal() != wxID_OK)
            return;
        input_file = dlg.GetPath();
    }

    wxString output_file = input_file;
    {
        wxFileDialog dlg(this, _L("Save OBJ file (less prone to coordinate errors than STL) as:"),
                         get_dir_name(output_file), get_base_name(output_file, ".obj"), file_wildcards(FT_OBJ),
                         wxFD_SAVE | wxFD_OVERWRITE_PROMPT);
        if (dlg.ShowModal() != wxID_OK)
            return;
        output_file = dlg.GetPath();
    }
    // A calibration file is never written over
    if (m_plater != nullptr && m_plater->refuses_calibration_target(into_path(output_file)))
        return;

    Luminary::TriangleMesh tmesh;
    if (!tmesh.ReadSTLFile(input_file.ToUTF8().data()))
    {
        // Writing the OBJ from an unread mesh would produce an empty file and report success.
        DSKY::show_error(this, DSKY::format_wxstr("%1%\n%2%", _L("Unable to open the selected file."), input_file));
        return;
    }
    if (!tmesh.WriteOBJFile(output_file.ToUTF8().data()))
    {
        DSKY::show_error(this, DSKY::format_wxstr("%1%: %2%", _L("Unable to save file"), output_file));
        return;
    }
    DSKY::show_info(this, _L("Your file was repaired."), _L("Repair"));
}

void MainFrame::export_config()
{
    // Generate a cummulative configuration for the selected print, filaments and printer.
    auto config = wxGetApp().preset_bundle->full_config();
    // Validate the cummulative configuration.
    auto valid = config.validate();
    if (!valid.empty())
    {
        show_error(this, valid);
        return;
    }
    // Ask user for the file name for the config file.
    wxFileDialog dlg(this, _L("Save configuration as:"),
                     !m_last_config.IsEmpty() ? get_dir_name(m_last_config) : wxGetApp().app_config->get_last_dir(),
                     !m_last_config.IsEmpty() ? get_base_name(m_last_config) : "config.ini", file_wildcards(FT_INI),
                     wxFD_SAVE | wxFD_OVERWRITE_PROMPT);
    wxString file;
    if (ShowFileDialogModal(dlg) == wxID_OK)
        file = dlg.GetPath();
    // A calibration file is never written over
    if (!file.IsEmpty() && m_plater != nullptr && m_plater->refuses_calibration_target(into_path(file)))
        return;
    if (!file.IsEmpty())
    {
        wxGetApp().app_config->update_config_dir(get_dir_name(file));
        m_last_config = file;
        config.save(file.ToUTF8().data());
    }
}

// Load a config file containing a Print, Filament & Printer preset.
void MainFrame::load_config_file()
{
    if (!wxGetApp().check_and_save_current_preset_changes(_L("Loading of a configuration file"), "", false))
        return;
    wxFileDialog dlg(this, _L("Select configuration to load:"),
                     !m_last_config.IsEmpty() ? get_dir_name(m_last_config) : wxGetApp().app_config->get_last_dir(),
                     "config.ini", "INI files (*.ini, *.gcode, *.bgcode)|*.ini;*.INI;*.gcode;*.g;*.bgcode;*.bgc",
                     wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    wxString file;
    if (ShowFileDialogModal(dlg) == wxID_OK)
        file = dlg.GetPath();
    if (!file.IsEmpty() && this->load_config_file(file.ToUTF8().data()))
    {
        DynamicPrintConfig config = wxGetApp().preset_bundle->full_config();
        const auto *post_process = config.opt<ConfigOptionStrings>("post_process");
        if (post_process != nullptr && !post_process->values.empty())
        {
            const wxString msg = _L(
                "The selected config file contains a post-processing script.\nPlease review the script carefully before exporting G-code.");
            std::string text;
            for (const std::string &s : post_process->values)
            {
                text += s;
            }

            // Not marked, so every character of the script is shown as it is and none is read as markup
            InfoDialog msg_dlg(nullptr, msg, from_u8(text), false, wxOK | wxICON_WARNING);
            msg_dlg.set_caption(wxString(PREFLIGHT_APP_NAME " - ") + _L("Attention!"));
            msg_dlg.ShowModal();
        }

        wxGetApp().app_config->update_config_dir(get_dir_name(file));
        m_last_config = file;
    }
}

// Load a config file containing a Print, Filament & Printer preset from command line.
bool MainFrame::load_config_file(const std::string &path)
{
    size_t capped_extruders = 0;
    try
    {
        ConfigSubstitutions config_substitutions = wxGetApp().preset_bundle->load_config_file(
            path, ForwardCompatibilitySubstitutionRule::Enable, &capped_extruders);
        // Told before any box: a file another instance hands over could load while a box is open
        m_plater->notify_bed_type_installed_by_file();
        m_plater->notify_about_installed_presets();
        if (!config_substitutions.empty())
            show_substitutions_info(config_substitutions, path);
    }
    catch (const std::exception &ex)
    {
        // A load that fails after it changed a printer's installed build plate still tells so
        m_plater->notify_bed_type_installed_by_file();
        show_error(this, ex.what());
        return false;
    }

    if (capped_extruders > 0)
        m_plater->notify_extruders_capped(boost::filesystem::path(path).filename().string(), capped_extruders);
    m_plater->notify_capped_printer_presets();
    wxGetApp().load_current_presets();
    return true;
}

void MainFrame::export_configbundle(bool export_physical_printers /*= false*/)
{
    if (!wxGetApp().check_and_save_current_preset_changes(
            _L("Exporting configuration bundle"),
            _L("Some presets are modified and the unsaved changes will not be exported into configuration bundle."),
            false, true))
        return;
    // validate current configuration in case it's dirty
    auto err = wxGetApp().preset_bundle->full_config().validate();
    if (!err.empty())
    {
        show_error(this, err);
        return;
    }
    // Ask user for a file name.
    wxFileDialog dlg(this, _L("Save presets bundle as:"),
                     !m_last_config.IsEmpty() ? get_dir_name(m_last_config) : wxGetApp().app_config->get_last_dir(),
                     PREFLIGHT_APP_KEY "_config_bundle.ini", file_wildcards(FT_INI), wxFD_SAVE | wxFD_OVERWRITE_PROMPT);
    wxString file;
    if (dlg.ShowModal() == wxID_OK)
        file = dlg.GetPath();
    // A calibration file is never written over
    if (!file.IsEmpty() && m_plater != nullptr && m_plater->refuses_calibration_target(into_path(file)))
        return;
    if (!file.IsEmpty())
    {
        // Export the config bundle.
#if wxUSE_SECRETSTORE
        bool passwords_to_plain = false;
        bool passwords_dialog_shown = false;
#endif
        // callback function thats going to be passed to preset bundle (so preset bundle doesnt have to include WX secret lib)
        std::function<bool(const std::string &, const std::string &, std::string &)> load_password =
            [&](const std::string &printer_id, const std::string &opt, std::string &out_psswd) -> bool
        {
            out_psswd = std::string();
#if wxUSE_SECRETSTORE
            // First password prompts user with dialog
            if (!passwords_dialog_shown)
            {
                wxString msg = _L(
                    "Some of the exported printers contain passwords, which are stored in the system password store."
                    " Do you want to include the passwords in the plain text form in the exported file?");
                MessageDialog dlg_psswd(this, msg, wxMessageBoxCaptionStr, wxYES_NO | wxYES_DEFAULT | wxICON_QUESTION);
                if (dlg_psswd.ShowModal() == wxID_YES)
                    passwords_to_plain = true;
                passwords_dialog_shown = true;
            }
            if (!passwords_to_plain)
                return false;
            wxSecretStore store = wxSecretStore::GetDefault();
            wxString errmsg;
            if (!store.IsOk(&errmsg))
            {
                std::string msg = DSKY::format("%1% (%2%).",
                                               _u8L("Failed to load credentials from the system password store."),
                                               errmsg);
                BOOST_LOG_TRIVIAL(error) << msg;
                show_error(nullptr, msg);
                // Do not try again. System store is not reachable.
                passwords_to_plain = false;
                return false;
            }
            const wxString service = DSKY::format_wxstr(L"%1%/PhysicalPrinter/%2%/%3%", PREFLIGHT_APP_NAME, printer_id,
                                                        opt);
            wxString username;
            wxSecretValue password;
            if (!store.Load(service, username, password))
            {
                std::string msg = DSKY::format(
                    _u8L("Failed to load credentials from the system password store for printer %1%."), printer_id);
                BOOST_LOG_TRIVIAL(error) << msg;
                show_error(nullptr, msg);
                return false;
            }
            out_psswd = into_u8(password.GetAsString());
            return true;
#else
            return false;
#endif // wxUSE_SECRETSTORE
        };

        wxGetApp().app_config->update_config_dir(get_dir_name(file));
        try
        {
            wxGetApp().preset_bundle->export_configbundle(file.ToUTF8().data(), false, export_physical_printers,
                                                          load_password);
        }
        catch (const std::exception &ex)
        {
            show_error(this, ex.what());
        }
    }
}

// A native config bundle starts with a "# generated by preFlight ..." header (header_generated()).
// A bundle without that header (written by another slicer or hand-edited) is treated as external so
// the user can be warned that it may not map 1:1 onto preFlight.
static bool config_bundle_is_external(const std::string &path)
{
    boost::nowide::ifstream ifs(path);
    if (!ifs)
        return false; // unreadable: let the normal loader surface the error, don't add a spurious warning
    std::string line;
    int scanned = 0;
    while (scanned < 20 && std::getline(ifs, line))
    {
        ++scanned;
        boost::trim(line);
        if (line.empty())
            continue;
        // The header comment must precede the first preset section.
        if (line.front() == '[')
            break;
        // Only a comment line ('#' or ';') can carry the generator header; ignore matches inside values.
        if ((line.front() == '#' || line.front() == ';') && line.find("generated by") != std::string::npos)
            return line.find("preFlight") == std::string::npos;
    }
    return true; // no preFlight header found -> external
}

void MainFrame::load_configbundle(wxString file /* = wxEmptyString, const bool reset_user_profile*/)
{
    if (!wxGetApp().check_and_save_current_preset_changes(_L("Loading of a configuration bundle"), "", false))
        return;
    if (file.IsEmpty())
    {
        wxFileDialog dlg(this, _L("Select configuration to load:"),
                         !m_last_config.IsEmpty() ? get_dir_name(m_last_config) : wxGetApp().app_config->get_last_dir(),
                         "config.ini", file_wildcards(FT_INI), wxFD_OPEN | wxFD_FILE_MUST_EXIST);
        if (dlg.ShowModal() != wxID_OK)
            return;
        file = dlg.GetPath();
    }

    wxGetApp().app_config->update_config_dir(get_dir_name(file));

    const bool external_bundle = config_bundle_is_external(file.ToUTF8().data());

    size_t presets_imported = 0;
    PresetsConfigSubstitutions config_substitutions;
    try
    {
        // Report all substitutions.
        std::tie(config_substitutions, presets_imported) = wxGetApp().preset_bundle->load_configbundle(
            file.ToUTF8().data(), PresetBundle::LoadConfigBundleAttribute::SaveImported,
            ForwardCompatibilitySubstitutionRule::Enable);
    }
    catch (const std::exception &ex)
    {
        show_error(this, ex.what());
        return;
    }

    if (!config_substitutions.empty())
        show_substitutions_info(config_substitutions);

    // Warn that an external bundle may not be a 1:1 match with preFlight. Shown before
    // the success message so the caution is seen first, not after the user dismisses "imported successfully".
    if (external_bundle)
    {
        MessageDialog dlg(this,
                          _L("This configuration bundle was not created by preFlight. Imported settings may "
                             "not be a 1:1 match: some settings have no preFlight equivalent and were skipped, "
                             "and others may behave differently. Carefully review every imported profile "
                             "before printing."),
                          _L("External configuration bundle"), wxOK | wxICON_WARNING);
        dlg.ShowModal();
    }

    // Load the currently selected preset into the GUI, update the preset selection box.
    wxGetApp().load_current_presets();
    m_plater->notify_capped_printer_presets();

    const auto message = wxString::Format(_L("%d presets successfully imported."), presets_imported);
    DSKY::show_info(this, message, _L("Info"));
}

// Load a provied DynamicConfig into the Print / Filament / Printer tabs, thus modifying the active preset.
// Also update the plater with the new presets.
void MainFrame::load_config(const DynamicPrintConfig &config_in)
{
    DynamicPrintConfig config = config_in;
    // The values land on the edited printer, which the warning names
    if (const size_t capped = Preset::cap_extruders(config); capped > 0)
        m_plater->notify_extruders_capped(wxGetApp().preset_bundle->printers.get_edited_preset().name, capped);
    PrinterTechnology printer_technology = wxGetApp().preset_bundle->printers.get_edited_preset().printer_technology();
    const auto *opt_printer_technology = config.option<ConfigOptionEnum<PrinterTechnology>>("printer_technology");
    if (opt_printer_technology != nullptr && opt_printer_technology->value != printer_technology)
    {
        printer_technology = opt_printer_technology->value;
        this->plater()->set_printer_technology(printer_technology);
    }
    // Load the currently selected preset into the GUI, update the preset selection box.
    // Only keys present in a tab's config are applied; per-extruder vector values are not resized to
    // the extruder count of the active printer.
    for (auto tab : wxGetApp().tabs_list)
        if (tab->supports_printer_technology(printer_technology))
        {
            // Only apply keys, which are present in the tab's config. Ignore the other keys.
            for (const std::string &opt_key : tab->get_config()->diff(config))
                // Ignore print_settings_id, printer_settings_id, filament_settings_id etc.
                if (!boost::algorithm::ends_with(opt_key, "_settings_id"))
                    tab->get_config()->option(opt_key)->set(config.option(opt_key));
        }

    wxGetApp().load_current_presets();
}

void MainFrame::update_search_lines(const std::string search_line)
{
    wxString search = from_u8(search_line);
    m_tabpanel->UpdateSearch(search);
    m_tmp_top_bar->UpdateSearch(search);
}

void MainFrame::select_tab(Tab *tab)
{
    if (!tab)
        return;

    // When using the ModernTabBar, route through SelectTab() so that
    // plater visibility and settings-page show/hide are handled correctly.
    if (m_modern_tabbar)
    {
        ModernTabBar::TabType tab_type;
        switch (tab->type())
        {
        case Preset::TYPE_PRINT:
            tab_type = ModernTabBar::TAB_PRINT_SETTINGS;
            break;
        case Preset::TYPE_FILAMENT:
            tab_type = ModernTabBar::TAB_FILAMENTS;
            break;
        case Preset::TYPE_PRINTER:
            tab_type = ModernTabBar::TAB_PRINTERS;
            break;
        default:
            // Unknown tab type: fall through to the legacy path
            tab_type = ModernTabBar::TAB_COUNT;
            break;
        }
        if (tab_type != ModernTabBar::TAB_COUNT)
        {
            m_modern_tabbar->SelectTab(tab_type);
            return;
        }
    }

    int page_idx = m_tabpanel->FindPage(tab);
    if (page_idx != wxNOT_FOUND && m_layout == ESettingsLayout::Dlg)
        page_idx++;
    select_tab(size_t(page_idx));
}

void MainFrame::select_tab(size_t tab /* = size_t(-1)*/)
{
    if (!wxGetApp().is_editor())
        return;
    bool tabpanel_was_hidden = false;

    // Controls on page are created on active page of active tab now.
    // We should select/activate tab before its showing to avoid an UI-flickering
    auto select = [this, tab](bool was_hidden)
    {
        // when tab == -1, it means we should show the last selected tab
        size_t new_selection = tab == (size_t) (-1)                             ? m_last_selected_tab
                               : (m_layout == ESettingsLayout::Dlg && tab != 0) ? tab - 1
                                                                                : tab;

        if (m_tabpanel->GetSelection() != (int) new_selection)
            m_tabpanel->SetSelection(new_selection);

        if (tab == 0 && m_layout == ESettingsLayout::Old)
            m_plater->canvas3D()->render();
        else if (was_hidden)
        {
            Tab *cur_tab = dynamic_cast<Tab *>(m_tabpanel->GetPage(new_selection));
            if (cur_tab)
                cur_tab->OnActivate();
        }
    };

    if (m_layout == ESettingsLayout::Dlg)
    {
        if (tab == 0)
        {
            if (m_settings_dialog.IsShown())
                this->SetFocus();
            return;
        }
        // Show/Activate Settings Dialog
#ifdef __WXOSX__ // Don't call SetFont under OSX to avoid name cutting in ObjectList
        if (m_settings_dialog.IsShown())
            m_settings_dialog.Hide();
        else
            tabpanel_was_hidden = true;

        select(tabpanel_was_hidden);
        m_tabpanel->Show();
        m_settings_dialog.Show();
#else
        if (m_settings_dialog.IsShown())
        {
            select(false);
            m_settings_dialog.SetFocus();
        }
        else
        {
            tabpanel_was_hidden = true;
            select(tabpanel_was_hidden);
            m_tabpanel->Show();
            m_settings_dialog.Show();
        }
#endif
        if (m_settings_dialog.IsIconized())
            m_settings_dialog.Iconize(false);
    }
    else
    {
        select(false);
    }

    // When we run application in ESettingsLayout::Dlg mode, tabpanel is hidden from the very beginning
    // and as a result Tab::update_changed_tree_ui() function couldn't update m_is_nonsys_values values,
    // which are used for update TreeCtrl and "revert_buttons".
    // So, force the call of this function for Tabs, if tab panel was hidden
    if (tabpanel_was_hidden)
        for (auto cur_tab : wxGetApp().tabs_list)
            cur_tab->update_changed_tree_ui();

    //// when tab == -1, it means we should show the last selected tab
    //size_t new_selection = tab == (size_t)(-1) ? m_last_selected_tab : (m_layout == ESettingsLayout::Dlg && tab != 0) ? tab - 1 : tab;
    //if (m_tabpanel->GetSelection() != new_selection)
    //    m_tabpanel->SetSelection(new_selection);
    //if (tabpanel_was_hidden)
    //    static_cast<Tab*>(m_tabpanel->GetPage(new_selection))->OnActivate();
}

// Set a camera direction, zoom to all objects.
void MainFrame::select_view(const std::string &direction)
{
    if (m_plater)
        m_plater->select_view(direction);
}

void MainFrame::on_presets_changed(SimpleEvent &event)
{
    auto *tab = dynamic_cast<Tab *>(event.GetEventObject());
    wxASSERT(tab != nullptr);
    if (tab == nullptr)
    {
        return;
    }

    // Update preset combo boxes(Print settings, Filament, Material, Printer) from their respective tabs.
    auto presets = tab->get_presets();
    if (m_plater != nullptr && presets != nullptr)
    {
        Luminary::Preset::Type preset_type = tab->type();
        if (preset_type == Luminary::Preset::TYPE_INVALID)
        {
            wxASSERT(false);
            return;
        }

        m_plater->on_config_change(*tab->get_config());
        m_plater->sidebar().update_presets(preset_type);
    }
}

void MainFrame::on_config_changed(DynamicPrintConfig *config) const
{
    if (m_plater)
        m_plater->on_config_change(*config); // propagate config change events to the plater
}

void MainFrame::add_to_recent_projects(const wxString &filename)
{
    if (wxFileExists(filename))
    {
        m_recent_projects.AddFileToHistory(filename);
        std::vector<std::string> recent_projects;
        size_t count = m_recent_projects.GetCount();
        for (size_t i = 0; i < count; ++i)
        {
            recent_projects.push_back(into_u8(m_recent_projects.GetHistoryFile(i)));
        }
        wxGetApp().app_config->set_recent_projects(recent_projects);
        refresh_recent_projects_menu();
    }
}

void MainFrame::refresh_recent_projects_menu()
{
    // The File menu is the first menu in both the native menubar and the themed CustomMenuBar.
    // wxFileHistory keeps the native Recent Projects submenu current, but the themed bar holds a
    // one-time snapshot; without this re-snapshot a stale entry would be displayed while a click
    // resolves via GetHistoryFile() on the reordered history - opening the wrong project.
    if (m_customMenuBar && m_menubar && m_menubar->GetMenuCount() > 0)
        m_customMenuBar->RefreshMenu(0, m_menubar->GetMenu(0));
}

void MainFrame::technology_changed()
{
    PrinterTechnology pt = plater()->printer_technology();
    m_tmp_top_bar->SetSettingsButtonTooltip(GetTooltipForSettingsButton(pt));

    if (!m_menubar)
        return;
    // update menu titles
    if (int id = m_menubar->FindMenu(_L("Material Settings")); id != wxNOT_FOUND)
        m_menubar->SetMenuLabel(id, _L("Filament Settings"));

    //if (wxGetApp().tab_panel()->GetSelection() != wxGetApp().tab_panel()->GetPageCount() - 1)
    //    wxGetApp().tab_panel()->SetSelection(wxGetApp().tab_panel()->GetPageCount() - 1);
}

//
// Called after the Preferences dialog is closed and the program settings are saved.
// Update the UI based on the current preferences.
void MainFrame::update_ui_from_settings()
{
    //    const bool bp_on = wxGetApp().app_config->get_bool("background_processing");
    //     m_menu_item_reslice_now->Enable(!bp_on);
    //    m_plater->sidebar().show_reslice(!bp_on);
    //    m_plater->sidebar().show_export(bp_on);
    //    m_plater->sidebar().Layout();

    update_topbars();

    if (m_plater)
        m_plater->update_ui_from_settings();
    for (auto tab : wxGetApp().tabs_list)
        tab->update_ui_from_settings();
}

std::string MainFrame::get_base_name(const wxString &full_name, const char *extension) const
{
    boost::filesystem::path filename = boost::filesystem::path(full_name.wx_str()).filename();
    if (extension != nullptr)
        filename = filename.replace_extension(extension);
    return filename.string();
}

std::string MainFrame::get_dir_name(const wxString &full_name) const
{
    return boost::filesystem::path(full_name.wx_str()).parent_path().string();
}

// ----------------------------------------------------------------------------
// SettingsDialog
// ----------------------------------------------------------------------------

SettingsDialog::SettingsDialog(MainFrame *mainframe)
    : DPIFrame(NULL, wxID_ANY, wxString(PREFLIGHT_APP_NAME) + " - " + _L("Settings"), wxDefaultPosition, wxDefaultSize,
               wxDEFAULT_FRAME_STYLE, "settings_dialog", mainframe->normal_font().GetPointSize())
    ,
    //: DPIDialog(mainframe, wxID_ANY, wxString(PREFLIGHT_APP_NAME) + " - " + _L("Settings"), wxDefaultPosition, wxDefaultSize,
    //        wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER | wxMINIMIZE_BOX | wxMAXIMIZE_BOX, "settings_dialog"),
    m_main_frame(mainframe)
{
    if (wxGetApp().is_gcode_viewer())
        return;

    // Load the icon either from the exe, or from the ico file.
#if _WIN32
    {
        TCHAR szExeFileName[MAX_PATH];
        GetModuleFileName(nullptr, szExeFileName, MAX_PATH);
        SetIcon(wxIcon(szExeFileName, wxBITMAP_TYPE_ICO));
    }
#else
    {
        wxBitmap bmp = get_bmp_bundle("preFlight", 128)->GetBitmap(wxSize(128, 128));
        wxIcon icon;
        icon.CopyFromBitmap(bmp);
        SetIcon(icon);
    }
#endif // _WIN32

    this->Bind(wxEVT_SHOW,
               [this](wxShowEvent &evt)
               {
                   auto key_up_handker = [this](wxKeyEvent &evt)
                   {
                       if ((evt.GetModifiers() & wxMOD_CONTROL) != 0)
                       {
                           switch (evt.GetKeyCode())
                           {
                           case '1':
                           {
                               m_main_frame->select_tab(size_t(0));
                               break;
                           }
                           case '2':
                           {
                               m_main_frame->select_tab(1);
                               break;
                           }
                           case '3':
                           {
                               m_main_frame->select_tab(2);
                               break;
                           }
                           case '4':
                           {
                               m_main_frame->select_tab(3);
                               break;
                           }
#ifdef __APPLE__
                           case 'f':
#else  /* __APPLE__ */
                case WXK_CONTROL_F:
#endif /* __APPLE__ */
                           case 'F':
                           {
                               m_tabpanel->GetTopBarItemsCtrl()->TriggerSearch();
                               break;
                           }
                           default:
                               break;
                           }
                       }

                       evt.Skip();
                   };

                   if (evt.IsShown())
                   {
                       if (m_tabpanel != nullptr)
                           m_tabpanel->Bind(wxEVT_KEY_UP, key_up_handker);
                   }
                   else
                   {
                       if (m_tabpanel != nullptr)
                           m_tabpanel->Unbind(wxEVT_KEY_UP, key_up_handker);
                   }
               });

    //just hide the Frame on closing
    this->Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent &evt) { this->Hide(); });

    this->Bind(wxEVT_SIZE,
               [this](wxSizeEvent &event)
               {
                   event.Skip();
                   if (m_tabpanel)
                       m_tabpanel->UpdateSearchSizeAndPosition();
               });

    // initialize layout
    auto sizer = new wxBoxSizer(wxVERTICAL);
    sizer->SetSizeHints(this);
    SetSizer(sizer);
    Fit();

    const wxSize min_size = wxSize(85 * em_unit(), 50 * em_unit());
#ifdef __APPLE__
    // Using SetMinSize() on Mac messes up the window position in some cases
    // cf. https://groups.google.com/forum/#!topic/wx-users/yUKPBBfXWO0
    SetSize(min_size);
#else
    SetMinSize(min_size);
    SetSize(GetMinSize());
#endif
    Layout();

    Bind(wxEVT_MOVE,
         [](wxMoveEvent &event)
         {
             wxGetApp().searcher().update_dialog_position();
             event.Skip();
         });
}

void SettingsDialog::on_dpi_changed(const wxRect &suggested_rect)
{
    if (wxGetApp().is_gcode_viewer())
        return;

#ifdef _WIN32
    m_tabpanel->Rescale();
#endif

    // update Tabs
    for (auto tab : wxGetApp().tabs_list)
        tab->msw_rescale();
}

} // namespace DSKY
