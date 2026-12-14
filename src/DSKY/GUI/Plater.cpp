///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2018 - 2023 Vojtěch Bubník @bubnikv, Lukáš Matěna @lukasmatena, Oleksandra Iushchenko @YuSanka, Enrico Turri @enricoturri1966, Tomáš Mészáros @tamasmeszaros, David Kocík @kocikdav, Lukáš Hejl @hejllukas, Pavel Mikuš @Godrak, Filip Sykala @Jony01, Vojtěch Král @vojtechkral
///|/ Copyright (c) 2022 Michael Kirsch
///|/ Copyright (c) 2021 Boleslaw Ciesielski
///|/ Copyright (c) 2019 John Drake @foxox
///|/
///|/ Copyright (c) Prusa Research 2016 - 2019 Vojtěch Bubník @bubnikv, Vojtěch Král @vojtechkral, Enrico Turri @enricoturri1966, Oleksandra Iushchenko @YuSanka, Lukáš Matěna @lukasmatena, Tomáš Mészáros @tamasmeszaros
///|/ Copyright (c) 2018 Martin Loidl @LoidlM
///|/ Copyright (c) 2017 Matthias Gazzari @qtux
///|/ Copyright (c) Slic3r 2012 - 2016 Alessandro Ranellucci @alranel
///|/ Copyright (c) 2017 Joseph Lenox @lordofhyphens
///|/ Copyright (c) 2015 Daren Schwenke
///|/ Copyright (c) 2014 Mark Hindess
///|/ Copyright (c) 2012 Mike Sheldrake @mesheldrake
///|/ Copyright (c) 2012 Henrik Brix Andersen @henrikbrixandersen
///|/ Copyright (c) 2012 Sam Wong
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include "Plater.hpp"
#include "DSKY/GUI/BitmapCache.hpp"
#include "DSKY/GUI/Jobs/UIThreadWorker.hpp"

#include <cstddef>
#include <cstdlib>
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <nanosvgrast.h>
#include <numeric>
#include <map>
#include <optional>
#include <set>
#include <vector>
#include <string>
#include <regex>
#include <future>
#include <utility>
#include <boost/algorithm/string.hpp>
#include <boost/nowide/cstdio.hpp>
#include <boost/optional.hpp>
#include <boost/filesystem/fstream.hpp> // IWYU pragma: keep
#include <boost/filesystem/path.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/convert.hpp>
#include <boost/property_tree/ptree.hpp>
#include <boost/property_tree/json_parser.hpp>

#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/button.h>
#include <wx/bmpcbox.h>
#include <wx/statbox.h>
#include <wx/statbmp.h>
#include <wx/filedlg.h>
#include <wx/dnd.h>
#include <wx/display.h>
#include <wx/progdlg.h>
#include <wx/wupdlock.h>
#include <wx/numdlg.h>
#include <wx/debug.h>
// The calibration's plate is not rebuilt while a mouse button is held on the 3D view
#include <wx/utils.h>
#include <wx/busyinfo.h>
#include <wx/stdpaths.h>
// A calibration run's record carries its time in UTC
#include <wx/datetime.h>
#if wxUSE_SECRETSTORE
#include <wx/secretstore.h>
#endif

#include <LibBGCode/convert/convert.hpp>

#include "luminary/core/Prelude.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/format/mesh/STL.hpp"
#include "luminary/format/amf/AMF.hpp"
#include "luminary/format/threemf/3mf.hpp"
#include "luminary/format/mesh/OBJ.hpp"
#include "luminary/config/thumbnails/ThumbnailData.hpp"
#include "luminary/model/scene/Model.hpp"
#include "luminary/layer/print/Print.hpp"
#include "luminary/config/catalog/PrintConfig.hpp"
#include "luminary/config/nozzles/Nozzles.hpp"
#include "luminary/core/Raii.hpp"
#include "luminary/platform/files/FileIO.hpp"
#include "luminary/platform/paths/Paths.hpp"
#include "luminary/platform/process/Memory.hpp"
// The crash report: the taint gates, the user-action breadcrumbs and the recovery copy
#include "luminary/platform/crash/CrashReport.hpp"
#include "luminary/presets/bundle/PresetBundle.hpp"
#include "luminary/io/zip/miniz_extension.hpp"
#include "luminary/model/edit/ModelProcessing.hpp"
#include "luminary/format/reader/FileReader.hpp"
#include "luminary/model/beds/MultipleBeds.hpp"
// The plate of a calibration test: its typed values, field states, notice and seal
#include "luminary/calibration/CalibrationPlate.hpp"
// The calibration window's rows, the test's list of runs, the way in of a calibration file, and a file's name cleaned
// as a displayed string is
#include "luminary/calibration/CalibrationRows.hpp"
#include "luminary/calibration/CalibrationRuns.hpp"
#include "luminary/calibration/CalibrationWindowModel.hpp"
#include "luminary/calibration/CalibrationJson.hpp"
// Where a link of the calibration window lands: a setting's tab page
#include "luminary/layer/settings_spec/SettingsSpec.hpp"
#ifdef PREFLIGHT_TEST_HOOKS
// The calibration test hook's stand-ins read their variables as UTF-8; its probe escapes its texts as JSON and writes
// its numbers in the C locale
#include <cmath>
#include <iomanip>
#include <locale>
#include <sstream>
#include <boost/nowide/cstdlib.hpp>
#include "luminary/platform/instance/InstanceMessage.hpp"
#endif

// For stl export
#include "luminary/gizmo/csg/ModelToCSGMesh.hpp"
#include "luminary/gizmo/csg/PerformCSGMeshBooleans.hpp"

#include "BedTypesDialog.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "GuiBudget.hpp"
#include "GUI_ObjectList.hpp"
#include "GUI_ObjectManipulation.hpp"
#include "GUI_Utils.hpp"
#include "GUI_Factories.hpp"
#include "wxExtensions.hpp"
#include "MainFrame.hpp"
#include "format.hpp"
#include "3DScene.hpp"
#include "GLCanvas3D.hpp"
#include "EventBridge_wx.hpp"
#include "Selection.hpp"
#include "GLToolbar.hpp"
#include "GUI_Preview.hpp"
#include "3DBed.hpp"
#include "Camera.hpp"
#include "CameraUtils.hpp"
#include "Mouse3DController.hpp"
#include "Tab.hpp"
// The six surfaces merge the fields a calibration test takes over
#include "CalibrationFields.hpp"
// The calibration window the plater owns and draws on the canvas that is shown; its field ended when the keyboard
// leaves the canvas
#include "CalibrationWindow.hpp"
#include "ImGuiPureWrap.hpp"
#include "Jobs/ArrangeJob2.hpp"

#include "Jobs/SeqArrangeJob.hpp"
#include "Jobs/NotificationProgressIndicator.hpp"
#include "Jobs/PlaterWorker.hpp"
#include "Jobs/BoostThreadWorker.hpp"
#include "luminary/gcode/scripting/PreProcessor.hpp"
#include "BackgroundSlicingProcess.hpp"
#include "PhysicalPrinterDialog.hpp"
#include "PrintHostDialogs.hpp"
#include "../Utils/ASCIIFolding.hpp"
#include "../Utils/PrintHost.hpp"
#include "../Utils/UndoRedo.hpp"
#include "../Utils/PresetUpdater.hpp"
#include "../Utils/PresetUpdaterWrapper.hpp"
#include "../Utils/Process.hpp"
#include "RemovableDriveManager.hpp"
#include "InstanceCheck.hpp"
#include "NotificationManager.hpp"
#include "NotesDialog.hpp"
#include "NozzlesDialog.hpp"
#include "PresetComboBoxes.hpp"
#include "MsgDialog.hpp"
#include "Sidebar.hpp"
#include "ModernTabBar.hpp"
#include "Widgets/CustomMenu.hpp"
#include "ProjectDirtyStateManager.hpp"
#include "Gizmos/GLGizmoSimplify.hpp" // create suggestion notification
#include "Gizmos/GLGizmoSVG.hpp"      // Drop SVG file
#include "Gizmos/GLGizmoCut.hpp"
#include "FileArchiveDialog.hpp"
// #include "UserAccount.hpp"
// #include "UserAccountUtils.hpp"
#include "DesktopIntegrationDialog.hpp"
// #include "WebViewDialog.hpp"
// #include "WebViewPanel.hpp"

#include "PresetArchiveDatabase.hpp"
#include "BulkExportDialog.hpp"
#include "LoadStepDialog.hpp"

#include "luminary/arrange/helper/ArrangeHelper.hpp"

#ifdef __APPLE__
#include "Gizmos/GLGizmosManager.hpp"
#endif // __APPLE__

#include <wx/glcanvas.h> // Needs to be last because reasons :-/
#include <wx/splitter.h>
#include "WipeTowerDialog.hpp"

#include "luminary/model/custom_gcode/CustomGCode.hpp"
#include "luminary/platform/host/Platform.hpp"
#include "luminary/gcode/interpret/GCodeObject.hpp"
#include "luminary/pipeline/validation/SeamGapWarning.hpp"

#include "Widgets/CheckBox.hpp"
#include "Widgets/RedrawLock.hpp"

#include <glad/gl.h>

using boost::optional;
namespace fs = boost::filesystem;
using Luminary::_3DScene;
using Luminary::Preset;
using Luminary::PrintHostJob;
using DSKY::format_wxstr;

static const std::pair<unsigned int, unsigned int> THUMBNAIL_SIZE_3MF = {256, 256};

namespace Luminary
{
using namespace ModelProcessing;
} // namespace Luminary
namespace DSKY
{
using namespace Luminary;

// BackgroundSlicingProcess updates UI with slicing progress: Status bar / progress bar has to be updated, possibly scene has to be refreshed,
// see PrintBase::SlicingStatus for the content of the message.
wxDEFINE_EVENT(EVT_SLICING_UPDATE, SlicingStatusEvent);
// FDM slicing finished, but G-code was not exported yet. Initial G-code preview shall be displayed by the UI.
wxDEFINE_EVENT(EVT_SLICING_COMPLETED, wxCommandEvent);
// BackgroundSlicingProcess finished either with success or error.
wxDEFINE_EVENT(EVT_PROCESS_COMPLETED, SlicingProcessCompletedEvent);
wxDEFINE_EVENT(EVT_EXPORT_BEGAN, wxCommandEvent);
wxDEFINE_EVENT(EVT_REGENERATE_BED_THUMBNAILS, SimpleEvent);

// Plater::DropTarget

class PlaterDropTarget : public wxFileDropTarget
{
public:
    PlaterDropTarget(MainFrame &mainframe, Plater &plater) : m_mainframe(mainframe), m_plater(plater)
    {
        this->SetDefaultAction(wxDragCopy);
    }

    virtual bool OnDropFiles(wxCoord x, wxCoord y, const wxArrayString &filenames);

private:
    MainFrame &m_mainframe;
    Plater &m_plater;
};

namespace
{
bool emboss_svg(Plater &plater, const wxString &svg_file, const Vec2d &mouse_drop_position)
{
    std::string svg_file_str = into_u8(svg_file);
    GLCanvas3D *canvas = plater.canvas3D();
    if (canvas == nullptr)
        return false;
    auto base_svg = canvas->get_gizmos_manager().get_gizmo(GLGizmosManager::Svg);
    if (base_svg == nullptr)
        return false;
    GLGizmoSVG *svg = dynamic_cast<GLGizmoSVG *>(base_svg);
    if (svg == nullptr)
        return false;

    // Refresh hover state to find surface point under mouse
    wxMouseEvent evt(wxEVT_MOTION);
    evt.SetPosition(wxPoint(mouse_drop_position.x(), mouse_drop_position.y()));
    canvas->on_mouse(evt); // call render where is call GLCanvas3D::_picking_pass()

    return svg->create_volume(svg_file_str, mouse_drop_position, ModelVolumeType::MODEL_PART);
}
} // namespace

bool PlaterDropTarget::OnDropFiles(wxCoord x, wxCoord y, const wxArrayString &filenames)
{
#ifdef WIN32
    // hides the system icon
    this->MSWUpdateDragImageOnLeave();
#endif // WIN32

    m_mainframe.Raise();
    m_mainframe.select_tab(size_t(0));
    if (wxGetApp().is_editor())
        m_plater.select_view_3D("3D");

    // When only one .svg file is dropped on scene
    if (filenames.size() == 1)
    {
        const wxString &filename = filenames.Last();
        const wxString file_extension = filename.substr(filename.length() - 4);
        if (file_extension.CmpNoCase(".svg") == 0)
        {
            const wxPoint offset = m_plater.GetPosition();
            Vec2d mouse_position(x - offset.x, y - offset.y);
            // Scale for retina displays
            const GLCanvas3D *canvas = m_plater.canvas3D();
            canvas->apply_retina_scale(mouse_position);
            return emboss_svg(m_plater, filename, mouse_position);
        }
    }
    bool res = m_plater.load_files(filenames);
    // The modal progress dialog during loading can disrupt the GL canvas state.
    // Force a full refresh so the loaded model is visible immediately.
    if (auto *canvas = m_plater.canvas3D())
    {
        canvas->ensure_gl_current();
        canvas->reset_old_size();
        canvas->set_as_dirty();
    }
    m_plater.GetParent()->Layout();
    m_mainframe.update_title();
    return res;
}

// State to manage showing after export notifications and device ejecting
enum ExportingStatus
{
    NOT_EXPORTING,
    EXPORTING_TO_REMOVABLE,
    EXPORTING_TO_LOCAL
};

// Plater / private
struct Plater::priv
{
    // PIMPL back pointer ("Q-Pointer")
    Plater *q;
    MainFrame *main_frame;

    MenuFactory menus;

    wxSplitterWindow *main_splitter{nullptr};
    wxPanel *view_panel{nullptr}; // Panel to hold view3D and preview

    // Data
    Luminary::DynamicPrintConfig *config;
    std::vector<std::unique_ptr<Luminary::Print>> fff_prints;
    Luminary::Model model;
    PrinterTechnology printer_technology = ptFFF;
    std::vector<Luminary::GCodeProcessorResult> gcode_results;

    // GUI elements
    wxSizer *panel_sizer{nullptr};
    wxPanel *current_panel{nullptr};
    std::vector<wxPanel *> panels;
    Sidebar *sidebar;
    Bed3D bed;
    Camera camera;
#if ENABLE_ENVIRONMENT_MAP
    GLTexture environment_texture;
#endif // ENABLE_ENVIRONMENT_MAP
    Mouse3DController mouse3d_controller;
    View3D *view3D;
    GLToolbar view_toolbar;
    GLToolbar collapse_toolbar;
    Preview *preview;
    std::unique_ptr<NotificationManager> notification_manager;
    NotesDialog notes_dialog;

    ProjectDirtyStateManager dirty_state;

    // Declared before background_process to ensure posters outlive the slicing thread
    std::unique_ptr<CanvasEventPoster_wx> view3D_event_poster;
    std::unique_ptr<CanvasEventPoster_wx> preview_event_poster;
    std::unique_ptr<SlicingEventPoster_wx> slicing_event_poster;

    BackgroundSlicingProcess background_process;
    bool suppressed_backround_processing_update{false};

    // UIThreadWorker can be used as a replacement for BoostThreadWorker if
    // no additional worker threads are desired (useful for debugging or profiling)
    PlaterWorker<BoostThreadWorker> m_worker;

    bool delayed_scene_refresh;
    std::string delayed_error_message;

    wxTimer background_process_timer;
    // The running slice was started by sidebar processing, not by the user, so its completion must not switch tabs.
    bool sidebar_auto_reslice{false};

    std::string label_btn_export;
    std::string label_btn_send;
#ifdef PREFLIGHT_TEST_HOOKS
    // The label each action button was last given, by ActionButtonType, for the calibration probe: the sidebar
    // builds none of these buttons, so no control holds it
    std::array<std::string, 4> action_labels;
#endif
    // Gives a sidebar action button its label
    void set_action_label(ActionButtonType type, const wxString &label)
    {
        sidebar->set_btn_label(type, label);
#ifdef PREFLIGHT_TEST_HOOKS
        if (const size_t index = size_t(type); index < action_labels.size())
            action_labels[index] = into_u8(label);
#endif
    }

    // ---- the plate of a calibration test
    // A commit made while the plate could not be rebuilt, the latest one, kept for the first update that can
    std::optional<Luminary::CalibrationCommitted> calibration_held_commit;
    // The calibration window's field in edit, and its text as typed
    std::optional<std::pair<std::string, std::string>> calibration_pending_edit;
    // What the lock forbids changing on the test's objects, as taken after the last build or accepted change
    std::vector<std::string> calibration_seal;
    // Why the open test cannot slice, as of the last update
    std::vector<Luminary::CalibrationNoticeLine> calibration_notice_now;
    // The test's error notifications as they were last raised, one for each issue of the notice
    std::vector<Luminary::CalibrationErrorLine> calibration_errors_now;
    // A guard of the resolver or of the builder rose in the last resolve of the test
    bool calibration_guard_rose{false};
    // An arrange or fill plate job was pushed and the UI job worker has not been found idle since
    mutable bool calibration_arrange_running{false};
    // A stretch of held updates is open, and whether it was counted
    bool calibration_held_stretch{false};
    bool calibration_held_stretch_counted{false};
    // The model's calibration became another object in this update: the six surfaces merge again at its end
    bool calibration_fields_owed{false};
    // The X and Y each instance of the test last stood at with the lock's leave, by the instance's id
    std::map<ObjectID, Vec2d> calibration_kept_places;
    // The path the plater's path test refused last
    std::string calibration_target_path;
    // The reason PRINT_STATUS_KEPT_INVALID last rose with: cancelled or invalidated
    std::string kept_invalid_reason;
    // The reasons of the last refusal, hold, gate's no and breach, as the counters' lines give them
    std::string calibration_lock_site;
    std::string calibration_held_reason;
    std::string calibration_gate_reason;
    std::string calibration_breach_reason;
#ifdef PREFLIGHT_TEST_HOOKS
    // The test hook's stand-in for a drag of the 3D view
    bool calibration_test_drag{false};
#endif

    // The clause of calibration_can_rebuild that holds the plate now: drag, button, job or snapshot; null when none
    const char *calibration_hold_clause() const;
    // A held update counted, at the first of a stretch that a clause other than snapshot holds
    void note_calibration_held_update(const char *clause);
    // The head of an update with a calibration open, after the configuration is built and before the print is applied:
    // a held commit taken, a breach of the lock undone, the test resolved and built, the plate shown
    void update_calibration_plate(const DynamicPrintConfig &full_config);
    // The plate shown as the model holds it after a build or a breach: the object list filled again, the scene
    // reloaded, the selection put back by each object's place and the seal taken
    void show_calibration_plate(const std::set<unsigned int> &selected);
    void take_calibration_seal();
    // True where the plate still holds what its last seal holds
    bool calibration_seal_whole() const;
    // Undo and redo reset to one project separator of the plate as it is, named by the test's title
    void reset_calibration_undo();
    // The notice of the first bed's print as last applied; first_bed_error is what that print's validation returned
    void make_calibration_notice(const std::string &first_bed_error);
    // At either end of an update: the notice made, and the six surfaces merged again where the head found them owed
    void finish_calibration_update(const std::string &first_bed_error);
    // The test's error notifications brought in line with the notice: a line no longer given closes, a new line is
    // raised, and a line that stays is left as it stands. With no test open every one closes.
    void show_calibration_errors();
    // A click on an error notification's link, queued from the click: the pending edit committed where the plate can be
    // rebuilt, then the jump to the setting of the kept line with that text
    void open_calibration_error_link(const std::string &text);
    // An action refused because the plate cannot be rebuilt now, counted with the clause that holds it
    void note_calibration_action_held(const char *action, const char *clause);
    // The places of the test's instances kept as they now are
    void keep_calibration_places();
    // Arrange with a test open: each of the test's objects is put back at the place the builder gives it, its Z kept,
    // as one step of undo. No arranger runs. A press that can move nothing is counted.
    void arrange_calibration();
    // A calibration uses the first bed. Where an instance of the test that moved now stands on another bed, every
    // instance of the test is put back where it last stood and true is returned; otherwise the places are kept as they
    // now are. Either way the first bed is left active.
    // An instance counts as moved when its X or Y differs from the place kept for it. The kept places are the ones
    // from before the move, because only a build, an accepted move, an undo and Arrange write them, and none of them
    // runs between a move and this test. An instance with no kept place counts as moved and cannot be put back;
    // nothing makes such an instance.
    bool calibration_off_first_bed();
    // The member emptied with everything the plater kept of the test; true when a test was open
    bool end_calibration();

    // ---- the calibration window and the way in
    // The window of the open test, drawn on the canvas that is shown
    CalibrationWindow calibration_window;
    // Changes whenever the window's rows must be built again
    uint64_t calibration_rows_changes{0};
    // While an open runs the window is sent nothing: the open sends TestOpened once the rows are whole
    bool calibration_window_quiet{false};
    // What the last Restore left out, and the run it was of
    std::vector<Luminary::CalibrationLeftOut> calibration_not_restored;
    uint64_t calibration_restored_run{0};
    // What was entered into each run's field while the test is open, by the run's number; never written to a file
    std::vector<std::pair<uint64_t, std::string>> calibration_measured;
    // The open test's list of runs, read once a test; the test and the word the last note of an unread list was for
    std::optional<std::vector<Luminary::CalibrationRun>> calibration_runs_read;
    std::string calibration_unread_noted_test;
    std::string calibration_unread_noted_word;
    // The runs the Runs list last showed for the open test, which it keeps showing while another preFlight holds the
    // list; the test a wait for that lock is for, when its first attempt was refused, and whether it has been noted
    std::vector<Luminary::CalibrationRun> calibration_runs_last;
    std::string calibration_runs_wait_test;
    std::optional<std::chrono::steady_clock::time_point> calibration_runs_wait_began;
    bool calibration_runs_wait_noted{false};
    // Tries the list again every 100 ms while another preFlight holds its lock. Its own owner, as the open's timer is.
    wxTimer calibration_runs_timer;
    // The number the plater last took for the open test, and the default output name it last made for it
    uint64_t calibration_run_taken{0};
    std::string calibration_default_name;
    // Empty until a run's number could not be stamped into a finished text, then the last word: line or digits
    std::string calibration_stamp_reason;
    // The text of the last note of the calibration window pushed; empty until one is
    std::string calibration_note_text;
    // What the build plate breadcrumb on screen says: the printer, the plate a file installed on it and that plate's
    // Z offset as the build plates editor writes it. Empty while no breadcrumb was raised since the last close.
    struct BedTypeNotice
    {
        std::string printer;
        std::string plate;
        std::string offset;
    };
    std::optional<BedTypeNotice> bed_type_notice;
    // What the Build plate row shows now: the selected printer, the plate its edited copy installs and its offset
    BedTypeNotice bed_type_shown() const;
    // Closes the breadcrumb and forgets what it said. One still on screen is closed with a trace line that holds what
    // the row shows; one the user closed writes nothing.
    void close_bed_type_notice();
    // True while Restore commits, so that its own commit keeps what it left out
    bool calibration_restoring{false};
    // An open that waits until the plate can be rebuilt keeps the latest test's id and the number of its object,
    // whether its project's questions were asked, and the project's dirty state and objects when the wait began
    std::optional<std::string> calibration_waiting_id;
    int calibration_waiting_object{1};
    bool calibration_waiting_asked{false};
    bool calibration_waiting_dirty{false};
    std::vector<ObjectID> calibration_waiting_objects;
    // Asks again every 100 ms. Its own owner: the plater's handler takes every timer event the plater owns.
    wxTimer calibration_open_timer;
    // What the last jump to a link asked for, and shown, none, cancelled or why it did not jump
    std::string calibration_jump_key;
    std::string calibration_jump_tab;
    std::string calibration_jump_page;
    std::string calibration_jump_field;
#ifdef PREFLIGHT_TEST_HOOKS
    // The commits that changed a value
    uint64_t calibration_test_commits{0};
    // Each notice of a filament above its extruder's maximum the last validation pushed: its text, a line feed and
    // its link's text. Written by the validation's const handler.
    mutable std::vector<std::string> temperature_note_texts;
#endif

    // The canvas that is shown drawn again, with the window on it
    void redraw_calibration_window();
    // The keyboard left one of the two canvases: the window's pending edit is taken by a call queued on the plater, as
    // a sidebar field commits when the keyboard leaves it
    void on_canvas_kill_focus(wxFocusEvent &evt);
    // That call; canvas is the window the keyboard left. A pending edit left pending is counted with why.
    void take_calibration_edit_after_focus_loss(const wxWindow *canvas);
    // The plater's tab selected, as a drop selects it, where the tab bar shows another than Prepare or the Preview: no
    // canvas is drawn on a Settings tab, so nothing there shows the window
    void show_calibration_plater_tab();
    // One event of the plater's own sent to the window
    void send_calibration_window(Luminary::CalibrationWindowEventKind kind);
    // The window's rows built again at its next frame
    void raise_calibration_rows();
    // The pending edit committed where the window did not ask it to: Slice, a change of view and the gate of the exits
    bool take_calibration_pending_edit();
    // A note of the calibration window pushed and its text kept as the last one; every such note is pushed here
    void push_calibration_note(const std::string &text);
    // The open test's runs as its list was read, once a test; a list that cannot be read is said in one note
    const std::vector<Luminary::CalibrationRun> &calibration_test_runs();
    // One attempt to read the open test's list that never waits for its lock. True when the list was read or failed
    // for another cause; false while another preFlight holds the lock, with the timer then trying again.
    bool read_calibration_runs();
    // The timer's tick: one more attempt, and the window's rows raised and drawn again only once there is a result
    void retry_calibration_runs();
    // Ends a wait for the list's lock and stops the timer
    void end_calibration_runs_wait();
    // The note of a list that could not be read, once for a test and a word
    void note_calibration_runs_unread(const std::string &test, const std::string &why);
    // The finished text every exit writes; null where no slice has made one
    GCodeObject *finished_gcode_text();
    // With a test open, the finished text's run number: the one it holds, else one taken for the test and written into
    // it. Where none can be, the text keeps ten zeros, one note says why and the miss is counted.
    void stamp_calibration_run();
    // A run that was not stamped or not recorded, counted with its word and said in one note
    void note_calibration_stamp_missed(const char *reason);
    void note_calibration_run_not_recorded(const std::string &why);
    // The open test's default output name: the run's suffix where the finished text holds a number, a folder other
    // than the one the menu lists, and kept for the probe. Unchanged with no test open.
    fs::path calibration_default_output(const fs::path &path);
    // The folder offered for an export: the documents folder in the place of the one the menu lists
    std::string calibration_offered_folder(const std::string &folder) const;
    // The record of the first bed's print under the number the text holds, with the name it was written or sent under;
    // nothing where no test is open or the text holds ten zeros
    std::optional<Luminary::CalibrationRun> make_calibration_run(std::string_view text, const std::string &file_name);
    // The run added to its test's list; done or failed, the list is read again and the rows built again
    void append_calibration_run(const Luminary::CalibrationRun &run);
    // The objects of the plate by their ids, for a wait's test of the project
    std::vector<ObjectID> calibration_plate_objects() const;
    // An open begins to wait, a waiting open is dropped, and the timer runs it once the plate can be rebuilt
    void wait_calibration_open(const std::string &id, int object, bool asked, const char *clause);
    void drop_calibration_open(const char *reason);
    void run_waiting_calibration_open();

    bool show_render_statistic_dialog{false};

    static const std::regex pattern_bundle;
    static const std::regex pattern_3mf;
    static const std::regex pattern_zip_amf;
    static const std::regex pattern_any_amf;
    static const std::regex pattern_preflight;
    static const std::regex pattern_zip;
    static const std::regex pattern_step;

    priv(Plater *q, MainFrame *main_frame);
    ~priv();
    void init();

    bool is_project_dirty() const { return dirty_state.is_dirty(); }
    bool is_presets_dirty() const { return dirty_state.is_presets_dirty(); }
    void update_project_dirty_from_presets() { dirty_state.update_from_presets(); }
    void set_project_dirty() { dirty_state.set_forced_dirty(); }
    int save_project_if_dirty(const wxString &reason)
    {
        int res = wxID_NO;
        if (dirty_state.is_dirty())
        {
            MainFrame *mainframe = wxGetApp().mainframe;
            if (mainframe->can_save_as())
            {
                wxString suggested_project_name;
                wxString project_name = suggested_project_name = get_project_filename(".3mf");
                if (suggested_project_name.IsEmpty())
                {
                    fs::path output_file = get_export_file_path(FT_3MF);
                    suggested_project_name = output_file.empty() ? _L("Untitled")
                                                                 : from_u8(output_file.stem().string());
                }

                std::string act_key = "default_action_on_dirty_project";
                std::string act = wxGetApp().app_config->get(act_key);
                if (act.empty())
                {
                    RichMessageDialog dialog(mainframe,
                                             reason + "\n" +
                                                 format_wxstr(_L("Do you want to save the changes to \"%1%\"?"),
                                                              suggested_project_name),
                                             wxString(PREFLIGHT_APP_NAME), wxYES_NO | wxCANCEL);
                    dialog.SetYesNoLabels(_L("Save"), _L("Discard"));
                    dialog.ShowCheckBox(_L("Remember my choice"));
                    res = dialog.ShowModal();
                    if (res != wxID_CANCEL)
                        if (dialog.IsCheckBoxChecked())
                        {
                            wxString preferences_item = _L("Ask for unsaved changes in project");
                            wxString msg =
                                _L("preFlight will remember your choice.") + "\n\n" +
                                _L("You will not be asked about it again, when: \n"
                                   "- Closing preFlight,\n"
                                   "- Loading or creating a new project") +
                                "\n\n" +
                                format_wxstr(_L("Visit \"Preferences\" and check \"%1%\"\nto changes your choice."),
                                             preferences_item);

                            MessageDialog msg_dlg(mainframe, msg, _L("preFlight: Don't ask me again"),
                                                  wxOK | wxCANCEL | wxICON_INFORMATION);
                            if (msg_dlg.ShowModal() == wxID_CANCEL)
                                return wxID_CANCEL;

                            get_app_config()->set(act_key, res == wxID_YES ? "1" : "0");
                        }
                }
                else
                    res = (act == "1") ? wxID_YES : wxID_NO;

                if (res == wxID_YES)
                    if (!mainframe->save_project_as(project_name))
                    {
                        // Return Cancel only, when we don't remember a choice for closing the application.
                        // Elsewhere it can causes an impossibility to close the application at all.
                        res = act.empty() ? wxID_CANCEL : wxID_NO;
                    }
            }
        }
        return res;
    }
    void reset_project_dirty_after_save()
    {
        m_undo_redo_stack_main.mark_current_as_saved();
        dirty_state.reset_after_save();
    }
    void reset_project_dirty_initial_presets() { dirty_state.reset_initial_presets(); }

#if ENABLE_PROJECT_DIRTY_STATE_DEBUG_WINDOW
    void render_project_state_debug_window() const { dirty_state.render_debug_window(); }
#endif // ENABLE_PROJECT_DIRTY_STATE_DEBUG_WINDOW

    void update(unsigned int flags = 0);
    void select_view(const std::string &direction);
    void select_view_3D(const std::string &name);
    void select_next_view_3D();

    bool is_preview_shown() const { return current_panel == preview; }
    bool is_preview_loaded() const { return preview->is_loaded(); }
    bool is_view3D_shown() const { return current_panel == view3D; }

    bool are_view3D_labels_shown() const
    {
        return (current_panel == view3D) && view3D->get_canvas3d()->are_labels_shown();
    }
    void show_view3D_labels(bool show)
    {
        if (current_panel == view3D)
            view3D->get_canvas3d()->show_labels(show);
    }

    // In the Preview with sidebar processing on, "collapsed" means the legend owns the corner.
    bool is_sidebar_collapsed() const
    {
        return sidebar_processing_active() ? !get_config_bool("preview_sidebar") : sidebar->is_collapsed;
    }
    void collapse_sidebar(bool collapse);
    // Show or hide the sidebar floating over the current panel: in the Preview the persisted choice picks it
    // or the legend, in Prepare it shows unless collapsed.
    void apply_sidebar();
    // Whether the sidebar shows over the current panel, as apply_sidebar() decides
    bool sidebar_wanted() const;
    // Size and raise the sidebar floating over the current panel's canvas.
    void place_sidebar();
    // The floating sidebar follows its panel's size by hand.
    void on_panel_size(wxSizeEvent &evt);

    bool is_view3D_layers_editing_enabled() const
    {
        return (current_panel == view3D) && view3D->get_canvas3d()->is_layers_editing_enabled();
    }

    void set_current_canvas_as_dirty();
    GLCanvas3D *get_current_canvas3D();
    void render_sliders(GLCanvas3D &canvas);
    void unbind_canvas_event_handlers();
    void reset_canvas_volumes();

    bool init_view_toolbar();
    bool init_collapse_toolbar();

    void set_preview_layers_slider_values_range(int bottom, int top);
    void update_preview_moves_slider(std::optional<int> visible_range_min = std::nullopt,
                                     std::optional<int> visible_range_max = std::nullopt);
    void enable_preview_moves_slider(bool enable);

    void reset_gcode_toolpaths();

    void reset_all_gizmos();
    void apply_free_camera_correction(bool apply = true);
    void update_ui_from_settings();
    void update_main_toolbar_tooltips();
    bool get_config_bool(const std::string &key) const;

    // project_loaded, when given, is set to whether a file of the call was loaded as a project: its settings were
    // applied as a project's, after the answers the load asked for, its load ran to the end and no object of it was
    // removed, whether or not it holds one.
    std::vector<size_t> load_files(const std::vector<fs::path> &input_files, bool load_model, bool load_config,
                                   bool used_inches = false, bool *project_loaded = nullptr);
    std::vector<size_t> load_model_objects(const ModelObjectPtrs &model_objects, bool allow_negative_z = false,
                                           bool call_selection_changed = true);

    fs::path get_export_file_path(DSKY::FileType file_type);
    wxString get_export_file(DSKY::FileType file_type);

    const Selection &get_selection() const;
    Selection &get_selection();
    int get_selected_object_idx() const;
    int get_selected_instance_idx() const;
    int get_selected_volume_idx() const;
    void selection_changed();
    void object_list_changed();

    void select_all();
    void deselect_all();
    void remove(size_t obj_idx);
    bool delete_object_from_model(size_t obj_idx);
    void delete_all_objects_from_model();
    void reset();
    void mirror(Axis axis);
    void split_object();
    void split_volume();
    void scale_selection_to_fit_print_volume();

    // Return the active Undo/Redo stack. It may be either the main stack or the Gimzo stack.
    Luminary::UndoRedo::Stack &undo_redo_stack()
    {
        assert(m_undo_redo_stack_active != nullptr);
        return *m_undo_redo_stack_active;
    }
    Luminary::UndoRedo::Stack &undo_redo_stack_main() { return m_undo_redo_stack_main; }
    void enter_gizmos_stack();
    void leave_gizmos_stack();

    void take_snapshot(const std::string &snapshot_name,
                       UndoRedo::SnapshotType snapshot_type = UndoRedo::SnapshotType::Action);
    void take_snapshot(const wxString &snapshot_name,
                       UndoRedo::SnapshotType snapshot_type = UndoRedo::SnapshotType::Action)
    {
        this->take_snapshot(std::string(snapshot_name.ToUTF8().data()), snapshot_type);
    }
    int get_active_snapshot_index();

    void undo();
    void redo();
    void undo_redo_to(size_t time_to_load);

    void suppress_snapshots() { m_prevent_snapshots++; }
    void allow_snapshots() { m_prevent_snapshots--; }

    void process_validation_warning(const std::vector<std::string> &warning) const;
    // Closes the notices of the typed validation warnings, which the next valid update pushes again
    void close_typed_validation_warnings() const;

    // Sidebar processing: while the Preview is up, the sidebar is available there and its edits re-slice
    // in place. Prepare stays quiet until the user presses Slice.
    bool sidebar_processing_active() const { return current_panel == preview && wxGetApp().is_editor(); }
    // Only an edit made with the Preview and its sidebar on screen re-slices in place. One made from a
    // Settings page (the plater is hidden) or with the legend up invalidates and waits for Slice, as Prepare
    // does. The plater's own shown flag is what the Settings pages clear; the key is what apply_sidebar reads.
    bool background_processing_enabled() const
    {
        // With a calibration open an edit re-slices in place in the Preview whether the sidebar or the legend is up,
        // and an edit made from a Settings page over the Preview too
        if (model.calibration() != nullptr)
            return sidebar_processing_active();
        return sidebar_processing_active() && q->IsShown() && get_config_bool("preview_sidebar");
    }
    void update_print_volume_state();
    void schedule_background_process();
    // Update background processing thread from the current config and Model.
    enum UpdateBackgroundProcessReturnState
    {
        // update_background_process() reports, that the Print was updated in a way,
        // that the background process was invalidated and it needs to be re-run.
        UPDATE_BACKGROUND_PROCESS_RESTART = 1,
        // update_background_process() reports, that the Print was updated in a way,
        // that a scene needs to be refreshed (you should call _3DScene::reload_scene(canvas3Dwidget, false))
        UPDATE_BACKGROUND_PROCESS_REFRESH_SCENE = 2,
        // update_background_process() reports, that the Print is invalid, and the error message
        // was sent to the status line.
        UPDATE_BACKGROUND_PROCESS_INVALID = 4,
        // Restart even if the background processing is disabled.
        UPDATE_BACKGROUND_PROCESS_FORCE_RESTART = 8,
        // Restart for G-code export or upload.
        UPDATE_BACKGROUND_PROCESS_FORCE_EXPORT = 16,
        // With a calibration open the plate could not be rebuilt: nothing was applied, and the update comes again
        UPDATE_BACKGROUND_PROCESS_HELD = 32,
    };
    // The configuration an update applies: the presets as they are, with the application's own keys
    DynamicPrintConfig background_full_config() const;
    // returns bit mask of UpdateBackgroundProcessReturnState
    unsigned int update_background_process(bool force_validation = false, bool postpone_error_messages = false);
    // Restart background processing thread based on a bitmask of UpdateBackgroundProcessReturnState.
    bool restart_background_process(unsigned int state);
    // returns bit mask of UpdateBackgroundProcessReturnState
    unsigned int update_restart_background_process(bool force_scene_update, bool force_preview_update);
    void show_delayed_error_message()
    {
        if (!this->delayed_error_message.empty())
        {
            std::string msg = std::move(this->delayed_error_message);
            this->delayed_error_message.clear();
            DSKY::show_error(this->q, msg);
        }
    }
    void export_gcode(fs::path output_path, bool output_path_on_removable_media, PrintHostJob upload_job);
    void reload_from_disk();
    bool replace_volume_with_stl(int object_idx, int volume_idx, const fs::path &new_path,
                                 const wxString &snapshot = "");
    void replace_with_stl();
    void reload_all_from_disk();
    void set_current_panel(wxPanel *panel);

    void on_slicing_update(SlicingStatusEvent &);
    void on_slicing_completed(wxCommandEvent &);
    void on_process_completed(SlicingProcessCompletedEvent &);
    void on_export_began(wxCommandEvent &);
    void on_layer_editing_toggled(bool enable);
    void on_slicing_began();

    void clear_warnings();
    void add_warning(const Luminary::PrintStateBase::Warning &warning, size_t oid);
    // Update notification manager with the current state of warnings produced by the background process (slicing).
    void actualize_slicing_warnings(const PrintBase &print);
    void actualize_object_warnings(const PrintBase &print);
    // Displays dialog window with list of warnings.
    // Returns true if user clicks OK.
    // Returns true if current_warnings vector is empty without showning the dialog
    bool warnings_dialog();

    void on_action_add(SimpleEvent &);
    void on_action_split_objects(SimpleEvent &);
    void on_action_split_volumes(SimpleEvent &);
    void on_action_layersediting(SimpleEvent &);

    void on_object_select(SimpleEvent &);
    void on_right_click(RBtnEvent &);
    // The shell volume under a position on the Preview canvas (logical pixels), nullptr when there is none.
    // Shells keep their geometry while the shells toggle is off, so visibility is not considered.
    const GLVolume *preview_shell_at(const Vec2d &logical_pos);
    // A click on an object in the Preview selects it as a click in Prepare does; Shift adds or removes.
    void on_preview_left_click(RBtnEvent &);
    // A Shift drag over the Preview selects the objects in the rectangle as in Prepare (Ctrl keeps the current
    // selection), an Alt drag removes them. The corners are in logical canvas pixels.
    void on_preview_rectangle_select(const Vec2d &corner_min, const Vec2d &corner_max, bool deselect);
    // The selection changed from the Preview: the object list, the sidebar and the Preview follow it.
    void preview_selection_changed();
    // Add the "Export G-code" entry (direct save, or a destination submenu mirroring
    // the slice-button dropdown) to a right-click menu. No-op unless there is sliced G-code.
    // `prepend` inserts at the top of the menu instead of appending.
    void add_export_gcode_entry(const std::shared_ptr<CustomMenu> &menu, bool prepend);
    // Prepend the editor right-click's top action above the factory items: "Export G-code"
    // once sliced, otherwise "Slice Platter" when the platter can be sliced.
    // `factory_has_items` controls whether a divider is inserted below the action.
    void prepend_slice_or_export_entry(const std::shared_ptr<CustomMenu> &menu, bool factory_has_items);
    void on_update_geometry(Vec3dsEvent<2> &);
    void on_3dcanvas_mouse_dragging_started(SimpleEvent &);
    void on_3dcanvas_mouse_dragging_finished(SimpleEvent &);

    void show_action_buttons(const bool is_ready_to_slice) const;
    void show_autoslicing_action_buttons() const;
    bool can_show_upload_to_connect() const;
    // Set the bed shape to a single closed 2D polygon(array of two element arrays),
    // triangulate the bed and store the triangles into m_bed.m_triangles,
    // fills the m_bed.m_grid_lines and sets m_bed.m_origin.
    // Sets m_bed.m_polygon to limit the object placement.
    void set_bed_shape(const Pointfs &shape, const double max_print_height, const std::string &custom_texture,
                       const std::string &custom_model, bool force_as_custom = false);

    bool can_delete() const;
    bool can_delete_all() const;
    bool can_increase_instances() const;
    bool can_decrease_instances(int obj_idx = -1) const;
    bool can_split_to_objects() const;
    bool can_split_to_volumes() const;
    bool can_arrange() const;
    bool can_layers_editing() const;
    bool can_fix_through_winsdk() const;
    bool can_simplify() const;
    bool can_set_instance_to_object() const;
    bool can_mirror() const;
    bool can_reload_from_disk() const;
    bool can_replace_with_stl() const;
    bool can_split(bool to_objects) const;
    bool can_scale_to_print_volume() const;

    void generate_thumbnail(ThumbnailData &data, unsigned int w, unsigned int h,
                            const ThumbnailsParams &thumbnail_params, Camera::EType camera_type);
    ThumbnailsList generate_thumbnails(const ThumbnailsParams &params, Camera::EType camera_type);
    void regenerate_thumbnails(SimpleEvent &);

    void bring_instance_forward() const;

    // returns the path to project file with the given extension (none if extension == wxEmptyString)
    // extension should contain the leading dot, i.e.: ".3mf"
    wxString get_project_filename(const wxString &extension = wxEmptyString) const;
    // A recovery copy opened after a crash is named without a recent-projects entry
    void set_project_filename(const wxString &filename, bool add_to_recent = true);
    // Call after plater and Canvas#D is initialized
    void init_notification_manager();

    // The open project is a recovery copy no Save As has replaced yet, and the project it was made from
    // (empty when that project was never saved)
    bool recovery_copy_open{false};
    wxString recovery_original;

    // Caching last value of show_action_buttons parameter for show_action_buttons(), so that a callback which does not know this state will not override it.
    mutable bool ready_to_slice = {false};
    // Flag indicating that the G-code export targets a removable device, therefore the show_action_buttons() needs to be called at any case when the background processing finishes.
    ExportingStatus exporting_status{NOT_EXPORTING};
    std::string last_output_path;
    std::string last_output_dir_path;
    bool inside_snapshot_capture() { return m_prevent_snapshots != 0; }

private:
    bool layers_height_allowed() const;

    void update_fff_scene();
    void undo_redo_to(std::vector<UndoRedo::Snapshot>::const_iterator it_snapshot);
    void update_after_undo_redo(const UndoRedo::Snapshot &snapshot, bool temp_snapshot_was_taken = false);

    // path to project file stored with no extension
    wxString m_project_filename;
    Luminary::UndoRedo::Stack m_undo_redo_stack_main;
    Luminary::UndoRedo::Stack m_undo_redo_stack_gizmos;
    Luminary::UndoRedo::Stack *m_undo_redo_stack_active = &m_undo_redo_stack_main;
    int m_prevent_snapshots = 0; /* Used for avoid of excess "snapshoting".
                                                              * Like for "delete selected" or "set numbers of copies"
                                                              * we should call tack_snapshot just ones
                                                              * instead of calls for each action separately
                                                              * */

    // vector of all warnings generated by last slicing
    std::vector<std::pair<Luminary::PrintStateBase::Warning, size_t>> current_warnings;
    bool show_warning_dialog{false};
};

// pattern_3mf and pattern_zip match any name ending in those letters; they have no [.] before the extension.
const std::regex Plater::priv::pattern_bundle(".*[.](amf|amf[.]xml|3mf)", std::regex::icase);
const std::regex Plater::priv::pattern_3mf(".*3mf", std::regex::icase);
const std::regex Plater::priv::pattern_any_amf(".*[.](amf|amf[.]xml|zip[.]amf)", std::regex::icase);
const std::regex Plater::priv::pattern_zip(".*zip", std::regex::icase);
const std::regex Plater::priv::pattern_step(".*[.](step|stp)", std::regex::icase);

Plater::priv::priv(Plater *q, MainFrame *main_frame)
    : q(q)
    , main_frame(main_frame)
    , config(Luminary::DynamicPrintConfig::new_from_defaults_keys(
          {"bed_shape", "bed_custom_texture", "bed_custom_model", "complete_objects", "duplicate_distance",
           "extruder_clearance_radius", "extruder_clearance_height", "skirts", "skirt_distance", "brim_width",
           "brim_separation", "brim_type", "variable_layer_height", "nozzle_diameter", "single_extruder_multi_material",
           "wipe_tower", "wipe_tower_width", "wipe_tower_brim_width", "wipe_tower_cone_angle",
           "wipe_tower_extra_spacing", "wipe_tower_extra_flow", "wipe_tower_extruder", "extruder_colour",
           "filament_colour", "filament_transmission_distance", "max_print_height", "printer_model", "printer_notes",
           "printer_technology",
           // These values are necessary to construct SlicingParameters by the Canvas3D variable layer height editor.
           "layer_height", "first_layer_height", "min_layer_height", "max_layer_height", "brim_width", "perimeters",
           "perimeter_extruder", "fill_density", "infill_extruder", "top_solid_layers", "support_material",
           "support_material_extruder", "support_material_interface_extruder", "support_material_contact_distance",
           "support_material_bottom_contact_distance", "raft_layers"}))
    , sidebar(new Sidebar(q))
    , notification_manager(std::make_unique<NotificationManager>(q))
    , m_worker{q, std::make_unique<NotificationProgressIndicator>(notification_manager.get()), "ui_worker"}
    , delayed_scene_refresh(false)
    , view_toolbar(GLToolbar::Radio, "View")
    , collapse_toolbar(GLToolbar::Normal, "Collapse")
    , m_project_filename(wxEmptyString)
{
}

#ifdef PREFLIGHT_TEST_HOOKS
// PREFLIGHT_PREVIEW_PREPARE=0 leaves every slice's Preview preparation to the UI thread's load, the path a result
// without a preparation takes. Read once per session.
static bool preview_prepare_disabled()
{
    static const bool disabled = []()
    {
        const char *env = std::getenv("PREFLIGHT_PREVIEW_PREPARE");
        return env != nullptr && std::string(env) == "0";
    }();
    return disabled;
}

// PREFLIGHT_CAL_EXPORT=<file> answers the plater's save dialogs, the G-code one and the one of the other exports, with
// that path, as a user who picked it would: a script cannot answer a system file dialog. Empty when it is not set.
static wxString calibration_test_export_path()
{
    const char *env = boost::nowide::getenv("PREFLIGHT_CAL_EXPORT");
    return env != nullptr ? from_u8(env) : wxString();
}

// PREFLIGHT_CAL_NO_STORE=1: Send asks the system's password store nothing and goes on as if it held no password
static bool calibration_test_no_password_store()
{
    const char *env = boost::nowide::getenv("PREFLIGHT_CAL_NO_STORE");
    return env != nullptr && std::string(env) == "1";
}
#endif // PREFLIGHT_TEST_HOOKS

// The value of a registered counter; 0 for a name the registry does not hold, whose site has not fired yet
static uint64_t registered_counter(const char *name)
{
    for (const auto &[row, value] : DbgCounters::inst().values())
        if (row == name)
            return value;
    return 0;
}

// The folder of the calibration tests' lists of runs, under the data directory
static fs::path calibration_runs_folder()
{
    return fs::path(data_dir()) / "calibration_runs";
}

// A modal dialog is shown, or the main frame is disabled under one
static bool calibration_modal_shown(const MainFrame *frame)
{
    if (frame == nullptr || !frame->IsEnabled())
        return true;
    for (const wxWindow *window : wxTopLevelWindows)
        if (const auto *dialog = dynamic_cast<const wxDialog *>(window); dialog != nullptr && dialog->IsModal())
            return true;
    return false;
}

// Cleans a file's name the way a menu label is cleaned and replaces each '<' and '>' with '_', for a box about a
// calibration test, since the box reads its text as markup
static std::string calibration_box_name(const std::string &file_name)
{
    std::string name = Luminary::CalibrationJson::clean(file_name, Luminary::CalibrationJson::CAP_LABEL);
    std::replace_if(name.begin(), name.end(), [](char c) { return c == '<' || c == '>'; }, '_');
    return name;
}

// A calibration file that reaches the plate any way but through the Calibration menu is refused. One box shows the
// file's name and says to open the test from the menu, and the refusal is counted with the site that refused it. The
// reader is not run.
static void show_calibration_as_plain_input(wxWindow *parent, const fs::path &file, const char *site)
{
    const bool fault = crash::tainted();
    DBG_COUNT_LOAD("CAL_PLAIN_INPUT_REFUSED");
    dbg_log(DBG_ALL, 0., "CALLOCK", fault ? "PLAIN_INPUT_REFUSED site=%s fault=yes" : "PLAIN_INPUT_REFUSED site=%s",
            site);
    // While a fault is being recovered the recovery owns the screen: the refusal is counted and no box is shown
    if (fault)
        return;
    // TRN: %1% is the name of a file.
    show_error(parent, format(_u8L("\"%1%\" is a calibration test. Calibration tests can only be opened from the "
                                   "Calibration menu."),
                              calibration_box_name(file.filename().string())));
}

void Plater::priv::init()
{
    for (int i = 0; i < s_multiple_beds.get_max_beds(); ++i)
    {
        gcode_results.emplace_back();
        fff_prints.emplace_back(std::make_unique<Print>());
        // The crash report's pipeline notes and scopes name the bed each print slices
        fff_prints.back()->set_bed_index(i);
    }

    background_process.set_fff_print(fff_prints.front().get());
    background_process.set_gcode_result(&gcode_results.front());
    background_process.set_thumbnail_cb([this](const ThumbnailsParams &params)
                                        { return this->generate_thumbnails(params, Camera::EType::Ortho); });
    // Each run's last step prepares the Preview of its G-code on the slicing thread; decided here, on the UI thread,
    // when the run starts. Only the editor's active bed is prepared: autoslicing runs the other beds' prints, which a
    // bed switch loads on the UI thread.
    background_process.set_preview_preparer_factory(
        [this](std::string &skip_reason) -> BackgroundSlicingProcess::PreviewPreparer
        {
            if (!wxGetApp().is_editor())
            {
                skip_reason = "not the editor";
                return {};
            }
            if (s_multiple_beds.is_autoslicing())
            {
                skip_reason = "autoslicing";
                return {};
            }
            if (background_process.fff_print() != &q->active_fff_print())
            {
                skip_reason = "not the active bed's print";
                return {};
            }
#ifdef PREFLIGHT_TEST_HOOKS
            if (preview_prepare_disabled())
            {
                skip_reason = "disabled by PREFLIGHT_PREVIEW_PREPARE=0";
                return {};
            }
#endif
            if (preview == nullptr || preview->get_canvas3d() == nullptr)
            {
                skip_reason = "no Preview";
                return {};
            }
            // Taken now, on the UI thread: the preparer runs on the slicing thread. The view snapshot is what the
            // load will install with (the palettes as the Preview will give them), so the preparation also builds
            // the enabled lists and the colors; the install rebuilds whatever reads a setting changed meanwhile.
            const GCodeViewer &gcode_viewer = preview->get_canvas3d()->get_gcode_viewer();
            libvgcode::PrepareSettings settings = gcode_viewer.get_prepare_settings();
            std::vector<std::string> tool_colors;
            std::vector<std::string> color_print_colors;
            preview->get_color_strings(tool_colors, color_print_colors);
            settings.view = gcode_viewer.get_load_view_settings(tool_colors, color_print_colors);
            const int bed = s_multiple_beds.get_active_bed();
            return [settings, bed](const GCodeProcessorResult &result, const std::function<void(float)> &progress,
                                   const std::function<bool()> &canceled)
            {
                return std::make_shared<PreparedPreview>(
                    GCodeViewer::prepare_preview(result, bed, false, settings, progress, canceled));
            };
        });
    slicing_event_poster = std::make_unique<SlicingEventPoster_wx>(this->q, EVT_SLICING_UPDATE, EVT_SLICING_COMPLETED,
                                                                   EVT_PROCESS_COMPLETED, EVT_EXPORT_BEGAN);
    background_process.set_slicing_event_poster(slicing_event_poster.get());

    // Default printer technology for default config.
    background_process.select_technology(this->printer_technology);
    // Register progress callback from the Print class to the Plater.

    auto statuscb = [this](const Luminary::PrintBase::SlicingStatus &status)
    {
        slicing_event_poster->postSlicingStatus(status);
    };
    std::for_each(fff_prints.begin(), fff_prints.end(),
                  [statuscb](std::unique_ptr<Print> &p) { p->set_status_callback(statuscb); });
    this->q->Bind(EVT_SLICING_UPDATE, &priv::on_slicing_update, this);

    view3D = new View3D(q, bed, &model, config, &background_process);
    preview = new Preview(q, bed, &model, config, &background_process, &gcode_results,
                          [this]() { schedule_background_process(); });
#ifdef _WIN32
    // Hidden before any layout, so it never takes half the row beside the 3D view. The drawing surface of its canvas
    // would keep that size, and the first switch to the Preview would show it in the corner until the first frame.
    preview->Hide();
#endif

    // set default view_toolbar icons size equal to GLGizmosManager::Default_Icons_Size
    view_toolbar.set_icons_size(GLGizmosManager::Default_Icons_Size);

    panels.push_back(view3D);
    panels.push_back(preview);

    this->background_process_timer.SetOwner(this->q, 0);
    this->q->Bind(wxEVT_TIMER,
                  [this](wxTimerEvent &evt)
                  {
                      if (!this->suppressed_backround_processing_update)
                          this->update_restart_background_process(false, false);
                  });
    // A calibration file's open that waits asks again at each tick of a timer that is its own owner
    calibration_open_timer.Bind(wxEVT_TIMER, [this](wxTimerEvent &) { run_waiting_calibration_open(); });
    // So does a read of the Runs list while another preFlight holds its lock
    calibration_runs_timer.Bind(wxEVT_TIMER, [this](wxTimerEvent &) { retry_calibration_runs(); });

    update();

    auto *hsizer = new wxBoxSizer(wxHORIZONTAL);
    panel_sizer = new wxBoxSizer(wxHORIZONTAL);
    panel_sizer->Add(view3D, 1, wxEXPAND | wxALL, 0);
    panel_sizer->Add(preview, 1, wxEXPAND | wxALL, 0);
    panels = {view3D, preview};

#ifdef __WXGTK3__
    // On GTK the sidebar sits beside the canvas in the sizer. Floating it over the GL canvas needs a native
    // X window of its own, and every repaint of a native child window lands in two frames, the second with
    // its widgets missing: a visible flicker on each pointer move between inputs. The strip callbacks below
    // report no strip while it is shown, so the scene is framed on the whole canvas beside it and keeps its
    // place when the sidebar hides.
    if (wxGetApp().legacy_prepare_layout())
    {
        hsizer->Add(panel_sizer, 1, wxEXPAND | wxALL, 0);
        hsizer->Add(sidebar, 0, wxEXPAND);
    }
    else
    {
        hsizer->Add(sidebar, 0, wxEXPAND);
        hsizer->Add(panel_sizer, 1, wxEXPAND | wxALL, 0);
    }
    q->SetSizer(hsizer);
#else
    // The sidebar is in no sizer: it floats over the current panel's canvas, on the sidebar's side, so the
    // canvas never resizes when the sidebar is shown or hidden and the scene stays put.
    hsizer->Add(panel_sizer, 1, wxEXPAND | wxALL, 0);
    q->SetSizer(hsizer);

    // The floating sidebar is outside any sizer, so it follows its panel's size by hand.
    view3D->Bind(wxEVT_SIZE, &priv::on_panel_size, this);
    preview->Bind(wxEVT_SIZE, &priv::on_panel_size, this);
#endif

    if (wxGetApp().is_editor())
    {
        menus.init(q);

        // Events:

        // Preset change event
        this->q->Bind(EVT_OBJ_LIST_OBJECT_SELECT, [this](wxEvent &) { priv::selection_changed(); });
        this->q->Bind(EVT_SCHEDULE_BACKGROUND_PROCESS, [this](SimpleEvent &) { this->schedule_background_process(); });
        this->q->Bind(EVT_FORCE_INVALIDATE_SLICE, [this](SimpleEvent &) { this->q->force_invalidate_slice(); });
    }

    wxGLCanvas *view3D_canvas = view3D->get_wxglcanvas();
    // Once for each canvas, never at a change of view; unbound before the frame's teardown hides it
    view3D_canvas->Bind(wxEVT_KILL_FOCUS, &priv::on_canvas_kill_focus, this);

    view3D_event_poster = std::make_unique<CanvasEventPoster_wx>(view3D_canvas);
    view3D->get_canvas3d()->set_event_poster(view3D_event_poster.get());
    view3D->get_canvas3d()->set_camera(&camera);
    view3D->get_canvas3d()->set_shader_getters([](const std::string &name) { return wxGetApp().get_shader(name); },
                                               []() { return wxGetApp().get_current_shader(); });
    view3D->get_canvas3d()->set_imgui(wxGetApp().imgui());
    view3D->get_canvas3d()->set_app_state([] { return wxGetApp().is_editor(); },
                                          [] { return wxGetApp().is_gcode_viewer(); },
                                          [] { return wxGetApp().em_unit(); }, [] { return wxGetApp().dark_mode(); },
                                          [] { return (int) wxGetApp().get_mode(); },
                                          [] { return wxGetApp().extruders_edited_cnt(); },
                                          [] { return (int) wxGetApp().plater()->printer_technology(); });
    view3D->get_canvas3d()->set_notification_manager(notification_manager.get());
    view3D->get_canvas3d()->set_mouse3d_controller(&mouse3d_controller);
    view3D->get_canvas3d()->set_collapse_toolbar(&collapse_toolbar);
    view3D->get_canvas3d()->set_view_toolbar(&view_toolbar);
    view3D->get_canvas3d()->get_selection().set_obj_manipul_callbacks(
        []
        {
            return wxGetApp().obj_manipul() ? wxGetApp().obj_manipul()->get_coordinates_type()
                                            : ECoordinatesType::World;
        },
        [] { return wxGetApp().obj_manipul() ? wxGetApp().obj_manipul()->get_uniform_scaling() : false; },
        []
        {
            if (wxGetApp().obj_manipul())
                wxGetApp().obj_manipul()->reset_cache();
        },
        []
        {
            if (wxGetApp().obj_manipul())
                wxGetApp().obj_manipul()->set_dirty();
        },
        [this] { q->suppress_snapshots(); }, [this] { q->allow_snapshots(); });
    view3D->get_canvas3d()->set_toolbar_queries(
        [this] { return q->can_delete(); }, [this] { return q->can_delete_all(); }, [this] { return q->can_arrange(); },
        [this] { return q->can_copy_to_clipboard(); }, [this] { return q->can_paste_from_clipboard(); },
        [this] { return q->can_increase_instances(); }, [this] { return q->can_decrease_instances(); },
        [this] { return q->can_split_to_objects(); }, [this] { return q->can_split_to_volumes(); },
        [this] { return !q->get_last_loaded_gcode().empty(); }, [this] { q->suppress_snapshots(); },
        [this] { q->allow_snapshots(); }, [](bool &is_custom) { return wxGetApp().toolbar_icon_scale(is_custom); },
        [](float s) { wxGetApp().set_auto_toolbar_icon_scale(s); }, [this] { return q->init_view_toolbar(); },
        [this] { return q->init_collapse_toolbar(); },
        [this](int lo, int hi) { q->set_preview_layers_slider_values_range(lo, hi); });
    view3D->get_canvas3d()->set_app_config(wxGetApp().app_config);
    view3D->get_canvas3d()->set_preset_bundle(wxGetApp().preset_bundle);
    view3D->get_canvas3d()->set_build_volume_getter([this]() -> const BuildVolume & { return q->build_volume(); });
    view3D->get_canvas3d()->set_screen_scale_factor_getter(
        [this]() -> float { return static_cast<float>(wxDisplay(q).GetScaleFactor()); });
    view3D->get_canvas3d()->set_has_selected_cut_object([]() -> bool
                                                        { return wxGetApp().obj_list()->has_selected_cut_object(); });
    view3D->get_canvas3d()->set_plater_action_callbacks(
        [this] { q->enter_gizmos_stack(); }, [this] { q->leave_gizmos_stack(); },
        [this] { return q->is_project_dirty(); }, [this](const DynamicPrintConfig &cfg) { q->on_config_change(cfg); },
        [this](ModelVolume &mv, const std::string &msg) { q->clear_before_change_volume(mv, msg); },
        [this](size_t idx) { q->remove(idx); }, [this](int idx) { q->changed_mesh(idx); }, [this]() -> std::string
        { return q->active_fff_print().validate(); }, [this] { return q->is_background_process_update_scheduled(); },
        [this](int step, const ModelObject &obj, bool postpone)
        { q->reslice_FFF_until_step(static_cast<PrintObjectStep>(step), obj, postpone); },
        [this](const std::string &name, int type)
        { this->take_snapshot(name, static_cast<UndoRedo::SnapshotType>(type)); });
    view3D->get_canvas3d()->set_apply_cut_callback([this](size_t idx, const ModelObjectPtrs &objs)
                                                   { q->apply_cut_object_to_model(idx, objs); });
    view3D->get_canvas3d()->set_job_worker_getter([this]() -> Worker & { return q->get_ui_job_worker(); });
    view3D->get_canvas3d()->set_reorder_volumes_callback(
        [](int obj_idx, const ModelVolume *target_vol)
        {
            ObjectList *obj_list = wxGetApp().obj_list();
            wxDataViewItemArray sel = obj_list->reorder_volumes_and_get_selection(obj_idx,
                                                                                  [target_vol](const ModelVolume *vol)
                                                                                  { return vol == target_vol; });
            if (!sel.IsEmpty())
                obj_list->select_item(sel.front());
        });
    view3D->get_canvas3d()->get_gcode_viewer().set_plater_callbacks(
        [this](bool e) { q->enable_preview_moves_slider(e); }, [this] { q->update_preview_moves_slider(); },
        [this](std::optional<int> lo, std::optional<int> hi) { q->update_preview_moves_slider(lo, hi); },
        [this](bool k) { q->set_keep_current_preview_type(k); }, [this] { return q->is_sidebar_collapsed(); },
        [this]() -> const BuildVolume & { return q->build_volume(); }, [this]() -> Model & { return model; },
        [this](const std::vector<Vec2d> &shape, double h, const std::string &tex, const std::string &mdl, bool force)
        { q->set_bed_shape(shape, h, tex, mdl, force); }, [this] { q->set_default_bed_shape(); });
    // The calibration window is drawn behind the notes, in the frame of the canvas that is shown
    view3D->get_canvas3d()->set_render_callbacks(
        [this]
        {
            q->render_notes_dialog();
            if (current_panel == view3D)
                q->render_calibration_window();
        },
        [this](GLCanvas3D &canvas) { q->render_sliders(canvas); });
    view3D->get_canvas3d()->set_misc_callbacks([this] { return q->is_slicing(); },
                                               [this] { return q->get_extruder_colors_from_plater_config(); },
                                               [](std::function<void()> fn) { wxGetApp().CallAfter(std::move(fn)); },
                                               [] { return wxGetApp().init_opengl(); },

#if ENABLE_ENVIRONMENT_MAP
                                               [this] { q->init_environment_texture(); },
#else
                                               nullptr,
#endif
#if ENABLE_PROJECT_DIRTY_STATE_DEBUG_WINDOW
                                               [this] { q->render_project_state_debug_window(); },
#else
                                               nullptr,
#endif
#if ENABLE_OBJECT_MANIPULATION_DEBUG
                                               []
                                               {
                                                   if (wxGetApp().obj_manipul())
                                                       wxGetApp().obj_manipul()->render_debug_window();
                                               }
#else
                                               nullptr
#endif
    );
    view3D->get_canvas3d()->set_undo_redo_callbacks([this] { return q->can_undo(); }, [this] { return q->can_redo(); },
                                                    [this](bool is_undo, int idx, const char **out)
                                                    { return q->undo_redo_string_getter(is_undo, idx, out); },
                                                    [this](bool is_undo, std::string &out)
                                                    { q->undo_redo_topmost_string_getter(is_undo, out); },
                                                    [this](int idx) { q->undo_to(idx); },
                                                    [this](int idx) { q->redo_to(idx); });
    view3D->get_canvas3d()->set_plater_queries(
        [this] { return q->is_preview_shown(); }, [this] { return q->is_view3D_shown(); },
        [this] { return q->is_preview_loaded(); }, [this] { return q->can_layers_editing(); },
        [this] { return q->is_sidebar_collapsed(); }, [this]() -> std::vector<std::unique_ptr<Print>> &
        { return q->get_fff_prints(); }, [this] { return q->is_render_statistic_dialog_visible(); });
    view3D->get_canvas3d()->set_obj_manipul_callbacks(
        []
        {
            if (wxGetApp().obj_manipul())
                wxGetApp().obj_manipul()->set_dirty();
        },
        []
        {
            return wxGetApp().obj_manipul() ? wxGetApp().obj_manipul()->get_coordinates_type()
                                            : ECoordinatesType::World;
        },
        [] { return wxGetApp().obj_manipul() ? wxGetApp().obj_manipul()->get_uniform_scaling() : false; });

    if (wxGetApp().is_editor())
    {
        // 3DScene events:
        view3D_canvas->Bind(EVT_GLCANVAS_SCHEDULE_BACKGROUND_PROCESS,
                            [this](SimpleEvent &) { this->schedule_background_process(); });
        view3D_canvas->Bind(EVT_GLCANVAS_FORCE_INVALIDATE_SLICE,
                            [this](SimpleEvent &) { this->q->force_invalidate_slice(); });
        view3D_canvas->Bind(EVT_GLCANVAS_OBJECT_SELECT, &priv::on_object_select, this);
        view3D_canvas->Bind(EVT_GLCANVAS_RIGHT_CLICK, &priv::on_right_click, this);
        view3D_canvas->Bind(EVT_GLCANVAS_REMOVE_OBJECT, [this](SimpleEvent &) { q->remove_selected(); });
        view3D_canvas->Bind(EVT_GLCANVAS_ARRANGE, [this](SimpleEvent &) { this->q->arrange(false); });
        view3D_canvas->Bind(EVT_GLCANVAS_ARRANGE_CURRENT_BED, [this](SimpleEvent &) { this->q->arrange(true); });
        view3D_canvas->Bind(EVT_GLCANVAS_SELECT_ALL, [this](SimpleEvent &) { this->q->select_all(); });
        view3D_canvas->Bind(EVT_GLCANVAS_QUESTION_MARK, [](SimpleEvent &) { wxGetApp().keyboard_shortcuts(); });
        view3D_canvas->Bind(EVT_GLCANVAS_INCREASE_INSTANCES,
                            [this](Event<int> &evt)
                            {
                                if (evt.data == 1)
                                    this->q->increase_instances();
                                else if (this->can_decrease_instances())
                                    this->q->decrease_instances();
                            });
        view3D_canvas->Bind(EVT_GLCANVAS_INSTANCE_MOVED,
                            [this](SimpleEvent &)
                            {
                                // A move that put an instance of a calibration test on another bed is put back and
                                // refused
                                if (model.calibration() != nullptr && calibration_off_first_bed())
                                    q->calibration_refuses("move_other_bed");
                                update();
                            });
        view3D_canvas->Bind(EVT_GLCANVAS_FORCE_UPDATE, [this](SimpleEvent &) { update(); });
        view3D_canvas->Bind(EVT_GLCANVAS_WIPETOWER_TOUCHED, [this](SimpleEvent &) { update(); });
        view3D_canvas->Bind(EVT_GLCANVAS_INSTANCE_ROTATED, [this](SimpleEvent &) { update(); });
        view3D_canvas->Bind(EVT_GLCANVAS_RESET_SKEW, [this](SimpleEvent &) { update(); });
        view3D_canvas->Bind(EVT_GLCANVAS_INSTANCE_SCALED, [this](SimpleEvent &) { update(); });
        view3D_canvas->Bind(EVT_GLCANVAS_INSTANCE_MIRRORED, [this](SimpleEvent &) { update(); });
        view3D_canvas->Bind(EVT_GLCANVAS_ENABLE_ACTION_BUTTONS,
                            [this](Event<bool> &evt) { this->sidebar->enable_buttons(evt.data); });
        view3D_canvas->Bind(EVT_GLCANVAS_UPDATE_GEOMETRY, &priv::on_update_geometry, this);
        view3D_canvas->Bind(EVT_GLCANVAS_MOUSE_DRAGGING_STARTED, &priv::on_3dcanvas_mouse_dragging_started, this);
        view3D_canvas->Bind(EVT_GLCANVAS_MOUSE_DRAGGING_FINISHED, &priv::on_3dcanvas_mouse_dragging_finished, this);
        view3D_canvas->Bind(EVT_GLCANVAS_TAB, [this](SimpleEvent &) { select_next_view_3D(); });
        view3D_canvas->Bind(EVT_GLCANVAS_RESETGIZMOS, [this](SimpleEvent &) { reset_all_gizmos(); });
        view3D_canvas->Bind(EVT_GLCANVAS_UNDO, [this](SimpleEvent &) { this->undo(); });
        view3D_canvas->Bind(EVT_GLCANVAS_REDO, [this](SimpleEvent &) { this->redo(); });
        view3D_canvas->Bind(EVT_GLCANVAS_COLLAPSE_SIDEBAR,
                            [this](SimpleEvent &) { this->q->collapse_sidebar(!this->q->is_sidebar_collapsed()); });
        view3D_canvas->Bind(EVT_GLCANVAS_RESET_LAYER_HEIGHT_PROFILE,
                            [this](SimpleEvent &) { this->view3D->get_canvas3d()->reset_layer_height_profile(); });
        view3D_canvas->Bind(EVT_GLCANVAS_ADAPTIVE_LAYER_HEIGHT_PROFILE, [this](Event<float> &evt)
                            { this->view3D->get_canvas3d()->adaptive_layer_height_profile(evt.data); });
        view3D_canvas->Bind(EVT_GLCANVAS_SMOOTH_LAYER_HEIGHT_PROFILE, [this](HeightProfileSmoothEvent &evt)
                            { this->view3D->get_canvas3d()->smooth_layer_height_profile(evt.data); });
        view3D_canvas->Bind(EVT_GLCANVAS_RELOAD_FROM_DISK, [this](SimpleEvent &) { this->reload_all_from_disk(); });

        // 3DScene/Toolbar:
        view3D_canvas->Bind(EVT_GLTOOLBAR_ADD, &priv::on_action_add, this);
        view3D_canvas->Bind(EVT_GLTOOLBAR_DELETE, [this](SimpleEvent &) { q->remove_selected(); });
        view3D_canvas->Bind(EVT_GLTOOLBAR_DELETE_ALL, [this](SimpleEvent &) { delete_all_objects_from_model(); });
        //        view3D_canvas->Bind(EVT_GLTOOLBAR_DELETE_ALL, [q](SimpleEvent&) { q->reset_with_confirm(); });
        view3D_canvas->Bind(EVT_GLTOOLBAR_ARRANGE, [this](SimpleEvent &) { this->q->arrange(false); });
        view3D_canvas->Bind(EVT_GLTOOLBAR_ARRANGE_CURRENT_BED, [this](SimpleEvent &) { this->q->arrange(true); });
        view3D_canvas->Bind(EVT_GLTOOLBAR_COPY, [this](SimpleEvent &) { q->copy_selection_to_clipboard(); });
        view3D_canvas->Bind(EVT_GLTOOLBAR_PASTE, [this](SimpleEvent &) { q->paste_from_clipboard(); });
        view3D_canvas->Bind(EVT_GLTOOLBAR_MORE, [this](SimpleEvent &) { q->increase_instances(); });
        view3D_canvas->Bind(EVT_GLTOOLBAR_FEWER, [this](SimpleEvent &) { q->decrease_instances(); });
        view3D_canvas->Bind(EVT_GLTOOLBAR_SPLIT_OBJECTS, &priv::on_action_split_objects, this);
        view3D_canvas->Bind(EVT_GLTOOLBAR_SPLIT_VOLUMES, &priv::on_action_split_volumes, this);
        view3D_canvas->Bind(EVT_GLTOOLBAR_LAYERSEDITING, &priv::on_action_layersediting, this);
    }
    view3D_canvas->Bind(EVT_GLCANVAS_UPDATE_BED_SHAPE, [this](SimpleEvent &) { q->set_bed_shape(); });
    view3D_canvas->Bind(EVT_GLCANVAS_UPDATE_INFO_ITEMS,
                        [](Event<int> &evt) { wxGetApp().obj_list()->update_info_items(evt.data); });
    view3D_canvas->Bind(EVT_GLCANVAS_OBJ_LIST_SELECTION_CHANGED,
                        [](SimpleEvent &) { wxGetApp().obj_list()->selection_changed(); });
    view3D_canvas->Bind(EVT_GLCANVAS_UPDATE_SELECTIONS,
                        [](SimpleEvent &) { wxGetApp().obj_list()->update_selections(); });
    view3D_canvas->Bind(EVT_GLCANVAS_HIDE_SLICE_BUTTON,
                        [](SimpleEvent &)
                        {
                            if (wxGetApp().mainframe && wxGetApp().mainframe->m_modern_tabbar)
                                wxGetApp().mainframe->m_modern_tabbar->HideSliceButton();
                        });
    view3D_canvas->Bind(EVT_GLCANVAS_SHOW_SLICE_BUTTON,
                        [](SimpleEvent &)
                        {
                            if (wxGetApp().mainframe && wxGetApp().mainframe->m_modern_tabbar)
                                wxGetApp().mainframe->m_modern_tabbar->ShowSliceButton();
                        });
    view3D_canvas->Bind(EVT_GLCANVAS_TOGGLE_RENDER_STATISTIC_DIALOG,
                        [this](SimpleEvent &) { q->toggle_render_statistic_dialog(); });
    view3D_canvas->Bind(EVT_GLCANVAS_SHOW_AUTOSLICING_ACTION_BUTTONS,
                        [this](SimpleEvent &) { q->show_autoslicing_action_buttons(); });
    view3D_canvas->Bind(EVT_GLCANVAS_SWITCH_TO_AUTOSLICING,
                        [](SimpleEvent &) { wxGetApp().sidebar().switch_to_autoslicing_mode(); });
    view3D_canvas->Bind(EVT_GLCANVAS_SWITCH_FROM_AUTOSLICING,
                        [](SimpleEvent &) { wxGetApp().sidebar().switch_from_autoslicing_mode(); });
    view3D_canvas->Bind(EVT_GLCANVAS_OBJECT_LIST_CHANGED, [this](SimpleEvent &) { q->object_list_changed(); });
    view3D_canvas->Bind(EVT_GLCANVAS_COLLAPSE_SIDEBAR_TOGGLE,
                        [this](SimpleEvent &) { q->collapse_sidebar(!q->is_sidebar_collapsed()); });
    view3D_canvas->Bind(EVT_GLCANVAS_MINIMIZE_WINDOW,
                        [](SimpleEvent &)
                        {
                            if (wxGetApp().mainframe)
                                wxGetApp().mainframe->Iconize();
                        });
    view3D_canvas->Bind(EVT_GLCANVAS_TAKE_SNAPSHOT, [this](StringEvent &evt) { this->take_snapshot(evt.data); });
    view3D_canvas->Bind(EVT_GLCANVAS_TAKE_GIZMO_SNAPSHOT, [this](StringEvent &evt)
                        { this->take_snapshot(evt.data, UndoRedo::SnapshotType::GizmoAction); });
    view3D_canvas->Bind(EVT_GLCANVAS_MANIPULATION_DIRTY, [](SimpleEvent &) { wxGetApp().obj_manipul()->set_dirty(); });
    view3D_canvas->Bind(EVT_GLCANVAS_MANIPULATION_UPDATE_AND_SHOW,
                        [](SimpleEvent &) { wxGetApp().obj_manipul()->UpdateAndShow(true); });
    view3D_canvas->Bind(EVT_GLCANVAS_CHANGED_OBJECT,
                        [this](Event<int> &evt)
                        {
                            if (evt.data >= 0 && evt.data < int(this->model.objects.size()))
                                q->changed_object(evt.data);
                        });
    view3D_canvas->Bind(EVT_GLCANVAS_SET_PLATER_DIRTY, [this](SimpleEvent &) { q->set_plater_dirty(true); });
    view3D_canvas->Bind(EVT_GLCANVAS_PLATER_UPDATE, [this](SimpleEvent &) { q->update(); });
    view3D_canvas->Bind(EVT_GLCANVAS_TAB_UPDATE_DIRTY,
                        [](SimpleEvent &) { wxGetApp().get_tab(Preset::TYPE_PRINT)->update_dirty(); });
    view3D_canvas->Bind(EVT_GLCANVAS_OBJ_LIST_UPDATE_AFTER_UNDO_REDO,
                        [](SimpleEvent &) { wxGetApp().obj_list()->update_after_undo_redo(); });
    view3D_canvas->Bind(EVT_GLCANVAS_OBJ_LIST_ADD_OBJECT,
                        [](Event<int> &evt) { wxGetApp().obj_list()->add_object_to_list(evt.data); });
    view3D_canvas->Bind(EVT_GLCANVAS_OBJ_LIST_UPDATE_ITEM_ERROR_ICON,
                        [](Event<int> &evt) { wxGetApp().obj_list()->update_item_error_icon(evt.data, -1); });
    view3D_canvas->Bind(EVT_GLCANVAS_SCALE_SELECTION_TO_FIT_PRINT_VOLUME,
                        [this](SimpleEvent &) { q->scale_selection_to_fit_print_volume(); });

    // Once for each canvas, never at a change of view; unbound before the frame's teardown hides it
    preview->get_wxglcanvas()->Bind(wxEVT_KILL_FOCUS, &priv::on_canvas_kill_focus, this);
    preview_event_poster = std::make_unique<CanvasEventPoster_wx>(preview->get_wxglcanvas());
    preview->get_canvas3d()->set_event_poster(preview_event_poster.get());
    preview->get_canvas3d()->set_camera(&camera);
    preview->get_canvas3d()->set_shader_getters([](const std::string &name) { return wxGetApp().get_shader(name); },
                                                []() { return wxGetApp().get_current_shader(); });
    preview->get_canvas3d()->set_imgui(wxGetApp().imgui());
    preview->get_canvas3d()->set_app_state([] { return wxGetApp().is_editor(); },
                                           [] { return wxGetApp().is_gcode_viewer(); },
                                           [] { return wxGetApp().em_unit(); }, [] { return wxGetApp().dark_mode(); },
                                           [] { return (int) wxGetApp().get_mode(); },
                                           [] { return wxGetApp().extruders_edited_cnt(); },
                                           [] { return (int) wxGetApp().plater()->printer_technology(); });
    preview->get_canvas3d()->set_notification_manager(notification_manager.get());
    preview->get_canvas3d()->set_mouse3d_controller(&mouse3d_controller);
    // The Preview reserves a strip of the sidebar's width on the sidebar's side for the legend or the floating
    // sidebar; the scene is framed beside it, the rect Prepare's canvas has beside its sidebar, so switching
    // views does not move it. A legend folded to its title bar leaves the strip empty and the scene is drawn
    // across it, framed as before.
    preview->get_canvas3d()->set_strip_width_fn(
        [this]()
        {
            if (!wxGetApp().is_editor())
                return 0.0f;
#ifdef __WXGTK3__
            // The sidebar sits beside the canvas, not over it: no strip while it is shown
            if (sidebar->IsShown())
                return 0.0f;
#endif
            return static_cast<float>(sidebar->GetMinSize().GetWidth()) *
                   preview->get_canvas3d()->get_canvas_size().get_scale_factor();
        });
    // With the sidebar hidden the strip is free whenever the legend does not fill it: folded, turned off, or not
    // yet drawn because the slice has no toolpaths.
    preview->get_canvas3d()->set_strip_hidden_fn(
        [this]()
        {
            const GLCanvas3D *canvas = preview->get_canvas3d();
            return !get_config_bool("preview_sidebar") && (!canvas->is_legend_drawn() || canvas->is_legend_collapsed());
        });
    // Prepare reserves the same strip, under the floating sidebar; a collapsed sidebar leaves the strip empty
    // and the scene, framed as before, is drawn across it.
    view3D->get_canvas3d()->set_strip_width_fn(
        [this]()
        {
            if (!wxGetApp().is_editor())
                return 0.0f;
#ifdef __WXGTK3__
            // The sidebar sits beside the canvas, not over it: no strip while it is shown
            if (sidebar->IsShown())
                return 0.0f;
#endif
            return static_cast<float>(sidebar->GetMinSize().GetWidth()) *
                   view3D->get_canvas3d()->get_canvas_size().get_scale_factor();
        });
    view3D->get_canvas3d()->set_strip_hidden_fn([this]() { return sidebar->is_collapsed; });
    // The object list selects into the Prepare canvas's selection; the Preview draws that selection's bounding box.
    preview->get_canvas3d()->set_shown_selection_fn([this]() { return &view3D->get_canvas3d()->get_selection(); });
    preview->get_canvas3d()->set_preview_rectangle_select_fn(
        [this](const Vec2d &corner_min, const Vec2d &corner_max, bool deselect)
        { on_preview_rectangle_select(corner_min, corner_max, deselect); });
    preview->get_canvas3d()->set_collapse_toolbar(&collapse_toolbar);
    preview->get_canvas3d()->set_view_toolbar(&view_toolbar);
    preview->get_canvas3d()->get_selection().set_obj_manipul_callbacks(
        []
        {
            return wxGetApp().obj_manipul() ? wxGetApp().obj_manipul()->get_coordinates_type()
                                            : ECoordinatesType::World;
        },
        [] { return wxGetApp().obj_manipul() ? wxGetApp().obj_manipul()->get_uniform_scaling() : false; },
        []
        {
            if (wxGetApp().obj_manipul())
                wxGetApp().obj_manipul()->reset_cache();
        },
        []
        {
            if (wxGetApp().obj_manipul())
                wxGetApp().obj_manipul()->set_dirty();
        },
        [this] { q->suppress_snapshots(); }, [this] { q->allow_snapshots(); });
    preview->get_canvas3d()->set_toolbar_queries(
        [this] { return q->can_delete(); }, [this] { return q->can_delete_all(); }, [this] { return q->can_arrange(); },
        [this] { return q->can_copy_to_clipboard(); }, [this] { return q->can_paste_from_clipboard(); },
        [this] { return q->can_increase_instances(); }, [this] { return q->can_decrease_instances(); },
        [this] { return q->can_split_to_objects(); }, [this] { return q->can_split_to_volumes(); },
        [this] { return !q->get_last_loaded_gcode().empty(); }, [this] { q->suppress_snapshots(); },
        [this] { q->allow_snapshots(); }, [](bool &is_custom) { return wxGetApp().toolbar_icon_scale(is_custom); },
        [](float s) { wxGetApp().set_auto_toolbar_icon_scale(s); }, [this] { return q->init_view_toolbar(); },
        [this] { return q->init_collapse_toolbar(); },
        [this](int lo, int hi) { q->set_preview_layers_slider_values_range(lo, hi); });
    preview->get_canvas3d()->set_app_config(wxGetApp().app_config);
    preview->get_canvas3d()->set_preset_bundle(wxGetApp().preset_bundle);
    preview->get_canvas3d()->set_build_volume_getter([this]() -> const BuildVolume & { return q->build_volume(); });
    preview->get_canvas3d()->get_gcode_viewer().set_plater_callbacks(
        [this](bool e) { q->enable_preview_moves_slider(e); }, [this] { q->update_preview_moves_slider(); },
        [this](std::optional<int> lo, std::optional<int> hi) { q->update_preview_moves_slider(lo, hi); },
        [this](bool k) { q->set_keep_current_preview_type(k); }, [this] { return q->is_sidebar_collapsed(); },
        [this]() -> const BuildVolume & { return q->build_volume(); }, [this]() -> Model & { return model; },
        [this](const std::vector<Vec2d> &shape, double h, const std::string &tex, const std::string &mdl, bool force)
        { q->set_bed_shape(shape, h, tex, mdl, force); }, [this] { q->set_default_bed_shape(); });
    // The calibration window is drawn behind the notes, in the frame of the canvas that is shown
    preview->get_canvas3d()->set_render_callbacks(
        [this]
        {
            q->render_notes_dialog();
            if (current_panel == preview)
                q->render_calibration_window();
        },
        [this](GLCanvas3D &canvas) { q->render_sliders(canvas); });
    preview->get_canvas3d()->set_misc_callbacks([this] { return q->is_slicing(); },
                                                [this] { return q->get_extruder_colors_from_plater_config(); },
                                                [](std::function<void()> fn) { wxGetApp().CallAfter(std::move(fn)); },
                                                [] { return wxGetApp().init_opengl(); },

#if ENABLE_ENVIRONMENT_MAP
                                                [this] { q->init_environment_texture(); },
#else
                                                nullptr,
#endif
#if ENABLE_PROJECT_DIRTY_STATE_DEBUG_WINDOW
                                                [this] { q->render_project_state_debug_window(); },
#else
                                                nullptr,
#endif
#if ENABLE_OBJECT_MANIPULATION_DEBUG
                                                []
                                                {
                                                    if (wxGetApp().obj_manipul())
                                                        wxGetApp().obj_manipul()->render_debug_window();
                                                }
#else
                                                nullptr
#endif
    );
    preview->get_canvas3d()->set_undo_redo_callbacks([this] { return q->can_undo(); }, [this] { return q->can_redo(); },
                                                     [this](bool is_undo, int idx, const char **out)
                                                     { return q->undo_redo_string_getter(is_undo, idx, out); },
                                                     [this](bool is_undo, std::string &out)
                                                     { q->undo_redo_topmost_string_getter(is_undo, out); },
                                                     [this](int idx) { q->undo_to(idx); },
                                                     [this](int idx) { q->redo_to(idx); });
    preview->get_canvas3d()->set_plater_queries(
        [this] { return q->is_preview_shown(); }, [this] { return q->is_view3D_shown(); },
        [this] { return q->is_preview_loaded(); }, [this] { return q->can_layers_editing(); },
        [this] { return q->is_sidebar_collapsed(); }, [this]() -> std::vector<std::unique_ptr<Print>> &
        { return q->get_fff_prints(); }, [this] { return q->is_render_statistic_dialog_visible(); });
    preview->get_canvas3d()->set_obj_manipul_callbacks(
        []
        {
            if (wxGetApp().obj_manipul())
                wxGetApp().obj_manipul()->set_dirty();
        },
        []
        {
            return wxGetApp().obj_manipul() ? wxGetApp().obj_manipul()->get_coordinates_type()
                                            : ECoordinatesType::World;
        },
        [] { return wxGetApp().obj_manipul() ? wxGetApp().obj_manipul()->get_uniform_scaling() : false; });

    // Preview events:
    preview->get_wxglcanvas()->Bind(EVT_GLCANVAS_QUESTION_MARK, [](SimpleEvent &) { wxGetApp().keyboard_shortcuts(); });
    preview->get_wxglcanvas()->Bind(EVT_GLCANVAS_UPDATE_BED_SHAPE, [this](SimpleEvent &) { q->set_bed_shape(); });
    preview->get_wxglcanvas()->Bind(EVT_GLCANVAS_TAKE_SNAPSHOT,
                                    [this](StringEvent &evt) { this->take_snapshot(evt.data); });
    preview->get_wxglcanvas()->Bind(EVT_GLCANVAS_UPDATE_INFO_ITEMS,
                                    [](Event<int> &evt) { wxGetApp().obj_list()->update_info_items(evt.data); });
    preview->get_wxglcanvas()->Bind(EVT_GLCANVAS_OBJ_LIST_SELECTION_CHANGED,
                                    [](SimpleEvent &) { wxGetApp().obj_list()->selection_changed(); });
    preview->get_wxglcanvas()->Bind(EVT_GLCANVAS_UPDATE_SELECTIONS,
                                    [](SimpleEvent &) { wxGetApp().obj_list()->update_selections(); });
    preview->get_wxglcanvas()->Bind(EVT_GLCANVAS_HIDE_SLICE_BUTTON,
                                    [](SimpleEvent &)
                                    {
                                        if (wxGetApp().mainframe && wxGetApp().mainframe->m_modern_tabbar)
                                            wxGetApp().mainframe->m_modern_tabbar->HideSliceButton();
                                    });
    preview->get_wxglcanvas()->Bind(EVT_GLCANVAS_SHOW_SLICE_BUTTON,
                                    [](SimpleEvent &)
                                    {
                                        if (wxGetApp().mainframe && wxGetApp().mainframe->m_modern_tabbar)
                                            wxGetApp().mainframe->m_modern_tabbar->ShowSliceButton();
                                    });
    preview->get_wxglcanvas()->Bind(EVT_GLCANVAS_TOGGLE_RENDER_STATISTIC_DIALOG,
                                    [this](SimpleEvent &) { q->toggle_render_statistic_dialog(); });
    preview->get_wxglcanvas()->Bind(EVT_GLCANVAS_SHOW_AUTOSLICING_ACTION_BUTTONS,
                                    [this](SimpleEvent &) { q->show_autoslicing_action_buttons(); });
    preview->get_wxglcanvas()->Bind(EVT_GLCANVAS_SWITCH_TO_AUTOSLICING,
                                    [](SimpleEvent &) { wxGetApp().sidebar().switch_to_autoslicing_mode(); });
    preview->get_wxglcanvas()->Bind(EVT_GLCANVAS_SWITCH_FROM_AUTOSLICING,
                                    [](SimpleEvent &) { wxGetApp().sidebar().switch_from_autoslicing_mode(); });
    preview->get_wxglcanvas()->Bind(EVT_GLCANVAS_OBJECT_LIST_CHANGED,
                                    [this](SimpleEvent &) { q->object_list_changed(); });
    preview->get_wxglcanvas()->Bind(EVT_GLCANVAS_COLLAPSE_SIDEBAR_TOGGLE,
                                    [this](SimpleEvent &) { q->collapse_sidebar(!q->is_sidebar_collapsed()); });
    preview->get_wxglcanvas()->Bind(EVT_GLCANVAS_MINIMIZE_WINDOW,
                                    [](SimpleEvent &)
                                    {
                                        if (wxGetApp().mainframe)
                                            wxGetApp().mainframe->Iconize();
                                    });
    preview->get_wxglcanvas()->Bind(EVT_GLCANVAS_PREVIEW_LEFT_CLICK, &priv::on_preview_left_click, this);
    preview->get_wxglcanvas()->Bind(
        EVT_GLCANVAS_RIGHT_CLICK,
        [this](RBtnEvent &evt)
        {
            wxMenu menu;

            // The clipping plane is offered for the object under the cursor.
            const GLVolume *clicked_shell = preview_shell_at(evt.data.first);
            const int clicked_object_id = clicked_shell != nullptr ? clicked_shell->composite_id.object_id : -1;

#ifdef __APPLE__
            // On macOS, use the native popup menu to avoid wxPopupTransientWindow
            // issues with the Cocoa event loop (mouse freeze after dismiss).
            {
                wxMenu nativeMenu;

                // Navigation + export shortcuts, shown above a divider. Editor only:
                // the standalone G-code viewer has no Prepare tab or slice pipeline.
                ModernTabBar *tabbar = (wxGetApp().is_editor() && wxGetApp().mainframe)
                                           ? wxGetApp().mainframe->m_modern_tabbar
                                           : nullptr;
                int prepareId = wxID_NONE;
                int exportId = wxID_NONE; // direct save-to-disk, when it is the sole destination
                int saveId = wxID_NONE;
                int sendId = wxID_NONE;
                int scriptId = wxID_NONE;
                wxMenu *exportSub = nullptr;
                if (tabbar != nullptr)
                {
                    prepareId = wxNewId();
                    wxMenuItem *prepareItem = nativeMenu.Append(prepareId, _L("Back to Prepare"));
                    prepareItem->SetBitmap(*get_bmp_bundle("switch_presets"));

                    if (tabbar->HasSlicedObject())
                    {
                        const bool can_send = tabbar->CanSendToPrinter();
                        const bool can_script = tabbar->CanExportToScript();
                        if (!can_send && !can_script)
                        {
                            // Save to disk is the only destination, so invoke it directly.
                            exportId = wxNewId();
                            wxMenuItem *exportItem = nativeMenu.Append(exportId, _L("Export G-code"));
                            exportItem->SetBitmap(*get_bmp_bundle("export_gcode"));
                        }
                        else
                        {
                            // Multiple destinations, so mirror the slice-button dropdown as a submenu.
                            exportSub = new wxMenu();
                            saveId = wxNewId();
                            wxMenuItem *saveItem = exportSub->Append(saveId, _L("Save locally"));
                            saveItem->SetBitmap(*get_bmp_bundle("save"));
                            if (can_send)
                            {
                                sendId = wxNewId();
                                wxMenuItem *sendItem = exportSub->Append(sendId, _L("Send to printer"));
                                sendItem->SetBitmap(*get_bmp_bundle("export_gcode"));
                            }
                            if (can_script)
                            {
                                scriptId = wxNewId();
                                wxMenuItem *scriptItem = exportSub->Append(scriptId, _L("Export to Script"));
                                scriptItem->SetBitmap(*get_bmp_bundle("cog"));
                            }
                            wxMenuItem *exportParent = nativeMenu.AppendSubMenu(exportSub, _L("Export G-code"));
                            exportParent->SetBitmap(*get_bmp_bundle("export_gcode"));
                        }
                    }

                    nativeMenu.AppendSeparator();
                }

                int clipId = wxNewId();
                int notesId = wxNewId();

                if (clicked_object_id >= 0)
                {
                    wxMenuItem *clipItem = nativeMenu.Append(clipId, _L("Clipping Plane"));
                    clipItem->SetBitmap(*get_bmp_bundle("clip_plane"));
                }
                wxMenuItem *notesItem = nativeMenu.Append(notesId, _L("Notes"));
                notesItem->SetBitmap(*get_bmp_bundle("note"));

                // Single handler covers the top menu and its export submenu. It does not call
                // Skip(), so whichever menu receives the command first consumes it (no double-fire).
                auto on_menu = [this, prepareId, exportId, saveId, sendId, scriptId, clipId, notesId,
                                clicked_object_id](wxCommandEvent &cmd)
                {
                    const int id = cmd.GetId();
                    if (id == prepareId && prepareId != wxID_NONE)
                    {
                        if (wxGetApp().mainframe && wxGetApp().mainframe->m_modern_tabbar)
                            wxGetApp().mainframe->m_modern_tabbar->SelectTab(ModernTabBar::TAB_PREPARE);
                    }
                    else if (id != wxID_NONE && (id == exportId || id == saveId))
                    {
                        q->export_gcode(false);
                    }
                    else if (id == sendId && sendId != wxID_NONE)
                    {
                        q->send_gcode();
                    }
                    else if (id == scriptId && scriptId != wxID_NONE)
                    {
                        q->export_to_script();
                    }
                    else if (id == clipId && clicked_object_id >= 0)
                    {
                        GLCanvas3D *cnv = preview->get_canvas3d();
                        if (cnv != nullptr)
                            cnv->get_gcode_viewer().get_preview_clip_controller().activate(clicked_object_id);
                    }
                    else if (id == notesId)
                    {
                        this->notes_dialog.show(-1);
                    }
                };
                nativeMenu.Bind(wxEVT_MENU, on_menu);
                if (exportSub != nullptr)
                    exportSub->Bind(wxEVT_MENU, on_menu);

                Vec2d mouse_position = evt.data.first;
                wxPoint position(static_cast<int>(mouse_position.x()), static_cast<int>(mouse_position.y()));
                preview->get_wxglcanvas()->PopupMenu(&nativeMenu, position);
            }
#else
            // Build CustomMenu directly (no wxMenu intermediate) to
            // avoid use-after-free when FromWxMenu captures a raw
            // wxMenu* that gets destroyed on dismiss.
            auto customMenu = std::shared_ptr<CustomMenu>(new CustomMenu());

            // Navigation + export shortcuts, shown above a divider. Editor only:
            // the standalone G-code viewer has no Prepare tab or slice pipeline.
            ModernTabBar *tabbar = (wxGetApp().is_editor() && wxGetApp().mainframe)
                                       ? wxGetApp().mainframe->m_modern_tabbar
                                       : nullptr;
            if (tabbar != nullptr)
            {
                int prepareId = wxNewId();
                customMenu->Append(prepareId, _L("Back to Prepare"), *get_bmp_bundle("switch_presets"));
                customMenu->SetCallback(prepareId,
                                        []()
                                        {
                                            if (wxGetApp().mainframe && wxGetApp().mainframe->m_modern_tabbar)
                                                wxGetApp().mainframe->m_modern_tabbar->SelectTab(
                                                    ModernTabBar::TAB_PREPARE);
                                        });

                add_export_gcode_entry(customMenu, /*prepend=*/false);

                customMenu->AppendSeparator();
            }

            // Add Clipping Plane option if an object was clicked
            if (clicked_object_id >= 0)
            {
                int clipId = wxNewId();
                customMenu->Append(clipId, _L("Clipping Plane"), *get_bmp_bundle("clip_plane"));
                customMenu->SetCallback(clipId,
                                        [this, clicked_object_id]()
                                        {
                                            GLCanvas3D *cnv = preview->get_canvas3d();
                                            if (cnv != nullptr)
                                                cnv->get_gcode_viewer().get_preview_clip_controller().activate(
                                                    clicked_object_id);
                                        });
            }

            // Always show Notes option
            {
                int notesId = wxNewId();
                customMenu->Append(notesId, _L("Notes"), *get_bmp_bundle("note"));
                customMenu->SetCallback(notesId, [this]() { this->notes_dialog.show(-1); });
            }

            Vec2d mouse_position = evt.data.first;
            wxPoint position(static_cast<int>(mouse_position.x()), static_cast<int>(mouse_position.y()));
            customMenu->KeepAliveUntilDismissed(customMenu);
            if (!customMenu->GetParent())
                customMenu->Create(preview->get_wxglcanvas());
            wxPoint screenPos = preview->get_wxglcanvas()->ClientToScreen(position);
            customMenu->ShowAt(screenPos, preview->get_wxglcanvas());
#endif
        });
    if (wxGetApp().is_editor())
    {
        preview->get_wxglcanvas()->Bind(EVT_GLCANVAS_TAB, [this](SimpleEvent &) { select_next_view_3D(); });
        preview->get_wxglcanvas()->Bind(EVT_GLCANVAS_COLLAPSE_SIDEBAR, [this](SimpleEvent &)
                                        { this->q->collapse_sidebar(!this->q->is_sidebar_collapsed()); });
    }

    if (wxGetApp().is_gcode_viewer())
        preview->Bind(EVT_GLCANVAS_RELOAD_FROM_DISK, [this](SimpleEvent &) { this->q->reload_gcode_from_disk(); });

    if (wxGetApp().is_editor())
    {
        q->Bind(EVT_SLICING_COMPLETED, &priv::on_slicing_completed, this);
        q->Bind(EVT_PROCESS_COMPLETED, &priv::on_process_completed, this);
        q->Bind(EVT_EXPORT_BEGAN, &priv::on_export_began, this);
        q->Bind(EVT_GLVIEWTOOLBAR_3D, [this](SimpleEvent &) { q->select_view_3D("3D"); });
        q->Bind(EVT_GLVIEWTOOLBAR_PREVIEW, [this](SimpleEvent &) { q->select_view_3D("Preview"); });
        q->Bind(EVT_REGENERATE_BED_THUMBNAILS, &priv::regenerate_thumbnails, this);
    }

    // Drop target:
    main_frame->SetDropTarget(
        new PlaterDropTarget(*main_frame, *q)); // if my understanding is right, wxWindow takes the owenership
    q->Layout();

    set_current_panel(wxGetApp().is_editor() ? static_cast<wxPanel *>(view3D) : static_cast<wxPanel *>(preview));

    // updates camera type from .ini file
    camera.enable_update_config_on_type_change(true);
    camera.set_type(wxGetApp().app_config->get("use_perspective_camera"));

    // Load the 3DConnexion device database.
    mouse3d_controller.load_config(*wxGetApp().app_config);
    // Start the background thread to detect and connect to a HID device (Windows and Linux).
    // Connect to a 3DConnextion driver (OSX).
    mouse3d_controller.init();
#ifdef _WIN32
    // Register an USB HID (Human Interface Device) attach event. evt contains Win32 path to the USB device containing VID, PID and other info.
    // This event wakes up the Mouse3DController's background thread to enumerate HID devices, if the VID of the callback event
    // is one of the 3D Mouse vendors (3DConnexion or Logitech).
    this->q->Bind(EVT_HID_DEVICE_ATTACHED,
                  [this](HIDDeviceAttachedEvent &evt) { mouse3d_controller.device_attached(evt.data); });
    this->q->Bind(EVT_HID_DEVICE_DETACHED,
                  [this](HIDDeviceAttachedEvent &evt) { mouse3d_controller.device_detached(evt.data); });
#endif /* _WIN32 */

    //notification_manager = new NotificationManager(this->q);

    if (wxGetApp().is_editor())
    {
        this->q->Bind(EVT_EJECT_DRIVE_NOTIFICAION_CLICKED,
                      [this](EjectDriveNotificationClickedEvent &) { this->q->eject_drive(); });
        this->q->Bind(EVT_EXPORT_GCODE_NOTIFICAION_CLICKED,
                      [this](ExportGcodeNotificationClickedEvent &) { this->q->export_gcode(true); });
        // EVT_PRESET_UPDATE_AVAILABLE_CLICKED binding removed - update system disabled
        this->q->Bind(
            EVT_REMOVABLE_DRIVE_EJECTED,
            [this](RemovableDriveEjectEvent &evt)
            {
                if (evt.data.second)
                {
                    q->show_action_buttons();
                    notification_manager->close_notification_of_type(NotificationType::ExportFinished);
                    notification_manager->push_notification(
                        NotificationType::CustomNotification,
                        NotificationManager::NotificationLevel::RegularNotificationLevel,
                        format(
                            _L("Successfully unmounted. The device %s(%s) can now be safely removed from the computer."),
                            evt.data.first.name, evt.data.first.path));
                }
                else
                {
                    notification_manager->close_notification_of_type(NotificationType::ExportFinished);
                    notification_manager->push_notification(
                        NotificationType::CustomNotification,
                        NotificationManager::NotificationLevel::ErrorNotificationLevel,
                        format(_L("Ejecting of device %s(%s) has failed."), evt.data.first.name, evt.data.first.path));
                }
            });
        this->q->Bind(EVT_REMOVABLE_DRIVES_CHANGED,
                      [this](RemovableDrivesChangedEvent &)
                      {
                          q->show_action_buttons();
                          // Close notification ExportingFinished but only if last export was to removable
                          notification_manager->device_ejected();
                      });

        // Start the background thread and register this window as a target for update events.
        wxGetApp().removable_drive_manager()->init(this->q);
#ifdef _WIN32
        // Trigger enumeration of removable media on Win32 notification.
        this->q->Bind(EVT_VOLUME_ATTACHED,
                      [this](VolumeAttachedEvent &evt) { wxGetApp().removable_drive_manager()->volumes_changed(); });
        this->q->Bind(EVT_VOLUME_DETACHED,
                      [this](VolumeDetachedEvent &evt) { wxGetApp().removable_drive_manager()->volumes_changed(); });
#endif /* _WIN32 */
    }

    // Initialize the Undo / Redo stack with a first snapshot.
    this->take_snapshot(_L("New Project"), UndoRedo::SnapshotType::ProjectSeparator);
    // Reset the "dirty project" flag.
    m_undo_redo_stack_main.mark_current_as_saved();
    dirty_state.update_from_undo_redo_stack(false);

    this->q->Bind(EVT_LOAD_MODEL_OTHER_INSTANCE,
                  [this](LoadFromOtherInstanceEvent &evt)
                  {
                      BOOST_LOG_TRIVIAL(trace) << "Received load from other instance event.";
                      wxArrayString input_files;
                      for (size_t i = 0; i < evt.data.size(); ++i)
                      {
                          input_files.push_back(from_u8(evt.data[i].string()));
                      }
                      wxGetApp().mainframe->Raise();
                      this->q->load_files(input_files);
                  });
    this->q->Bind(EVT_INSTANCE_GO_TO_FRONT, [this](InstanceGoToFrontEvent &) { bring_instance_forward(); });
    // Downloader and USerAccount Events doesnt need to be binded in viewer.
    // Not binding Account events prevents it from loging in.
    if (wxGetApp().is_editor())
    {
        this->q->Bind(EVT_START_DOWNLOAD_OTHER_INSTANCE,
                      [](StartDownloadOtherInstanceEvent &evt)
                      {
                          BOOST_LOG_TRIVIAL(trace) << "Received url from other instance event.";
                          wxGetApp().mainframe->Raise();
                          for (size_t i = 0; i < evt.data.size(); ++i)
                          {
                              wxGetApp().start_download(evt.data[i]);
                          }
                      });
    }

    wxGetApp().other_instance_message_handler()->init(this->q);

    if (wxGetApp().is_editor())
    {
        // Always start with sidebar visible (not collapsed)
        sidebar->collapse(false);
    }
}

Plater::priv::~priv()
{
    // Must shut down the Mouse3DController thread before destroying the object,
    // otherwise std::thread::~thread() calls std::terminate() if thread is joinable
    mouse3d_controller.shutdown();

    // The panels outlive this object; their size handlers must not reach back into it.
    if (view3D != nullptr)
        view3D->Unbind(wxEVT_SIZE, &priv::on_panel_size, this);
    if (preview != nullptr)
        preview->Unbind(wxEVT_SIZE, &priv::on_panel_size, this);

    if (config != nullptr)
        delete config;
    // Saves the database of visited (already shown) hints into hints.ini.
    notification_manager->deactivate_loaded_hints();
}

void Plater::priv::update(unsigned int flags)
{
    unsigned int update_status = 0;
    const bool force_background_processing_restart =
        (flags & (unsigned int) UpdateParams::FORCE_BACKGROUND_PROCESSING_UPDATE) != 0;
    if (force_background_processing_restart)
        // Update the background process from the current Model, so that reload_scene()
        // pulls the correct data.
        update_status = this->update_background_process(
            false, flags & (unsigned int) UpdateParams::POSTPONE_VALIDATION_ERROR_MESSAGE);
    s_multiple_beds.update_shown_beds(model, q->build_volume(), true);
    this->view3D->reload_scene(false, flags & (unsigned int) UpdateParams::FORCE_FULL_SCREEN_REFRESH);
    this->preview->reload_print();
    if (force_background_processing_restart)
        this->restart_background_process(update_status);
    else
        this->schedule_background_process();
}

void Plater::priv::select_view(const std::string &direction)
{
    if (current_panel == view3D)
        view3D->select_view(direction);
    else if (current_panel == preview)
        preview->select_view(direction);
}

void Plater::priv::apply_free_camera_correction(bool apply /* = true*/)
{
    camera.set_type(wxGetApp().app_config->get("use_perspective_camera"));
    if (apply && !wxGetApp().app_config->get_bool("use_free_camera"))
        camera.recover_from_free_camera();
}

void Plater::priv::select_view_3D(const std::string &name)
{
    if (name == "3D")
        set_current_panel(view3D);
    else if (name == "Preview")
        set_current_panel(preview);

    apply_free_camera_correction(false);
}

void Plater::priv::select_next_view_3D()
{
    if (current_panel == view3D)
        set_current_panel(preview);
    else if (current_panel == preview)
        set_current_panel(view3D);
}

void Plater::priv::collapse_sidebar(bool collapse)
{
    if (sidebar_processing_active())
    {
        // Preview: the sidebar and the legend share the corner, so one replaces the other.
        wxGetApp().app_config->set("preview_sidebar", collapse ? "0" : "1");
        apply_sidebar();
        return;
    }

    // Prepare: the sidebar floats over the canvas, which keeps its size, so the scene does not move.
    sidebar->collapse(collapse);
    apply_sidebar();
    // Rendering before returning to the event loop fills the sidebar's strip with the scene at once.
    if (current_panel == view3D)
        view3D->get_canvas3d()->render();

    // Only update the old collapse toolbar if the user has explicitly enabled it in preferences
    if (wxGetApp().app_config->get_bool("show_collapse_button"))
    {
        // Now update the tooltip in the toolbar.
        std::string new_tooltip = collapse ? _u8L("Expand sidebar") : _u8L("Collapse sidebar");
        new_tooltip += " [Shift+Tab]";
        int id = collapse_toolbar.get_item_id("collapse_sidebar");
        collapse_toolbar.set_tooltip(id, new_tooltip);
        collapse_toolbar.set_enabled(true);
    }
    else
    {
        // Keep the old toolbar disabled when using the new hamburger menu
        collapse_toolbar.set_enabled(false);
    }
}

bool Plater::priv::sidebar_wanted() const
{
    // The G-code viewer has no sidebar
    if (!wxGetApp().is_editor() || current_panel == nullptr)
        return false;
    return current_panel == preview ? get_config_bool("preview_sidebar") : !sidebar->is_collapsed;
}

void Plater::priv::apply_sidebar()
{
    // The sidebar floats over the current panel's canvas instead of taking a layout slot, so the scene and
    // its orbit center stay put when it is shown or hidden.
    const bool editor = wxGetApp().is_editor() && current_panel != nullptr;
    const bool show_sidebar = sidebar_wanted();
#ifdef _WIN32
    // On Windows the sidebar becomes a child of the panel it floats over: as a sibling of the GL canvas
    // its painting is clipped around it. A window raised over the panel from one level up is painted over
    // by every canvas frame, so only a hovered control ever shows.
    if (show_sidebar && sidebar->GetParent() != current_panel)
        sidebar->Reparent(current_panel);
#else
    // Elsewhere it stays a child of the Plater and is raised above the panel it overlaps; reparenting a
    // live window tree corrupts the view hierarchy on macOS.
#endif
    sidebar->Show(show_sidebar);
    // The legend is the sidebar's counterpart in the Preview.
    if (editor && current_panel == preview)
        preview->get_canvas3d()->show_legend(!show_sidebar);

    q->Layout();
#ifndef __WXGTK3__
    // On GTK the sizer has placed the sidebar beside the canvas
    if (show_sidebar)
        place_sidebar();
#endif
    if (GLCanvas3D *canvas = get_current_canvas3D(); canvas != nullptr)
    {
        canvas->set_as_dirty();
        canvas->request_extra_frame();
    }
}

void Plater::priv::place_sidebar()
{
    // Placed in its parent's coordinates over the current panel: the panel's client rect when the sidebar
    // is the panel's child, the panel's rect in the Plater when it is the panel's sibling. The strip is on
    // the sidebar's side: left, or right in the legacy layout.
    const wxRect area = sidebar->GetParent() == current_panel ? wxRect(wxPoint(0, 0), current_panel->GetClientSize())
                                                              : current_panel->GetRect();
    const int width = sidebar->GetMinSize().GetWidth();
    const int x = wxGetApp().legacy_prepare_layout() ? area.GetRight() + 1 - width : area.GetLeft();
    sidebar->SetSize(x, area.GetTop(), width, area.GetHeight());
    sidebar->Raise();
    sidebar->Layout();
}

void Plater::priv::on_panel_size(wxSizeEvent &evt)
{
    evt.Skip();
    // Only the panel the sidebar floats over, and only while the sidebar is visible.
    if (sidebar->IsShown() && evt.GetEventObject() == current_panel)
        place_sidebar();
}

void Plater::priv::reset_all_gizmos()
{
    view3D->get_canvas3d()->reset_all_gizmos();
}

// Called after the Preferences dialog is closed and the program settings are saved.
// Update the UI based on the current preferences.
void Plater::priv::update_ui_from_settings()
{
    apply_free_camera_correction();

    view3D->get_canvas3d()->update_ui_from_settings();
    preview->get_canvas3d()->update_ui_from_settings();

    sidebar->update_ui_from_settings();
    // update Cut gizmo, if it's open
    q->canvas3D()->update_gizmos_on_off_state();
    q->set_current_canvas_as_dirty();
    q->get_current_canvas3D()->request_extra_frame();
}

// Called after the print technology was changed.
// Update the tooltips for "Switch to Settings" button in maintoolbar
void Plater::priv::update_main_toolbar_tooltips()
{
    view3D->get_canvas3d()->update_tooltip_for_settings_item_in_main_toolbar();
}

bool Plater::priv::get_config_bool(const std::string &key) const
{
    return wxGetApp().app_config->get_bool(key);
}

void Plater::notify_about_installed_presets()
{
    const auto &names = wxGetApp().preset_bundle->tmp_installed_presets;
    // show notification about temporarily installed presets
    if (!names.empty())
    {
        std::string notif_text =
            into_u8(_L_PLURAL("The preset below was temporarily installed on the active instance of preFlight",
                              "The presets below were temporarily installed on the active instance of preFlight",
                              names.size())) +
            ":";
        for (const std::string &name : names)
            notif_text += "\n - " + name;
        get_notification_manager()->push_notification(NotificationType::CustomNotification,
                                                      NotificationManager::NotificationLevel::PrintInfoNotificationLevel,
                                                      notif_text);
    }
}

void Plater::notify_extruders_capped(const std::string &source, size_t original_count)
{
    const std::string text = format(
        // TRN: %1% is a file or printer preset name, %2% the extruder count it had, %3% the most preFlight
        // supports, %4% the first extruder removed.
        _u8L("%1%: this printer has %2% extruders; preFlight supports up to %3%. Extruders %4% to %2% were "
             "removed, and anything assigned to them now uses the default extruder."),
        source, original_count, MAX_EXTRUDERS, MAX_EXTRUDERS + 1);
    GuiBudget::snapshot("notification.extruders_capped");
    get_notification_manager()->push_notification(NotificationType::CustomNotification,
                                                  NotificationManager::NotificationLevel::WarningNotificationLevel,
                                                  text);
}

void Plater::notify_capped_printer_presets()
{
    const std::vector<std::string> names = wxGetApp().preset_bundle->printers.take_capped_on_load();
    if (names.empty())
        return;
    std::string text = format(_u8L("These printer presets had more than %1% extruders and now use their first %1%:"),
                              MAX_EXTRUDERS);
    for (const std::string &name : names)
        text += "\n - " + name;
    GuiBudget::snapshot("notification.capped_presets");
    get_notification_manager()->push_notification(NotificationType::CustomNotification,
                                                  NotificationManager::NotificationLevel::WarningNotificationLevel,
                                                  text);
}

void Plater::notify_bed_type_installed_by_file()
{
    const std::optional<BedTypeInstalledByFile> record = wxGetApp().preset_bundle->take_bed_type_installed_by_file();
    if (!record)
        return;
    // One breadcrumb at a time: the one on screen gives way to the newer
    p->close_bed_type_notice();
    const wxString offset = z_offset_text(record->installed.z_offset);
    const std::string text = into_u8(format_wxstr(
        // TRN: A notice shown after a project, a configuration file or a G-code is opened. %1% is the file's name,
        // %2% the build plate it installed on the printer, %3% that plate's Z offset in mm, %4% the build plate it
        // replaced.
        _L("Opening \"%1%\" installed the \"%2%\" build plate, with a Z offset of %3% mm, in place of \"%4%\". "
           "Make sure \"%2%\" is on the printer before you print."),
        record->file, record->installed.name, offset, record->replaced));
    get_notification_manager()->push_notification(NotificationType::BedTypeInstalledByFile,
                                                  NotificationManager::NotificationLevel::WarningNotificationLevel,
                                                  text);
    p->bed_type_notice = priv::BedTypeNotice{record->printer, record->installed.name, into_u8(offset)};
    GuiBudget::event("notification.bed_type_installed: " + text);
}

void Plater::close_stale_bed_type_notice()
{
    if (!p->bed_type_notice)
        return;
    const priv::BedTypeNotice shown = p->bed_type_shown();
    if (shown.printer == p->bed_type_notice->printer && bed_type_names_equal(shown.plate, p->bed_type_notice->plate) &&
        shown.offset == p->bed_type_notice->offset)
        return;
    p->close_bed_type_notice();
}

void Plater::rename_printer_of_bed_type_notice(const std::string &old_name, const std::string &new_name)
{
    if (p->bed_type_notice && p->bed_type_notice->printer == old_name)
        p->bed_type_notice->printer = new_name;
}

Plater::priv::BedTypeNotice Plater::priv::bed_type_shown() const
{
    const PresetCollection &printers = wxGetApp().preset_bundle->printers;
    const BedType plate = printer_installed_bed_type(printers.get_edited_preset().config);
    return {printers.get_selected_preset_name(), plate.name, into_u8(z_offset_text(plate.z_offset))};
}

void Plater::priv::close_bed_type_notice()
{
    if (!bed_type_notice)
        return;
    bed_type_notice.reset();
    // A breadcrumb the user closed is gone already, and nothing is written for it
    if (!notification_manager->is_notification_shown(NotificationType::BedTypeInstalledByFile))
        return;
    notification_manager->close_notification_of_type(NotificationType::BedTypeInstalledByFile);
    // What the Build plate row shows now, which is why the breadcrumb went
    const BedTypeNotice shown = bed_type_shown();
    GuiBudget::event("notification.bed_type_closed: \"" + shown.printer + "\" \"" + shown.plate + "\" \"" +
                     shown.offset + "\"");
}

void Plater::reset_extruder_assignments_above(size_t count)
{
    if (count == 0)
        return;
    // No undo snapshot: the count is not on the undo stack, so undo could only bring back assignments
    // to extruders that no longer exist (update_after_undo_redo resets them again)
    // The reset is the application's own and no path round the calibration's lock: the seal follows it where it was
    // whole before, and a change it did not hold stays for the next update to count
    const bool reseal = p->calibration_seal_whole();
    size_t reset = p->model.reset_extruders_above(count);
    if (reseal)
        p->take_calibration_seal();
    DynamicPrintConfig &print = wxGetApp().preset_bundle->prints.get_edited_preset().config;
    if (const size_t in_print = print.reset_extruders_above(count); in_print > 0)
    {
        reset += in_print;
        if (Tab *tab = wxGetApp().get_tab(Preset::TYPE_PRINT))
        {
            tab->reload_config();
            tab->update_dirty();
        }
    }
    if (reset == 0)
        return;
    GuiBudget::measure("extruders.assignments_reset", static_cast<long long>(reset));
    // The scene's colours and the slice follow; the object list's column is updated by the caller
    update();
}

std::vector<size_t> Plater::priv::load_files(const std::vector<fs::path> &input_files, bool load_model,
                                             bool load_config, bool imperial_units /* = false*/,
                                             bool *project_loaded /* = nullptr*/)
{
    if (project_loaded != nullptr)
        *project_loaded = false;
    // Nothing is added to a calibration's plate; a project opened as a project ends the test before it gets here
    if (q->calibration_refuses("load_files"))
        return std::vector<size_t>();
    if (input_files.empty())
    {
        return std::vector<size_t>();
    }

    GuiBudget::snapshot("load.begin");
    ScopeGuard budget_load_end([]() { GuiBudget::snapshot("load.end"); });

    auto *nozzle_dmrs = config->opt<ConfigOptionFloats>("nozzle_diameter");

    PlaterAfterLoadAutoArrange plater_after_load_auto_arrange;

    bool one_by_one = input_files.size() == 1 || nozzle_dmrs->values.size() <= 1;
    if (!one_by_one)
    {
        for (const auto &path : input_files)
        {
            if (std::regex_match(path.string(), pattern_bundle))
            {
                one_by_one = true;
                break;
            }
        }
    }

    const auto loading = _L("Loading") + dots;

    // The situation with wxProgressDialog is quite interesting here.
    // On Linux (only), there are issues when settings pages are swapped during project file loading (disabling of controls,
    // see a comment below). This can be bypassed by creating the wxProgressDialog on heap and destroying it
    // when loading a project file. However, creating the dialog on heap causes issues on macOS, where it does not
    // appear at all. Therefore, we create the dialog on stack on Win and macOS, and on heap on Linux, which
    // is the only system that needed the workarounds in the first place.
#ifdef __linux__
    auto progress_dlg = new wxProgressDialog(loading, "", 100, find_toplevel_parent(q),
                                             wxPD_APP_MODAL | wxPD_AUTO_HIDE);
    Luminary::ScopeGuard(
        [&progress_dlg]()
        {
            if (progress_dlg)
                progress_dlg->Destroy();
            progress_dlg = nullptr;
        });
#else
    wxProgressDialog progress_dlg_stack(loading, "", 100, find_toplevel_parent(q), wxPD_APP_MODAL | wxPD_AUTO_HIDE);
    wxProgressDialog *progress_dlg = &progress_dlg_stack;
#endif

    wxBusyCursor busy;

    auto *extra_model = (!load_model || one_by_one) ? nullptr : new Luminary::Model();
    std::vector<size_t> obj_idxs;
    boost::optional<Semver> generator_version;

    int answer_convert_from_meters = wxOK_DEFAULT;
    int answer_convert_from_imperial_units = wxOK_DEFAULT;
    int answer_consider_as_multi_part_objects = wxOK_DEFAULT;
    bool apply_step_import_parameters_to_all{false};

    bool in_temp = false;
    const fs::path temp_path = wxStandardPaths::Get().GetTempDir().utf8_str().data();

    size_t input_files_size = input_files.size();
    for (size_t i = 0; i < input_files_size; ++i)
    {
#ifdef _WIN32
        auto path = input_files[i];
        // On Windows, swap slashes to back slashes: read_from_file() does not understand slashes there and assigns the full path to the names of loaded objects.
        path.make_preferred();
#else   // _WIN32
        // Don't make a copy on Posix. Slash is a path separator, back slashes are not accepted as a substitute.
        const auto &path = input_files[i];
#endif  // _WIN32
        in_temp = (path.parent_path() == temp_path);
        const boost::filesystem::path filename = path.filename();

        const bool type_step = std::regex_match(path.string(), pattern_step);
        if (type_step && !apply_step_import_parameters_to_all &&
            wxGetApp().app_config->get_bool("show_step_import_parameters"))
        {
            double linear_precision = string_to_double_decimal_point(wxGetApp().app_config->get("linear_precision"));
            double angle_precision = string_to_double_decimal_point(wxGetApp().app_config->get("angle_precision"));

            LoadStepDialog dlg(q, filename.string(), linear_precision, angle_precision, (input_files_size - i) > 1);
            if (dlg.ShowModal() == wxID_OK)
            {
                wxGetApp().app_config->set("linear_precision",
                                           float_to_string_decimal_point(dlg.get_linear_precision()));
                wxGetApp().app_config->set("angle_precision", float_to_string_decimal_point(dlg.get_angle_precision()));
                if (dlg.IsCheckBoxChecked())
                    wxGetApp().app_config->set("show_step_import_parameters", "0");
                apply_step_import_parameters_to_all = dlg.IsApplyToAllClicked();
            }
            else
                continue;
        }

        if (progress_dlg)
        {
            progress_dlg->Update(static_cast<int>(100.0f * static_cast<float>(i) /
                                                  static_cast<float>(input_files.size())),
                                 _L("Loading file") + ": " + from_path(filename));
            progress_dlg->Fit();
        }

        const bool type_3mf = std::regex_match(path.string(), pattern_3mf) ||
                              std::regex_match(path.string(), pattern_zip);
        const bool type_any_amf = !type_3mf && std::regex_match(path.string(), pattern_any_amf);

        // A calibration test opens only from the Calibration menu: a calibration file is refused before the loader
        // reads it and passed over, and the other files load
        if (type_3mf && Luminary::is_calibration_3mf(path.string()))
        {
            show_calibration_as_plain_input(q, path, "import");
            continue;
        }

        Luminary::Model model;
        bool is_project_file = false;

#ifdef __linux__
        // On Linux Constructor of the ProgressDialog calls DisableOtherWindows() function which causes a disabling of all children of the find_toplevel_parent(q)
        // And a destructor of the ProgressDialog calls ReenableOtherWindows() function which revert previously disabled children.
        // But if settings pages are unparented from the wxNoteBook during project loading,
        // they will never be enabled after destruction of the ProgressDialog.
        // So, distroy progress_gialog if we are loading project file
        if (input_files_size == 1 && progress_dlg)
        {
            progress_dlg->Destroy();
            progress_dlg = nullptr;
        }
#endif

        DynamicPrintConfig config;
        PrinterTechnology loaded_printer_technology{ptFFF};

        DynamicPrintConfig config_loaded;
        ConfigSubstitutionContext config_substitutions{ForwardCompatibilitySubstitutionRule::Enable};

        if (!type_3mf)
            load_config = false; // just 3mf file contains config

        FileReader::LoadStats load_stats;

        try
        {
            if (load_config)
            {
                model = FileReader::load_model_with_config(path.string(), &config_loaded, &config_substitutions,
                                                           generator_version, FileReader::LoadAttribute::CheckVersion,
                                                           &load_stats);
            }
            else if (load_model)
            {
                if (type_step)
                {
                    double linear_precision = string_to_double_decimal_point(
                        wxGetApp().app_config->get("linear_precision"));
                    double angle_precision = string_to_double_decimal_point(
                        wxGetApp().app_config->get("angle_precision"));
                    model = FileReader::load_model(path.string(), FileReader::LoadAttributes{}, &load_stats,
                                                   std::make_pair(linear_precision, angle_precision));
                }
                else
                    model = FileReader::load_model(path.string(), FileReader::LoadAttributes{}, &load_stats);
            }
        }
        catch (const ConfigurationError &e)
        {
            std::string message = DSKY::format(_L("Failed loading file \"%1%\" due to an invalid configuration."),
                                               filename.string()) +
                                  "\n\n" + e.what();
            DSKY::show_error(q, message);
            continue;
        }
        catch (const std::exception &e)
        {
            DSKY::show_error(q, e.what());
            continue;
        }

        if (!load_stats.step_import_warning.empty())
        {
            notification_manager->push_notification(NotificationType::CustomNotification,
                                                    NotificationManager::NotificationLevel::WarningNotificationLevel,
                                                    _u8L("STEP Import Warning") + "\n" +
                                                        load_stats.step_import_warning);
        }

        if (load_config)
        {
            const bool had_config = !config_loaded.empty();

            if (had_config)
            {
                // Based on the printer technology field found in the loaded config, select the base for the config,
                loaded_printer_technology = Preset::printer_technology(config_loaded);
                if (loaded_printer_technology != ptFFF)
                {
                    // preFlight prints FFF only; the project opens with the FFF base and the load is counted.
                    DBG_COUNT_LOAD("PRINTER_TECHNOLOGY_SLA_REJECTED");
                    loaded_printer_technology = ptFFF;
                    config_loaded.set_key_value("printer_technology", new ConfigOptionEnum<PrinterTechnology>(ptFFF));
                }

                config.apply(static_cast<const ConfigBase &>(FullPrintConfig::defaults()));
                // Set all the nullable values in defaults to nils.
                config.null_nullables();
                // and place the loaded config over the base.
                config += std::move(config_loaded);

                // A newer version may store settings this version does not read, or reads differently
                if (generator_version && *generator_version > Semver(PREFLIGHT_VERSION))
                {
                    DBG_COUNT_LOAD("PROJECT_FROM_NEWER_VERSION");
                    BOOST_LOG_TRIVIAL(warning) << "Project from a newer version: " << filename.string() << " saved by "
                                               << generator_version->to_string();
                    // TRN: %1% is the version of preFlight that saved the project, %2% the version that is running.
                    MessageDialog dialog(q,
                                         format_wxstr(_L("This project was saved by preFlight %1%, which is newer than "
                                                         "this version (%2%). Some of its settings may be missing or "
                                                         "print differently."),
                                                      generator_version->to_string(), PREFLIGHT_VERSION),
                                         _L("Project from a newer version"), wxOK | wxICON_WARNING);
                    dialog.ShowModal();
                }
            }
            else
            {
                // Detection of possible breaking change in 3MF configuration loading sometimes in future.
                if (generator_version && // set only for a file preFlight saved with a readable version
                    *generator_version > Semver(PREFLIGHT_VERSION))
                {
                    wxString title = _L("Configuration was not loaded");
                    const wxString url = "https://preflight3d.com/";
                    // TRN: %1% is filename of the project, %2% is url link.
                    wxString message = format_wxstr(
                        _L("<b>Unable to load configuration from project\n\nFile: </b>%1%\n\n"
                           "This project was created in a newer version of preFlight. Only the geometry was loaded.\n"
                           "Update to the latest version for full compatibility.\nFor more info: <a href=%2%>%2%</a>"),
                        from_path(filename), url);
                    HtmlCapableRichMessageDialog dialog(q, message, title, wxOK, [&url](const std::string &)
                                                        { wxGetApp().open_browser_with_warning_dialog(url); });
                    dialog.ShowModal();
                }
            }

            // Warn when loading a 3mf from another slicer (not preFlight).
            // Some other slicers' files carry a partial config, others carry none.
            // A preFlight tag with an unreadable version is still preFlight's own file.
            if (type_3mf && !load_stats.generator_application.empty() &&
                !is_preflight_application(load_stats.generator_application))
            {
                if (had_config)
                {
                    MessageDialog dlg(q,
                                      format_wxstr(_L("This file was saved by %1%.\n\n"
                                                      "Some settings were imported but may be incomplete.\n"
                                                      "Please review your settings carefully before slicing."),
                                                   load_stats.generator_application),
                                      _L("Import Notice"), wxICON_WARNING | wxOK);
                    dlg.ShowModal();
                }
                else
                {
                    MessageDialog dlg(q,
                                      format_wxstr(_L("This file was saved by %1%.\n\n"
                                                      "No settings could be imported - only geometry was loaded.\n"
                                                      "Please configure your print settings before slicing."),
                                                   load_stats.generator_application),
                                      _L("Import Notice"), wxICON_WARNING | wxOK);
                    dlg.ShowModal();
                }
            }

            if (!config_substitutions.empty())
                show_substitutions_info(config_substitutions.substitutions, filename.string());

            // Notify if post-process scripts were stripped (always stripped for security)
            if (load_stats.post_process_stripped)
            {
                MessageDialog dlg(q,
                                  _L("This project file contained post-processing scripts that were "
                                     "removed for security.\n\n"
                                     "Post-processing is deprecated. Please consider migrating to "
                                     "Pre-processing instead."),
                                  _L("Security Notice"), wxICON_WARNING | wxOK);
                dlg.ShowModal();
            }

            // Handle preprocessing/export scripts from the 3MF.
            // Scripts get a trust dialog; user's existing scripts are always preserved.
            bool import_preprocessing_scripts = false;
            std::map<std::string, std::vector<std::string>> saved_scripts;
            std::map<std::string, std::vector<std::string>> incoming_scripts;
            std::map<std::string, bool> incoming_enable_flags;
            std::string incoming_export_script;
            bool incoming_export_script_enabled = false;

            if (load_stats.scripts_suppressed)
            {
                // Snapshot current preprocessing scripts before the 3MF replaces presets
                auto *bundle = wxGetApp().preset_bundle;
                if (bundle)
                {
                    auto snapshot = [&](const std::string &key, PresetCollection &presets)
                    {
                        auto *opt = presets.get_edited_preset().config.option<ConfigOptionStrings>(key);
                        if (opt)
                            saved_scripts[key] = opt->values;
                    };
                    snapshot("preprocessing_scripts_print", bundle->prints);
                    snapshot("preprocessing_scripts_filament", bundle->filaments);
                    snapshot("preprocessing_scripts_printer", bundle->printers);
                }

                MessageDialog dlg(q,
                                  _L("This project file references Python scripts.\n\n"
                                     "This includes preprocessing scripts (which modify G-code during slicing) "
                                     "and/or export scripts (which handle G-code output). "
                                     "These are Python programs with full access to your system. "
                                     "The scripts themselves are not embedded in the project - "
                                     "only the file paths are stored.\n\n"
                                     "Do you want to add these script references to your configuration?"),
                                  _L("Project References Python Scripts"), wxICON_WARNING | wxYES | wxNO);
                import_preprocessing_scripts = (dlg.ShowModal() == wxID_YES);

                // Save the 3MF's scripts before stripping, then strip from config.
                // After presets load, we'll restore user's scripts and optionally merge 3MF scripts.
                for (const auto &key :
                     {"preprocessing_scripts_print", "preprocessing_scripts_filament", "preprocessing_scripts_printer"})
                {
                    if (auto *opt = config.opt<ConfigOptionStrings>(key))
                    {
                        incoming_scripts[key] = opt->values;
                        opt->values.clear();
                    }
                }
                // Save and strip enable flags - restored after merge if user accepts import
                for (const auto &key :
                     {"preprocessing_enabled_print", "preprocessing_enabled_filament", "preprocessing_enabled_printer"})
                    if (auto *opt = config.opt<ConfigOptionBool>(key))
                    {
                        incoming_enable_flags[key] = opt->value;
                        opt->value = false;
                    }

                // Save and strip export script settings
                if (auto *opt = config.opt<ConfigOptionString>("export_script"))
                {
                    incoming_export_script = opt->value;
                    opt->value.clear();
                }
                if (auto *opt = config.opt<ConfigOptionBool>("export_script_enabled"))
                {
                    incoming_export_script_enabled = opt->value;
                    opt->value = false;
                }
            }

            if (!config.empty())
            {
                PresetBundle *preset_bundle = wxGetApp().preset_bundle;
                // A project with no build plate list leaves the plates of the printer it is laid over as they are,
                // so the comparison below finds no plate setting that differs
                preset_bundle->printers.keep_bed_types_of_named_preset(config);
                // The objects' assignments to the removed extruders go to default below, with any
                // other assignment above the count the printer ends up with
                if (const size_t capped = Preset::normalize(config); capped > 0)
                    q->notify_extruders_capped(into_u8(from_path(filename)), capped);

                // When loading a project, warn the user if:
                // 1. The project uses a different printer profile name, OR
                // 2. The project uses the same name but has different printer settings
                // Print settings and filament settings are expected to differ per-project,
                // but printer profile changes should be explicit user choices.
                const std::string current_printer = preset_bundle->printers.get_selected_preset_name();
                const std::string current_physical_printer =
                    preset_bundle->physical_printers.get_selected_printer_name();
                const auto *project_printer_opt = config.option<ConfigOptionString>("printer_settings_id");
                const std::string project_printer = project_printer_opt ? project_printer_opt->value : "";

                bool should_apply_printer_from_project = true;

                if (!project_printer.empty())
                {
                    const DynamicPrintConfig &current_config = preset_bundle->printers.get_edited_preset().config;

                    if (project_printer != current_printer)
                    {
                        // Different printer profile name - ask to switch
                        MessageDialog dlg(q,
                                          format_wxstr(_L("This project was saved with printer profile:\n\n  %1%\n\n"
                                                          "Your current printer profile is:\n\n  %2%\n\n"
                                                          "Would you like to switch to the project's printer profile?"),
                                                       project_printer, current_printer),
                                          _L("Different Printer Profile"), wxICON_QUESTION | wxYES_NO);

                        should_apply_printer_from_project = (dlg.ShowModal() == wxID_YES);
                    }
                    else
                    {
                        // Same printer name - check if settings differ
                        std::vector<std::string> differing_options;

                        for (const std::string &key : Preset::printer_options())
                        {
                            // The nozzle list grows on its own whenever a project or a print profile installs a
                            // nozzle the printer lacked, so a difference there is not a setting the user changed.
                            // The build plate list only gains the plates the project adds, and the printer keeps its
                            // own Z offset for every plate it has, so a difference there is not a setting the
                            // project changes. The installed plate is still compared
                            if (key == "nozzles" || key == "bed_types")
                                continue;
                            const ConfigOption *current_opt = current_config.option(key);
                            const ConfigOption *project_opt = config.option(key);

                            if (current_opt && project_opt && *current_opt != *project_opt)
                            {
                                differing_options.push_back(key);
                            }
                        }

                        if (!differing_options.empty())
                        {
                            // Settings differ - warn user
                            wxString diff_list;
                            size_t max_to_show = std::min(differing_options.size(), size_t(5));
                            for (size_t i = 0; i < max_to_show; ++i)
                            {
                                diff_list += "  - " + differing_options[i] + "\n";
                            }
                            if (differing_options.size() > max_to_show)
                            {
                                diff_list += format_wxstr(_L("  ...and %1% more"),
                                                          differing_options.size() - max_to_show);
                            }

                            MessageDialog dlg(
                                q,
                                format_wxstr(
                                    _L("This project contains different printer settings than your current profile '%1%'.\n\n"
                                       "Modified settings:\n%2%\n"
                                       "Would you like to apply the project's printer settings?\n\n"
                                       "Selecting 'No' will keep your current printer settings."),
                                    current_printer, diff_list),
                                _L("Printer Settings Differ"), wxICON_QUESTION | wxYES_NO);

                            should_apply_printer_from_project = (dlg.ShowModal() == wxID_YES);
                        }
                    }

                    if (!should_apply_printer_from_project)
                    {
                        // User wants to keep current printer settings
                        // Instead of erasing (which breaks downstream code expecting these keys),
                        // copy current printer config values over the project's values
                        config.set_key_value("printer_settings_id", new ConfigOptionString(current_printer));
                        for (const std::string &key : Preset::printer_options())
                        {
                            const ConfigOption *current_opt = current_config.option(key);
                            if (current_opt)
                            {
                                config.set_key_value(key, current_opt->clone());
                            }
                        }
                    }
                }

                preset_bundle->load_config_model(filename.string(), std::move(config));
                q->notify_bed_type_installed_by_file();
                q->notify_about_installed_presets();

                //if (loaded_printer_technology == ptFFF && load_model)
                //    CustomGCode::update_custom_gcode_per_print_z_from_config(model.custom_gcode_per_print_z(), &preset_bundle->project_config);

                // For exporting from the 3mf we shouldn't check printer_presets for the containing information about "Print Host upload"
                wxGetApp().load_current_presets(false);

                // Restore or merge preprocessing scripts after presets have been replaced
                if (!saved_scripts.empty())
                {
                    auto restore_or_merge =
                        [&](const std::string &key, PresetCollection &presets, const std::vector<std::string> &incoming)
                    {
                        auto &cfg = presets.get_edited_preset().config;
                        auto *opt = cfg.option<ConfigOptionStrings>(key);
                        if (!opt)
                            return;

                        // Start with the user's saved scripts
                        auto it = saved_scripts.find(key);
                        std::vector<std::string> result = (it != saved_scripts.end()) ? it->second
                                                                                      : std::vector<std::string>();

                        if (import_preprocessing_scripts)
                        {
                            // Merge: add non-duplicate scripts from the 3MF to the end
                            for (const auto &s : incoming)
                            {
                                if (s.empty())
                                    continue;
                                if (std::find(result.begin(), result.end(), s) == result.end())
                                    result.push_back(s);
                            }
                        }

                        opt->values = result;
                    };

                    auto get_incoming = [&](const std::string &key) -> std::vector<std::string>
                    {
                        auto it = incoming_scripts.find(key);
                        return (it != incoming_scripts.end()) ? it->second : std::vector<std::string>();
                    };

                    restore_or_merge("preprocessing_scripts_print", preset_bundle->prints,
                                     get_incoming("preprocessing_scripts_print"));
                    restore_or_merge("preprocessing_scripts_filament", preset_bundle->filaments,
                                     get_incoming("preprocessing_scripts_filament"));
                    restore_or_merge("preprocessing_scripts_printer", preset_bundle->printers,
                                     get_incoming("preprocessing_scripts_printer"));

                    // Restore enable flags from the 3MF when the user accepted the import
                    // and has granted preprocessing consent
                    if (import_preprocessing_scripts &&
                        wxGetApp().app_config->get_bool("preprocessing_consent_accepted"))
                    {
                        auto enable_if_flagged = [&](const std::string &enable_key, PresetCollection &presets)
                        {
                            auto it = incoming_enable_flags.find(enable_key);
                            if (it != incoming_enable_flags.end() && it->second)
                            {
                                auto &cfg = presets.get_edited_preset().config;
                                if (cfg.has(enable_key))
                                    cfg.set_key_value(enable_key, new ConfigOptionBool(true));
                            }
                        };
                        enable_if_flagged("preprocessing_enabled_print", preset_bundle->prints);
                        enable_if_flagged("preprocessing_enabled_filament", preset_bundle->filaments);
                        enable_if_flagged("preprocessing_enabled_printer", preset_bundle->printers);
                    }

                    // Restore export script settings from the 3MF
                    if (import_preprocessing_scripts && !incoming_export_script.empty() &&
                        wxGetApp().app_config->get_bool("preprocessing_consent_accepted"))
                    {
                        auto &cfg = preset_bundle->prints.get_edited_preset().config;
                        if (cfg.has("export_script"))
                            cfg.set_key_value("export_script", new ConfigOptionString(incoming_export_script));
                        if (cfg.has("export_script_enabled") && incoming_export_script_enabled)
                            cfg.set_key_value("export_script_enabled", new ConfigOptionBool(true));
                    }
                }

                // If user chose to keep current printer, restore the physical printer selection
                // (load_current_presets may have changed it)
                if (!should_apply_printer_from_project && !current_physical_printer.empty())
                {
                    preset_bundle->physical_printers.select_printer(current_physical_printer);
                    // Refresh the printer webview tab if it exists
                    wxGetApp().show_printer_webview_tab();
                }
                // Update filament colors for the MM-printer profile in the full config
                // to avoid black (default) colors for Extruders in the ObjectList,
                // when for extruder colors are used filament colors
                if (q->update_filament_colors_in_full_config())
                    sidebar->update_extruder_colors();
                // The objects follow the printer the project now uses: an assignment above its
                // extruder count goes to default, as when the count is lowered
                model.reset_extruders_above(size_t(wxGetApp().extruders_edited_cnt()));
                is_project_file = true;
            }

            this->model.get_custom_gcode_per_print_z_vector() = model.get_custom_gcode_per_print_z_vector();
            this->model.get_wipe_tower_vector() = model.get_wipe_tower_vector();

            if (!in_temp)
                wxGetApp().app_config->update_config_dir(path.parent_path().string());
        }

        if (load_model)
        {
            if (!is_project_file)
            {
                if (load_stats.deleted_objects_cnt > 0)
                {
                    MessageDialog(q,
                                  format_wxstr(_L_PLURAL("Object size from file %s appears to be zero.\n"
                                                         "This object has been removed from the model",
                                                         "Objects size from file %s appears to be zero.\n"
                                                         "These objects have been removed from the model",
                                                         load_stats.deleted_objects_cnt),
                                               from_path(filename)) +
                                      "\n",
                                  _L("The size of the object is zero"), wxICON_INFORMATION | wxOK)
                        .ShowModal();
                }

                if (imperial_units)
                {
                    // Convert even if the object is big.
                    // It's a case, when we load model from STL, saved in imperial units
                    ModelProcessing::convert_from_imperial_units(model, false);
                }
                else if (load_stats.looks_like_saved_in_meters)
                {
                    int answer = answer_convert_from_meters;
                    if (answer_convert_from_meters == wxOK_DEFAULT)
                    {
                        RichMessageDialog dlg(
                            q,
                            format_wxstr(
                                _L_PLURAL(
                                    "The dimensions of the object from file %s seem to be defined in meters.\n"
                                    "The internal unit of preFlight is a millimeter. Do you want to recalculate the dimensions of the object?",
                                    "The dimensions of some objects from file %s seem to be defined in meters.\n"
                                    "The internal unit of preFlight is a millimeter. Do you want to recalculate the dimensions of these objects?",
                                    model.objects.size()),
                                from_path(filename)) +
                                "\n",
                            _L("The object is too small"), wxICON_QUESTION | wxYES_NO);
                        dlg.ShowCheckBox(_L("Apply to all the remaining small objects being loaded."));
                        answer = dlg.ShowModal();
                        if (dlg.IsCheckBoxChecked())
                            answer_convert_from_meters = answer;
                    }
                    if (answer == wxID_YES)
                        ModelProcessing::convert_from_meters(model, true);
                }
                else if (load_stats.looks_like_imperial_units)
                {
                    int answer = answer_convert_from_imperial_units;
                    if (answer_convert_from_imperial_units == wxOK_DEFAULT)
                    {
                        RichMessageDialog dlg(
                            q,
                            format_wxstr(
                                _L_PLURAL(
                                    "The dimensions of the object from file %s seem to be defined in inches.\n"
                                    "The internal unit of preFlight is a millimeter. Do you want to recalculate the dimensions of the object?",
                                    "The dimensions of some objects from file %s seem to be defined in inches.\n"
                                    "The internal unit of preFlight is a millimeter. Do you want to recalculate the dimensions of these objects?",
                                    model.objects.size()),
                                from_path(filename)) +
                                "\n",
                            _L("The object is too small"), wxICON_QUESTION | wxYES_NO);
                        dlg.ShowCheckBox(_L("Apply to all the remaining small objects being loaded."));
                        answer = dlg.ShowModal();
                        if (dlg.IsCheckBoxChecked())
                            answer_convert_from_imperial_units = answer;
                    }
                    if (answer == wxID_YES)
                        ModelProcessing::convert_from_imperial_units(model, true);
                }

                if (load_stats.looks_like_multipart_object)
                {
                    int answer = answer_consider_as_multi_part_objects;
                    if (answer_consider_as_multi_part_objects == wxOK_DEFAULT)
                    {
                        RichMessageDialog dlg(q,
                                              _L("This file contains several objects positioned at multiple heights.\n"
                                                 "Instead of considering them as multiple objects, should \n"
                                                 "the file be loaded as a single object having multiple parts?") +
                                                  "\n",
                                              _L("Multi-part object detected"), wxICON_QUESTION | wxYES_NO);
                        dlg.ShowCheckBox(_L("Apply to all objects being loaded."));
                        answer = dlg.ShowModal();
                        if (dlg.IsCheckBoxChecked())
                            answer_consider_as_multi_part_objects = answer;
                    }
                    if (answer == wxID_YES)
                        ModelProcessing::convert_to_multipart_object(model, nozzle_dmrs->size());
                }
            }

            if ((wxGetApp().get_mode() == comSimple) && type_3mf && model_has_advanced_features(model))
            {
                MessageDialog msg_dlg(
                    q,
                    _L("This file cannot be loaded in a simple mode. Do you want to switch to an advanced mode?") +
                        "\n",
                    _L("Detected advanced data"), wxICON_WARNING | wxOK | wxCANCEL);
                if (msg_dlg.ShowModal() == wxID_OK)
                {
                    if (wxGetApp().save_mode(comAdvanced))
                        view3D->set_as_dirty();
                }
                else
                    continue; // return obj_idxs;
            }

            for (ModelObject *model_object : model.objects)
            {
                if (!type_3mf)
                {
                    model_object->center_around_origin(false);
                    if (type_any_amf && model_object->instances.empty())
                    {
                        ModelInstance *instance = model_object->add_instance();
                        instance->set_offset(-model_object->origin_translation);
                    }
                }
                if (!model_object->instances.empty())
                    model_object->ensure_on_bed(is_project_file);
            }

            if (one_by_one)
            {
                if ((type_3mf && !is_project_file) || type_any_amf)
                    model.center_instances_around_point(this->bed.build_volume().bed_center());
                auto loaded_idxs = load_model_objects(model.objects, is_project_file);
                obj_idxs.insert(obj_idxs.end(), loaded_idxs.begin(), loaded_idxs.end());
            }
            else
            {
                // This must be an .stl or .obj file, which may contain a maximum of one volume.
                for (const ModelObject *model_object : model.objects)
                {
                    extra_model->add_object(*model_object);
                }
            }

            if (is_project_file)
            {
                plater_after_load_auto_arrange.disable();
                if (project_loaded != nullptr)
                {
                    // Not when the load removed objects of the file: the window then holds less than the file does
                    if (load_stats.deleted_objects_cnt == 0)
                        *project_loaded = true;
                    else if (model.objects.empty())
                    {
                        // Every object of the file was removed: its settings are applied and it takes no name
                        DBG_COUNT_LOAD("PROJECT_NOT_NAMED_OBJECTS_REMOVED");
                        BOOST_LOG_TRIVIAL(warning)
                            << "Project not named, the load removed every object of it: " << path.string();
                    }
                }
            }
        }
    }

    if (extra_model != nullptr && extra_model->objects.size() > 1)
    {
        MessageDialog msg_dlg(q,
                              _L("Multiple objects were loaded for a multi-material printer.\n"
                                 "Instead of considering them as multiple objects, should I consider\n"
                                 "these files to represent a single object having multiple parts?") +
                                  "\n",
                              _L("Multi-part object detected"), wxICON_WARNING | wxYES | wxNO);
        if (msg_dlg.ShowModal() == wxID_YES)
        {
            ModelProcessing::convert_to_multipart_object(*extra_model, nozzle_dmrs->values.size());
        }

        auto loaded_idxs = load_model_objects(extra_model->objects);
        obj_idxs.insert(obj_idxs.end(), loaded_idxs.begin(), loaded_idxs.end());
    }

    if (load_model && !in_temp)
    {
        wxGetApp().app_config->update_skein_dir(
            input_files[input_files.size() - 1].parent_path().make_preferred().string());
    }

    // automatic selection of added objects
    if (!obj_idxs.empty() && view3D != nullptr)
    {
        // update printable state for new volumes on canvas3D
        wxGetApp().plater()->canvas3D()->update_instance_printable_state_for_objects(obj_idxs);

        Selection &selection = view3D->get_canvas3d()->get_selection();
        selection.clear();
        for (size_t idx : obj_idxs)
        {
            selection.add_object((unsigned int) idx, false);
        }

        if (view3D->get_canvas3d()->get_gizmos_manager().is_enabled())
            // this is required because the selected object changed and the flatten on face gizmo needs to be updated accordingly
            view3D->get_canvas3d()->update_gizmos_on_off_state();
    }

    GLGizmoSimplify::add_simplify_suggestion_notification(obj_idxs, model.objects, *notification_manager,
                                                          *view3D->get_canvas3d());

    for (size_t idx : obj_idxs)
    {
        if (idx < model.objects.size())
        {
            const TriangleMeshStats stats = ModelProcessing::get_object_mesh_stats(model.objects[idx]);
            if (!stats.manifold())
            {
                std::string msg = DSKY::format(_L("Model \"%1%\" has %2% open edges and may not slice correctly."),
                                               model.objects[idx]->name, stats.open_edges);
                notification_manager->push_notification(NotificationType::CustomNotification,
                                                        NotificationManager::NotificationLevel::WarningNotificationLevel,
                                                        msg);
            }
        }
    }

    q->canvas3D()->check_volumes_outside_state();
    s_multiple_beds.ensure_wipe_towers_on_beds(model, fff_prints);
    s_multiple_beds.update_shown_beds(model, q->build_volume());

    update((unsigned int) UpdateParams::FORCE_BACKGROUND_PROCESSING_UPDATE);

    return obj_idxs;
}

// #define AUTOPLACEMENT_ON_LOAD

std::vector<size_t> Plater::priv::load_model_objects(const ModelObjectPtrs &model_objects, bool allow_negative_z,
                                                     bool call_selection_changed /*= true*/)
{
    // Nothing is added to a calibration's plate
    if (q->calibration_refuses("load_objects"))
        return {};
    const Vec3d bed_size = Luminary::to_3d(this->bed.build_volume().bounding_volume2d().size(), 1.0) -
                           2.0 * Vec3d::Ones();

#ifndef AUTOPLACEMENT_ON_LOAD
    // bool need_arrange = false;
#endif /* AUTOPLACEMENT_ON_LOAD */
    bool scaled_down = false;
    std::vector<size_t> obj_idxs;
    unsigned int obj_count = model.objects.size();

#ifdef AUTOPLACEMENT_ON_LOAD
    ModelInstancePtrs new_instances;
#endif /* AUTOPLACEMENT_ON_LOAD */
    for (ModelObject *model_object : model_objects)
    {
        auto *object = model.add_object(*model_object);
        object->sort_volumes(get_config_bool("order_volumes"));
        std::string object_name = object->name.empty() ? fs::path(object->input_file).filename().string()
                                                       : object->name;
        obj_idxs.push_back(obj_count++);

        if (model_object->instances.empty())
        {
#ifdef AUTOPLACEMENT_ON_LOAD
            object->center_around_origin();
            new_instances.emplace_back(object->add_instance());
#else  /* AUTOPLACEMENT_ON_LOAD */
            // if object has no defined position(s) we need to rearrange everything after loading
            // need_arrange = true;
            // add a default instance and center object around origin
            object->center_around_origin(); // also aligns object to Z = 0
            ModelInstance *instance = object->add_instance();
            instance->set_offset(
                Luminary::to_3d(this->bed.build_volume().bed_center(), -object->origin_translation(2)));
#endif /* AUTOPLACEMENT_ON_LOAD */
        }

        for (size_t i = 0;
             i < object->instances.size() && !object->is_cut() // don't apply scaled_down functionality to cut objects
             ;
             ++i)
        {
            ModelInstance *instance = object->instances[i];
            const Vec3d size = object->instance_bounding_box(i).size();
            const Vec3d ratio = size.cwiseQuotient(bed_size);
            const double max_ratio = std::max(ratio(0), ratio(1));
            if (max_ratio > 10000)
            {
                // the size of the object is too big -> this could lead to overflow when moving to clipper coordinates,
                // so scale down the mesh
                object->scale_mesh_after_creation(1. / max_ratio);
                object->origin_translation = Vec3d::Zero();
                object->center_around_origin();
                scaled_down = true;
                break;
            }
            else if (max_ratio > 5)
            {
                instance->set_scaling_factor(instance->get_scaling_factor() / max_ratio);
                scaled_down = true;
            }

            if (!s_multiple_beds.get_loading_project_flag())
                instance->set_offset(instance->get_offset() +
                                     s_multiple_beds.get_bed_translation(s_multiple_beds.get_active_bed()));
        }

        object->ensure_on_bed(allow_negative_z);
    }

#ifdef AUTOPLACEMENT_ON_LOAD
    auto min_obj_distance = static_cast<coord_t>(6 / SCALING_FACTOR);
    const auto *bed_shape_opt = config->opt<ConfigOptionPoints>("bed_shape");
    assert(bed_shape_opt);
    auto &bedpoints = bed_shape_opt->values;
    Luminary::Polyline bed;
    bed.points.reserve(bedpoints.size());
    for (auto &v : bedpoints)
        bed.append(Point::new_scale(v(0), v(1)));

    std::pair<bool, GLCanvas3D::WipeTowerInfo> wti = view3D->get_canvas3d()->get_wipe_tower_info();

    arr::find_new_position(model, new_instances, min_obj_distance, bed, wti);

    // it remains to move the wipe tower:
    view3D->get_canvas3d()->arrange_wipe_tower(wti);

#endif /* AUTOPLACEMENT_ON_LOAD */

    if (scaled_down)
    {
        DSKY::show_info(
            q, _L("Your object appears to be too large, so it was automatically scaled down to fit your build plate."),
            _L("Object too large?"));
    }

    notification_manager->close_notification_of_type(NotificationType::UpdatedItemsInfo);
    for (const size_t idx : obj_idxs)
    {
        wxGetApp().obj_list()->add_object_to_list(idx, call_selection_changed);
    }

    if (call_selection_changed)
    {
        update();
        // Update InfoItems in ObjectList after update() to use of a correct value of the GLCanvas3D::is_sinking(),
        // which is updated after a view3D->reload_scene(false, flags & (unsigned int)UpdateParams::FORCE_FULL_SCREEN_REFRESH) call
        for (const size_t idx : obj_idxs)
            wxGetApp().obj_list()->update_info_items(idx);

        object_list_changed();
    }
    this->schedule_background_process();

    return obj_idxs;
}

fs::path Plater::priv::get_export_file_path(DSKY::FileType file_type)
{
    // Update printbility state of each of the ModelInstances.
    this->update_print_volume_state();

    const Selection &selection = get_selection();
    int obj_idx = selection.get_object_idx();

    fs::path output_file;
    if (file_type == FT_3MF)
        // for 3mf take the path from the project filename, if any; a recovery copy suggests the project it was
        // made from, never its own folder
        output_file = into_path(recovery_copy_open ? recovery_original : get_project_filename(".3mf"));

    if (output_file.empty())
    {
        // first try to get the file name from the current selection
        if ((0 <= obj_idx) && (obj_idx < (int) this->model.objects.size()))
            output_file = this->model.objects[obj_idx]->get_export_filename();

        if (output_file.empty())
            // Find the file name of the first printable object.
            output_file = this->model.propose_export_file_name_and_path();

        if (output_file.empty() && !model.objects.empty())
            // Find the file name of the first object.
            output_file = this->model.objects[0]->get_export_filename();

        if (output_file.empty())
            // Use _L("Untitled") name
            output_file = into_path(_L("Untitled"));

        // A recovery copy of a project never saved: its objects name the recovery folder, which is not where the
        // user keeps projects, so the name goes to the folder of the last export
        if (file_type == FT_3MF && recovery_copy_open)
        {
            const std::string last_dir = wxGetApp().app_config->get_last_output_dir("");
            output_file = last_dir.empty() ? output_file.filename() : fs::path(last_dir) / output_file.filename();
        }
    }
    return output_file;
}

wxString Plater::priv::get_export_file(DSKY::FileType file_type)
{
    wxString wildcard;
    switch (file_type)
    {
    case FT_STL:
    case FT_AMF:
    case FT_3MF:
    case FT_GCODE:
    case FT_OBJ:
    case FT_OBJECT:
        wildcard = file_wildcards(file_type);
        break;
    default:
        wildcard = file_wildcards(FT_MODEL);
        break;
    }

    fs::path output_file = get_export_file_path(file_type);

    wxString dlg_title;
    switch (file_type)
    {
    case FT_STL:
    {
        output_file.replace_extension("stl");
        dlg_title = _L("Export STL file:");
        break;
    }
    case FT_AMF:
    {
        output_file.replace_extension("zip.amf");
        dlg_title = _L("Export AMF file:");
        break;
    }
    case FT_3MF:
    {
        output_file.replace_extension("3mf");
        dlg_title = _L("Save file as:");
        break;
    }
    case FT_OBJ:
    {
        output_file.replace_extension("obj");
        dlg_title = _L("Export OBJ file:");
        break;
    }
    default:
        break;
    }

    std::string out_dir = (boost::filesystem::path(output_file).parent_path()).string();
    std::string temp_dir = wxStandardPaths::Get().GetTempDir().utf8_str().data();

    wxString out_path;
#ifdef PREFLIGHT_TEST_HOOKS
    // The test hooks' path stands in for the dialog's answer and goes on as a picked one does
    out_path = calibration_test_export_path();
    if (out_path.empty())
#endif
    {
        wxFileDialog dlg(q, dlg_title,
                         out_dir == temp_dir ? from_u8(wxGetApp().app_config->get("last_output_path"))
                                             : (is_shapes_dir(out_dir) ? from_u8(wxGetApp().app_config->get_last_dir())
                                                                       : from_path(output_file.parent_path())),
                         from_path(output_file.filename()), wildcard, wxFD_SAVE | wxFD_OVERWRITE_PROMPT);

        if (ShowFileDialogModal(dlg) != wxID_OK)
            return wxEmptyString;

        out_path = dlg.GetPath();
    }
    fs::path path(into_path(out_path));
    // A calibration file is never overwritten: the writer behind the dialog then writes nothing
    if (q->refuses_calibration_target(path))
        return wxEmptyString;
    wxGetApp().app_config->update_last_output_dir(path.parent_path().string());

    return out_path;
}

const Selection &Plater::priv::get_selection() const
{
    return view3D->get_canvas3d()->get_selection();
}

Selection &Plater::priv::get_selection()
{
    return view3D->get_canvas3d()->get_selection();
}

int Plater::priv::get_selected_object_idx() const
{
    const int idx = get_selection().get_object_idx();
    return (0 <= idx && idx < int(model.objects.size())) ? idx : -1;
}

int Plater::priv::get_selected_instance_idx() const
{
    const int obj_idx = get_selected_object_idx();
    if (obj_idx >= 0)
    {
        const int inst_idx = get_selection().get_instance_idx();
        return (0 <= inst_idx && inst_idx < int(model.objects[obj_idx]->instances.size())) ? inst_idx : -1;
    }
    else
        return -1;
}

int Plater::priv::get_selected_volume_idx() const
{
    auto &selection = get_selection();
    const int idx = selection.get_object_idx();
    if (idx < 0 || int(model.objects.size()) <= idx)
        return -1;
    const GLVolume *v = selection.get_first_volume();
    if (model.objects[idx]->volumes.size() > 1)
        return v->volume_idx();
    return -1;
}

void Plater::priv::selection_changed()
{
    // if the selection is not valid to allow for layer editing, we need to turn off the tool if it is running
    if (!layers_height_allowed() && view3D->is_layers_editing_enabled())
    {
        SimpleEvent evt(EVT_GLTOOLBAR_LAYERSEDITING);
        on_action_layersediting(evt);
    }

    // forces a frame render to update the view (to avoid a missed update if, for example, the context menu appears)
    view3D->render();

    // Sync notes dialog with selected object
    int selected_obj_idx = get_selected_object_idx();
    notes_dialog.on_selection_changed(selected_obj_idx);
}

void Plater::priv::object_list_changed()
{
    if (!wxGetApp().plater())
        return;
    const bool export_in_progress = this->background_process.is_export_scheduled(); // || ! send_gcode_file.empty());
                                                                                    //
    for (int bed_index{}; bed_index < s_multiple_beds.get_number_of_beds(); ++bed_index)
    {
        if (wxGetApp().plater()->get_fff_prints()[bed_index]->empty())
        {
            s_print_statuses[bed_index] = PrintStatus::empty;
        }
        else if (wxGetApp().plater()->get_fff_prints()[bed_index]->finished() &&
                 is_sliceable(s_print_statuses[bed_index]) &&
                 s_print_statuses[bed_index] != PrintStatus::toolpath_outside)
        {
            s_print_statuses[bed_index] = PrintStatus::finished;
        }
        for (const ModelObject *object : wxGetApp().model().objects)
        {
            for (const ModelInstance *instance : object->instances)
            {
                const auto it{s_multiple_beds.get_inst_map().find(instance->id())};
                if (it != s_multiple_beds.get_inst_map().end() && it->second == bed_index && instance->printable &&
                    instance->print_volume_state == ModelInstancePVS_Partly_Outside)
                {
                    s_print_statuses[bed_index] = PrintStatus::outside;
                    break;
                }
            }
        }
    }

    sidebar->enable_buttons(s_multiple_beds.is_bed_occupied(s_multiple_beds.get_active_bed()) && !export_in_progress &&
                            is_sliceable(s_print_statuses[s_multiple_beds.get_active_bed()]));

    if (wxGetApp().mainframe && wxGetApp().mainframe->m_modern_tabbar)
    {
        bool has_objects = s_multiple_beds.is_bed_occupied(s_multiple_beds.get_active_bed());
        // The button follows the active bed's status as the sidebar's buttons do: greyed while the print cannot slice
        const bool sliceable = is_sliceable(s_print_statuses[s_multiple_beds.get_active_bed()]);
        wxGetApp().mainframe->m_modern_tabbar->EnableSliceButton(has_objects && !export_in_progress && sliceable);
    }

    // Update notes dialog when objects change
    notes_dialog.on_objects_changed();
}

void Plater::priv::select_all()
{
    view3D->select_all();
    this->sidebar->obj_list()->update_selections();
}

void Plater::priv::deselect_all()
{
    view3D->deselect_all();
}

void Plater::priv::remove(size_t obj_idx)
{
    // A calibration's objects are its own
    if (q->calibration_refuses("remove"))
        return;
    if (view3D->is_layers_editing_enabled())
        view3D->enable_layers_editing(false);

    m_worker.cancel_all();
    model.delete_object(obj_idx);
    update();
    // Delete object from Sidebar list. Do it after update, so that the GLScene selection is updated with the modified model.
    sidebar->obj_list()->delete_object_from_list(obj_idx);
    object_list_changed();
}

bool Plater::priv::delete_object_from_model(size_t obj_idx)
{
    // A calibration's objects are its own
    if (q->calibration_refuses("delete_object"))
        return false;
    Plater::CrashActionNote crash_note(crash::Action::Delete);
    // check if object isn't cut
    // show warning message that "cut consistancy" will not be supported any more
    ModelObject *obj = model.objects[obj_idx];
    if (obj->is_cut())
    {
        InfoDialog dialog(q, _L("Delete object which is a part of cut object"),
                          _L("You try to delete an object which is a part of a cut object.") + "\n" +
                              _L("This action will break a cut information.\n"
                                 "After that preFlight can't guarantee model consistency"),
                          false, wxYES | wxCANCEL | wxCANCEL_DEFAULT | wxICON_WARNING);
        dialog.SetButtonLabel(wxID_YES, _L("Delete object"));
        if (dialog.ShowModal() == wxID_CANCEL)
            return false;
    }

    wxString snapshot_label = _L("Delete Object");
    if (!obj->name.empty())
        snapshot_label += ": " + wxString::FromUTF8(obj->name.c_str());
    Plater::TakeSnapshot snapshot(q, snapshot_label);
    m_worker.cancel_all();

    if (obj->is_cut())
        sidebar->obj_list()->invalidate_cut_info_for_object(obj_idx);

    model.delete_object(obj_idx);

    update();
    object_list_changed();

    return true;
}

void Plater::priv::delete_all_objects_from_model()
{
    // While a fault is being recovered the print's objects may still be in use: nothing is freed
    if (crash::tainted())
        return;
    // A calibration's objects are its own: emptied, the plate would leave a test with nothing under it
    if (q->calibration_refuses("delete_all"))
        return;
    Plater::CrashActionNote crash_note(crash::Action::Delete);
    Plater::TakeSnapshot snapshot(q, _L("Delete All Objects"));

    if (view3D->is_layers_editing_enabled())
        view3D->enable_layers_editing(false);

    reset_gcode_toolpaths();
    // A running slice owns its G-code result until it ends (its Preview preparation reads the moves)
    background_process.stop();
    std::for_each(gcode_results.begin(), gcode_results.end(), [](auto &g) { g.reset(); });

    view3D->get_canvas3d()->reset_all_gizmos();

    m_worker.cancel_all();

    // Stop and reset the Print content.
    background_process.reset();
    model.clear_objects();
    update();
    // Delete object from Sidebar list. Do it after update, so that the GLScene selection is updated with the modified model.
    sidebar->obj_list()->delete_all_objects_from_list();
    object_list_changed();

    // The hiding of the slicing results, if shown, is not taken care by the background process, so we do it here
    sidebar->show_sliced_info_sizer(false);

    for (CustomGCode::Info &info : model.get_custom_gcode_per_print_z_vector())
        info.gcodes.clear();
}

void Plater::priv::reset()
{
    // While a fault is being recovered the print's objects may still be in use: nothing is freed
    if (crash::tainted())
        return;
    // The project ends another way than by the open that waits, which is dropped; an open takes its own waiting open
    // before it resets, so its reset drops nothing
    drop_calibration_open("project_ended");
    Plater::TakeSnapshot snapshot(q, _L("Reset Project"), UndoRedo::SnapshotType::ProjectSeparator);

    clear_warnings();

    set_project_filename(wxEmptyString);
    // The project that follows is not a recovery copy
    recovery_copy_open = false;
    recovery_original.clear();

    if (wxGetApp().mainframe && wxGetApp().mainframe->m_modern_tabbar)
    {
        wxGetApp().mainframe->m_modern_tabbar->EnableTab(DSKY::ModernTabBar::TAB_PREVIEW, false);
        wxGetApp().mainframe->m_modern_tabbar->SelectTab(DSKY::ModernTabBar::TAB_PREPARE);
        wxGetApp().mainframe->m_modern_tabbar->UpdateSliceButtonState(false);
    }

    if (view3D->is_layers_editing_enabled())
        view3D->enable_layers_editing(false);

    reset_gcode_toolpaths();
    // The next project opens on the full object.
    if (preview != nullptr)
        preview->release_layers();
    // A running slice owns its G-code result until it ends (its Preview preparation reads the moves)
    this->background_process.stop();
    std::for_each(gcode_results.begin(), gcode_results.end(), [](auto &g) { g.reset(); });

    m_worker.cancel_all();

    // Stop and reset the Print content.
    this->background_process.reset();
    model.clear_objects();
    // A calibration test ends with its plate
    const bool calibration_ended = end_calibration();
    update();
    // Delete object from Sidebar list. Do it after update, so that the GLScene selection is updated with the modified model.
    sidebar->obj_list()->delete_all_objects_from_list();
    object_list_changed();

    // The hiding of the slicing results, if shown, is not taken care by the background process, so we do it here
    this->sidebar->show_sliced_info_sizer(false);

    for (CustomGCode::Info &info : model.get_custom_gcode_per_print_z_vector())
        info.gcodes.clear();

    // The scene shows the presets' print again, and the fields the test took over are released
    if (calibration_ended)
    {
        q->on_config_change(wxGetApp().preset_bundle->full_config());
        refresh_calibration_fields();
    }
}

void Plater::priv::mirror(Axis axis)
{
    // A calibration's objects stand as built
    if (q->calibration_refuses("plater_mirror"))
        return;
    view3D->mirror_selection(axis);
}

void Plater::priv::split_object()
{
    // A calibration's objects stand as built
    if (q->calibration_refuses("split"))
        return;
    int obj_idx = get_selected_object_idx();
    if (obj_idx == -1)
        return;

    // we clone model object because split_object() adds the split volumes
    // into the same model object, thus causing duplicates when we call load_model_objects()
    Model new_model = model;
    ModelObject *current_model_object = new_model.objects[obj_idx];

    wxBusyCursor wait;
    ModelObjectPtrs new_objects;
    ModelProcessing::split(current_model_object, &new_objects);
    if (new_objects.size() == 1)
        DSKY::warning_catcher(q, _L("The selected object couldn't be split because it contains only one solid part."));
    else
    {
        // If we splited object which is contain some parts/modifiers then all non-solid parts (modifiers) were deleted
        if (current_model_object->volumes.size() > 1 && current_model_object->volumes.size() != new_objects.size())
            notification_manager->push_notification(NotificationType::CustomNotification,
                                                    NotificationManager::NotificationLevel::PrintInfoNotificationLevel,
                                                    _u8L("All non-solid parts (modifiers) were deleted"));

        Plater::TakeSnapshot snapshot(q, _L("Split to Objects"));

        remove(obj_idx);

        // load all model objects at once, otherwise the plate would be rearranged after each one
        // causing original positions not to be kept
        // Note that load_model_objects shifts the object to the active bed. To prevent it,
        // raise a flag as if a project was being loaded.
        s_multiple_beds.set_loading_project_flag(true);
        std::vector<size_t> idxs = load_model_objects(new_objects);
        s_multiple_beds.set_loading_project_flag(false);

        // clear previosli selection
        get_selection().clear();
        // select newly added objects
        for (size_t idx : idxs)
        {
            get_selection().add_object((unsigned int) idx, false);
            // update printable state for new volumes on canvas3D
            q->canvas3D()->update_instance_printable_state_for_object(idx);
        }
    }
}

void Plater::priv::split_volume()
{
    // A calibration's objects stand as built
    if (q->calibration_refuses("split_volume"))
        return;
    wxGetApp().obj_list()->split();
}

void Plater::priv::scale_selection_to_fit_print_volume()
{
    // A calibration's objects stand as built
    if (q->calibration_refuses("scale_to_fit"))
        return;
    this->view3D->get_canvas3d()->get_selection().scale_to_fit_print_volume(this->bed.build_volume());
}

void Plater::priv::schedule_background_process()
{
    delayed_error_message.clear();
    // Trigger the timer event after 0.1s
    this->background_process_timer.Start(100, wxTIMER_ONE_SHOT);
    // Notify the Canvas3D that something has changed, so it may invalidate some of the layer editing stuff.
    this->view3D->get_canvas3d()->set_config(this->config);
}

void Plater::priv::update_print_volume_state()
{
    this->q->model().update_print_volume_state(this->bed.build_volume());
}

// The zero-based extruder indices a validation warning token carries after its colon, comma-separated; an entry that
// is not a number is skipped
static std::vector<size_t> warning_extruder_indices(const std::string &text)
{
    std::vector<size_t> out;
    std::vector<std::string> parts;
    const std::string index_list = text.substr(text.find(':') + 1);
    boost::split(parts, index_list, boost::is_any_of(","));
    for (const std::string &index_text : parts)
    {
        size_t i = 0;
        const char *end = index_text.data() + index_text.size();
        const auto parsed = std::from_chars(index_text.data(), end, i);
        if (index_text.empty() || parsed.ec != std::errc() || parsed.ptr != end)
            continue;
        out.push_back(i);
    }
    return out;
}

void Plater::priv::close_typed_validation_warnings() const
{
    notification_manager->close_notification_of_type(NotificationType::BedTemperaturesDiffer);
    notification_manager->close_notification_of_type(NotificationType::ShrinkageCompensationsDiffer);
    notification_manager->close_notification_of_type(NotificationType::WipeTowerNozzleDiameterDiffer);
    notification_manager->close_notification_of_type(NotificationType::SupportNozzleDiameterDiffer);
    notification_manager->close_notification_of_type(NotificationType::PressureAdvanceMismatch);
    notification_manager->close_notification_of_type(NotificationType::AbrasiveFilamentPlainNozzle);
    notification_manager->close_notification_of_type(NotificationType::NozzleTemperatureAboveMax);
    notification_manager->close_notification_of_type(NotificationType::TunedNozzleMismatch);
    notification_manager->close_notification_of_type(NotificationType::SeamGapWide);
#ifdef PREFLIGHT_TEST_HOOKS
    temperature_note_texts.clear();
#endif
}

void Plater::priv::process_validation_warning(const std::vector<std::string> &warnings) const
{
    if (warnings.empty())
        notification_manager->close_notification_of_type(NotificationType::ValidateWarning);

    // Always close the typed validation warnings before next processing; the warnings below push them again.
    close_typed_validation_warnings();

    // The seam gap token carries one case for each gap that is too wide; each case gets a notification of its own,
    // whose link opens that gap's field
    std::vector<std::string> shown;
    for (const std::string &warning : warnings)
    {
        if (!boost::starts_with(warning, Luminary::kSeamGapWideToken))
        {
            shown.push_back(warning);
            continue;
        }
        std::vector<std::string> cases;
        const std::string payload = warning.substr(Luminary::kSeamGapWideToken.size());
        boost::split(cases, payload, boost::is_any_of(";"));
        for (const std::string &one : cases)
            shown.push_back(Luminary::kSeamGapWideToken + one);
    }

    for (std::string text : shown)
    {
        std::string hypertext = "";
        std::string text_after = "";
        bool multiline = false;
        NotificationType notification_type = NotificationType::ValidateWarning;
        std::function<bool(wxEvtHandler *)> action_fn = [](wxEvtHandler *)
        {
            return false;
        };

        if (text == "_SUPPORTS_OFF")
        {
            text = _u8L("An object has custom support enforcers which will not be used "
                        "because supports are disabled.") +
                   "\n";
            hypertext = _u8L("Enable supports for enforcers only.");
            action_fn = [](wxEvtHandler *)
            {
                Tab *print_tab = wxGetApp().get_tab(Preset::TYPE_PRINT);
                assert(print_tab);
                DynamicPrintConfig &config = wxGetApp().preset_bundle->prints.get_edited_preset().config;
                config.set_key_value("support_material", new ConfigOptionBool(true));
                config.set_key_value("support_material_auto", new ConfigOptionBool(false));
                print_tab->on_value_change("support_material", config.opt_bool("support_material"));
                print_tab->on_value_change("support_material_auto", config.opt_bool("support_material_auto"));
                return true;
            };
        }
        else if (text == "_BED_TEMPS_DIFFER" || text == "_BED_TEMPS_CHANGED")
        {
            // TRN: %1% is a number of degrees Celsius: the most that the build plate temperatures of the filaments may
            // differ by before this warning is shown.
            text = format(_u8L("Build plate temperatures of the filaments in this print differ by more than %1% °C.\n"
                               "For multi-material prints, set Build plate temperature extruder and Wipe tower "
                               "extruder."),
                          Luminary::BED_TEMPERATURE_SPREAD_LIMIT_C);
            hypertext = _u8L("Click here to set");
            multiline = true;
            notification_type = NotificationType::BedTemperaturesDiffer;
            action_fn = [](wxEvtHandler *)
            {
                DSKY::wxGetApp()
                    .get_tab(Preset::Type::TYPE_PRINT)
                    ->activate_option("bed_temperature_extruder", boost::nowide::widen("Multiple Extruders"),
                                      {"wipe_tower_extruder"});
                return true;
            };
        }
        else if (text == "_FILAMENT_SHRINKAGE_DIFFER")
        {
            text = _u8L("Filament shrinkage will not be used because filament shrinkage "
                        "for the used filaments differs significantly.");
            notification_type = NotificationType::ShrinkageCompensationsDiffer;
        }
        else if (text == "_PRESSURE_ADVANCE_MISMATCH")
        {
            text = _u8L("PA is not enabled for all selected filaments.\n"
                        "Filaments without PA enabled will continue to use the value "
                        "set by the previous filament after tool/color change.");
            notification_type = NotificationType::PressureAdvanceMismatch;
        }
        else if (text == "_WIPE_TOWER_NOZZLE_DIAMETER_DIFFER")
        {
            text = _u8L("Using the wipe tower for extruders with different nozzle diameters "
                        "is experimental, so proceed with caution.");
            notification_type = NotificationType::WipeTowerNozzleDiameterDiffer;
        }
        else if (text == "_SUPPORT_NOZZLE_DIAMETER_DIFFER")
        {
            text = _u8L(
                "Supports will print with whichever extruder is active, but the extruders have different nozzle "
                "sizes. Choose an extruder for supports and support interfaces.");
            hypertext = _u8L("Click here to set");
            multiline = true;
            notification_type = NotificationType::SupportNozzleDiameterDiffer;
            action_fn = [](wxEvtHandler *)
            {
                DSKY::wxGetApp().jump_to_option("support_material_extruder", Preset::Type::TYPE_PRINT,
                                                boost::nowide::widen("Multiple Extruders"));
                return false;
            };
        }
        else if (text == "_OVERLAP_OUT_OF_BOUNDS")
        {
            text = _u8L("One or more overlap settings in mm are outside the range the current extrusion widths allow. "
                        "This can happen when the extrusion widths change after an overlap is set in mm.");
            hypertext = _u8L("Click here to set");
            multiline = true;
            notification_type = NotificationType::SlicingWarning;
            action_fn = [](wxEvtHandler *)
            {
                DSKY::wxGetApp()
                    .get_tab(Preset::Type::TYPE_PRINT)
                    ->activate_option("infill_overlap", boost::nowide::widen("Nozzle"));
                return true;
            };
        }
        else if (boost::starts_with(text, "_ABRASIVE_FILAMENT_PLAIN_NOZZLE:"))
        {
            // The names come from the validated print: the bundle may already be one change ahead of it
            const Print *print = background_process.fff_print();
            const DynamicPrintConfig *validated = print != nullptr ? &print->full_print_config() : nullptr;
            const auto string_at = [validated](const char *key, size_t i)
            {
                const auto *opt = validated != nullptr ? validated->option<ConfigOptionStrings>(key) : nullptr;
                return opt != nullptr && !opt->values.empty() ? opt->get_at(i) : std::string();
            };

            std::string lines;
            // The first extruder the notice names, the one its link opens the nozzle editor for
            size_t first_extruder = 0;
            for (const size_t i : warning_extruder_indices(text))
            {
                // The nozzle by its description, from the extruder's installed values in the validated config
                const std::string nozzle = validated != nullptr
                                               ? into_u8(nozzle_description(printer_nozzle_identity(*validated, i)))
                                               : std::string();
                if (lines.empty())
                    first_extruder = i;
                else
                    lines += "\n";
                lines += format(_u8L("Extruder %1%: %2% is abrasive, but its %3% nozzle isn't marked hardened."), i + 1,
                                string_at("filament_settings_id", i), nozzle);
            }
            if (lines.empty())
                continue;
            text = lines;
            multiline = true;
            notification_type = NotificationType::AbrasiveFilamentPlainNozzle;

            // A system or default printer cannot keep a nozzle list, so the link only says what to do
            const Preset &printer = wxGetApp().preset_bundle->printers.get_selected_preset();
            if (!printer.is_system && !printer.is_default)
            {
                hypertext = _u8L("Edit nozzles");
                action_fn = [first_extruder](wxEvtHandler *)
                {
                    // The editor is modal, so it opens after the notification has finished drawing
                    wxGetApp().CallAfter(
                        [first_extruder]()
                        {
                            if (auto *printer_tab = dynamic_cast<TabPrinter *>(
                                    wxGetApp().get_tab(Preset::TYPE_PRINTER)))
                                printer_tab->edit_nozzles(first_extruder);
                        });
                    return false;
                };
            }
            else
                hypertext = _u8L("Set up a printer profile to edit its nozzles.");
        }
        else if (boost::starts_with(text, "_NOZZLE_TEMPERATURE_ABOVE_MAX:"))
        {
            // The names and temperatures come from the validated print, as the abrasive notice's names do
            const Print *print = background_process.fff_print();
            const DynamicPrintConfig *validated = print != nullptr ? &print->full_print_config() : nullptr;
            if (validated == nullptr)
                continue;
            const auto int_at = [validated](const char *key, size_t i)
            {
                const auto *opt = validated->option<ConfigOptionInts>(key);
                return opt != nullptr && !opt->values.empty() ? opt->get_at(i) : 0;
            };
            const auto *filament_ids = validated->option<ConfigOptionStrings>("filament_settings_id");

            std::string lines;
            // The first extruder the notice names, the one whose page its link opens
            size_t first_extruder = 0;
            for (const size_t i : warning_extruder_indices(text))
            {
                if (lines.empty())
                    first_extruder = i;
                else
                    lines += "\n";
                const std::string filament = filament_ids != nullptr && !filament_ids->values.empty()
                                                 ? filament_ids->get_at(i)
                                                 : std::string();
                // The higher of the filament's two temperatures, the one above the maximum when either is
                const int hottest = std::max(int_at("first_layer_temperature", i), int_at("temperature", i));
                lines += format(_u8L("The nozzle temperature of %1% (%2% °C) is above the maximum of %3% °C set for "
                                     "extruder %4%."),
                                filament, hottest, int_at("nozzle_temperature_max", i), i + 1);
            }
            if (lines.empty())
                continue;
            text = lines;
            multiline = true;
            notification_type = NotificationType::NozzleTemperatureAboveMax;
            // TRN: The link after the sentence of a notification. A click opens the setting that the sentence names.
            hypertext = _u8L("Click here to set");
            action_fn = [first_extruder](wxEvtHandler *)
            {
                // The extruder's own page of the Printer tab, at the field of that extruder
                wxGetApp().jump_to_option("nozzle_temperature_max#" + std::to_string(first_extruder),
                                          Preset::TYPE_PRINTER,
                                          boost::nowide::widen("Extruder " + std::to_string(first_extruder + 1)));
                return false;
            };
        }
        else if (boost::starts_with(text, "_TUNED_NOZZLE_MISMATCH:"))
        {
            // The nozzles come from the validated print, as the abrasive notice's names do
            const Print *print = background_process.fff_print();
            const DynamicPrintConfig *validated = print != nullptr ? &print->full_print_config() : nullptr;
            if (validated == nullptr)
                continue;
            const std::vector<size_t> indices = warning_extruder_indices(text);
            std::vector<unsigned int> used;
            used.reserve(indices.size());
            for (const size_t i : indices)
                used.push_back(static_cast<unsigned int>(i));
            // The pin's records as a list, then each extruder's installed nozzle, as the Tuned for nozzle lines warn
            const wxString lines = tuned_nozzle_warning_text(*validated, used);
            if (lines.empty())
                continue;
            // The first extruder the text names, the one its link opens the nozzle editor for: the text re-checks the
            // token's extruders on the config the token came from, so every one of them is named, in this order
            const size_t first_extruder = indices.front();
            text = into_u8(lines);
            multiline = true;
            notification_type = NotificationType::TunedNozzleMismatch;

            // A system or default printer cannot keep a nozzle list, so the link only says what to do
            const Preset &printer = wxGetApp().preset_bundle->printers.get_selected_preset();
            if (!printer.is_system && !printer.is_default)
            {
                hypertext = _u8L("Edit nozzles");
                action_fn = [first_extruder](wxEvtHandler *)
                {
                    // The editor is modal, so it opens after the notification has finished drawing
                    wxGetApp().CallAfter(
                        [first_extruder]()
                        {
                            if (auto *printer_tab = dynamic_cast<TabPrinter *>(
                                    wxGetApp().get_tab(Preset::TYPE_PRINTER)))
                                printer_tab->edit_nozzles(first_extruder);
                        });
                    return false;
                };
            }
            else
                hypertext = _u8L("Set up a printer profile to edit its nozzles.");
        }
        else if (boost::starts_with(text, Luminary::kSeamGapWideToken))
        {
            const std::vector<Luminary::SeamGapWide> wide = Luminary::read_seam_gap_wide(text);
            if (wide.empty())
                continue;
            const Luminary::SeamGapWide first = wide.front();
            text = Luminary::seam_gap_wide_text(first);
            multiline = true;
            notification_type = NotificationType::SeamGapWide;
            hypertext = _u8L("Click here to set");
            // The link opens the field this gap's value comes from
            action_fn = [first](wxEvtHandler *)
            {
                if (first.source == Luminary::SeamGapSource::object)
                {
                    // An object's own value is shown in its settings, which selecting the object opens
                    ObjectList *object_list = wxGetApp().obj_list();
                    if (object_list != nullptr && first.object >= 0 &&
                        size_t(first.object) < wxGetApp().model().objects.size())
                    {
                        object_list->UnselectAll();
                        object_list->Select(object_list->GetModel()->GetItemById(first.object));
                        object_list->selection_changed();
                    }
                    return false;
                }
                if (first.source == Luminary::SeamGapSource::filament)
                {
                    // The filament's override is on the page of the extruder that prints the perimeters
                    auto *filaments = dynamic_cast<TabFilament *>(wxGetApp().get_tab(Preset::TYPE_FILAMENT));
                    if (filaments == nullptr || (filaments->get_active_extruder() != int(first.extruder) &&
                                                 !filaments->set_active_extruder(int(first.extruder))))
                        return false;
                    wxGetApp().jump_to_option(first.external ? "filament_external_seam_gap_distance"
                                                             : "filament_seam_gap_distance",
                                              Preset::TYPE_FILAMENT, boost::nowide::widen("Filament Overrides"));
                    return false;
                }
                wxGetApp().jump_to_option(first.external ? "external_seam_gap_distance" : "seam_gap_distance",
                                          Preset::TYPE_PRINT, boost::nowide::widen("Layers and perimeters"));
                return false;
            };
        }

        const std::string pushed = _u8L("WARNING:") + "\n" + text;
#ifdef PREFLIGHT_TEST_HOOKS
        if (notification_type == NotificationType::NozzleTemperatureAboveMax)
            temperature_note_texts.push_back(pushed + "\n" + hypertext);
#endif
        notification_manager->push_notification(notification_type,
                                                NotificationManager::NotificationLevel::WarningNotificationLevel,
                                                pushed, hypertext, action_fn, text_after, 0, multiline);
    }
}

std::vector<Print::ApplyStatus> apply_to_inactive_beds(Model &model, std::vector<std::unique_ptr<Print>> &prints,
                                                       const DynamicPrintConfig &config)
{
    std::vector<Print::ApplyStatus> result(MAX_NUMBER_OF_BEDS);
    for (std::size_t bed_index{0}; bed_index < prints.size(); ++bed_index)
    {
        const std::unique_ptr<Print> &print{prints[bed_index]};
        if (!print || int(bed_index) == s_multiple_beds.get_active_bed())
        {
            continue;
        }
        using MultipleBedsUtils::with_single_bed_model_fff;
        with_single_bed_model_fff(model, bed_index, [&]() { result[bed_index] = print->apply(model, config); });
    }
    return result;
}

void Plater::priv::regenerate_thumbnails(SimpleEvent &)
{
    const int num{s_multiple_beds.get_number_of_beds()};
    if (num <= 1 || num > int(MAX_NUMBER_OF_BEDS))
    {
        return;
    }

    ThumbnailData data;
    ThumbnailsParams params;
    params.parts_only = true;
    params.printable_only = true;
    params.show_bed = true;
    params.transparent_background = true;
    int w = 100, h = 100;

    int curr_bound_texture = 0;
    glsafe(glGetIntegerv(GL_TEXTURE_BINDING_2D, &curr_bound_texture));
    int curr_unpack_alignment = 0;
    glsafe(glGetIntegerv(GL_UNPACK_ALIGNMENT, &curr_unpack_alignment));
    glsafe(glPixelStorei(GL_UNPACK_ALIGNMENT, 1));
    glsafe(glDeleteTextures(s_bed_selector_thumbnail_texture_ids.size(), s_bed_selector_thumbnail_texture_ids.data()));
    s_bed_selector_thumbnail_changed.fill(false);

    s_bed_selector_thumbnail_texture_ids.resize(num);
    glsafe(glGenTextures(num, s_bed_selector_thumbnail_texture_ids.data()));
    for (int i = 0; i < num; ++i)
    {
        s_multiple_beds.set_thumbnail_bed_idx(i);
        generate_thumbnail(data, w, h, params, DSKY::Camera::EType::Ortho);
        s_multiple_beds.set_thumbnail_bed_idx(-1);
        glsafe(glBindTexture(GL_TEXTURE_2D, s_bed_selector_thumbnail_texture_ids[i]));
        glsafe(glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST));
        glsafe(glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST));
        glsafe(glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0));
        glsafe(glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB32F, static_cast<GLsizei>(w), static_cast<GLsizei>(h), 0, GL_RGBA,
                            GL_UNSIGNED_BYTE, data.pixels.data()));
        s_bed_selector_thumbnail_changed[i] = true;
    }
    glsafe(glBindTexture(GL_TEXTURE_2D, curr_bound_texture));
    glsafe(glPixelStorei(GL_UNPACK_ALIGNMENT, curr_unpack_alignment));
}

DynamicPrintConfig Plater::priv::background_full_config() const
{
    // Get the config ready. The binary gcode flag depends on Preferences, which the backend has no access to.
    DynamicPrintConfig full_config = wxGetApp().preset_bundle->full_config();
    if (full_config.has("binary_gcode"))
        full_config.set("binary_gcode", bool(full_config.opt_bool("binary_gcode") &&
                                             wxGetApp().app_config->get_bool("use_binary_gcode_when_supported")));

    // Set printer_model in full_config a model without repo prefix (including inherited profiles)
    const Preset &selected_printer = wxGetApp().preset_bundle->printers.get_selected_preset();
    std::string printer_model = selected_printer.config.opt_string("printer_model");
    const PresetWithVendorProfile &printer_with_vendor =
        wxGetApp().preset_bundle->printers.get_preset_with_vendor_profile(selected_printer);
    printer_model = selected_printer.trim_vendor_repo_prefix(printer_model, printer_with_vendor.vendor);
    full_config.set("printer_model", printer_model);

    if (selected_printer.vendor)
    {
        // Passing extra info about preset vendor and version, so these can be inserted as metadata to GCode
        full_config.set("profile_vendor", selected_printer.vendor->name, true);
        full_config.set("profile_version", selected_printer.vendor->config_version.to_string(), true);
    }
    return full_config;
}

// Update background processing thread from the current config and Model.
// Returns a bitmask of UpdateBackgroundProcessReturnState.
unsigned int Plater::priv::update_background_process(bool force_validation, bool postpone_error_messages)
{
    // While a fault is being recovered no print is applied or validated: either could wait on a parked thread
    if (crash::tainted())
        return 0;
    //    assert(! s_beds_just_switched || background_process.idle());

    // With a calibration open nothing is applied while the plate cannot be rebuilt, so no print is validated against
    // a test that was not resolved: the update comes again 100 ms later
    if (model.calibration() != nullptr)
    {
        if (const char *clause = calibration_hold_clause())
        {
            note_calibration_held_update(clause);
            background_process_timer.Start(100, wxTIMER_ONE_SHOT);
            return UPDATE_BACKGROUND_PROCESS_HELD;
        }
        calibration_held_stretch = false;
    }

    int active_bed = s_multiple_beds.get_active_bed();
    background_process.set_temp_output_path(active_bed);
    background_process.set_fff_print(&q->active_fff_print());
    background_process.set_gcode_result(&gcode_results[active_bed]);
    background_process.select_technology(this->printer_technology);

    if (s_beds_just_switched)
    {
        PrintBase::SlicingStatus status(q->active_fff_print(), -1);
        SlicingStatusEvent evt(EVT_SLICING_UPDATE, 0, status);
        on_slicing_update(evt);
        s_beds_just_switched = false;
        // we hide slicing notification here to prevent empty notification and it will init itself again via the incoming progress (if there is any)
        notification_manager->set_slicing_progress_hidden();
        notification_manager->close_notification_of_type(NotificationType::ExportOngoing);
        q->sidebar().show_sliced_info_sizer(background_process.finished());
    }

    // bitmap of enum UpdateBackgroundProcessReturnState
    unsigned int return_state = 0;
    if (s_multiple_beds.is_autoslicing())
    {
        return_state = return_state | UPDATE_BACKGROUND_PROCESS_FORCE_RESTART;
    }

    DynamicPrintConfig full_config = background_full_config();

    // The calibration test is resolved against the presets as they are and its plate built, before the print volume
    // state is read and the print is applied
    if (model.calibration() != nullptr)
        update_calibration_plate(full_config);

    // If the update_background_process() was not called by the timer, kill the timer,
    // so the update_restart_background_process() will not be called again in vain.
    background_process_timer.Stop();
    // Update the "out of print bed" state of ModelInstances.
    update_print_volume_state();

    Print::ApplyStatus invalidated{Print::ApplyStatus::APPLY_STATUS_INVALIDATED};
    bool was_running = background_process.running();
    using MultipleBedsUtils::with_single_bed_model_fff;

    std::vector<Print::ApplyStatus> apply_statuses{apply_to_inactive_beds(q->model(), q->p->fff_prints, full_config)};

    std::vector<std::string> warnings;
    // Apply new config to the possibly running background task and give the user feedback on warnings.
    with_single_bed_model_fff(q->model(), s_multiple_beds.get_active_bed(),
                              [&]()
                              {
                                  invalidated = background_process.apply(q->model(), full_config, &warnings,
                                                                         !background_processing_enabled());
                                  apply_statuses[s_multiple_beds.get_active_bed()] = invalidated;
                              });
    // The crash report notes the active bed's apply only, and only when it changed the print
    if (invalidated != Print::APPLY_STATUS_UNCHANGED)
        crash::note_action(crash::Action::PrintApply, active_bed);

    for (int bed_index{}; bed_index < s_multiple_beds.get_number_of_beds(); ++bed_index)
    {
        if (apply_statuses[bed_index] != Print::ApplyStatus::APPLY_STATUS_UNCHANGED)
        {
            s_print_statuses[bed_index] = PrintStatus::idle;
        }
    }

    // What the first bed's print refuses with: the calibration's notice gives it where the check gives no cause
    std::string first_bed_error;
    for (std::size_t bed_index{0}; bed_index < q->p->fff_prints.size(); ++bed_index)
    {
        const std::unique_ptr<Print> &print{q->p->fff_prints[bed_index]};
        with_single_bed_model_fff(model, bed_index,
                                  [&]()
                                  {
                                      std::vector<std::string> warnings;
                                      std::string err{print->validate(&warnings)};
                                      if (!err.empty())
                                      {
                                          s_print_statuses[bed_index] = PrintStatus::invalid;
                                      }
                                      if (bed_index == 0)
                                          first_bed_error = err;
                                  });
    }

    const bool any_status_changed{std::any_of(apply_statuses.begin(), apply_statuses.end(),
                                              [](Print::ApplyStatus status)
                                              { return status != Print::ApplyStatus::APPLY_STATUS_UNCHANGED; })};

    if (any_status_changed)
    {
        this->show_autoslicing_action_buttons();
    }

    // If current bed was invalidated, update thumbnails for all beds:
    if (any_status_changed)
    {
        wxQueueEvent(this->q, new SimpleEvent(EVT_REGENERATE_BED_THUMBNAILS));
    }

    // Just redraw the 3D canvas without reloading the scene to consume the update of the layer height profile.
    if (view3D->is_layers_editing_enabled())
        view3D->get_wxglcanvas()->Refresh();

    if (invalidated == Print::APPLY_STATUS_INVALIDATED)
    {
        // Some previously calculated data on the Print was invalidated.
        // Hide the slicing results, as the current slicing status is no more valid.
        sidebar->show_sliced_info_sizer(false);
        // Reset preview canvases. If the print has been invalidated, the preview canvases will be cleared.
        // Otherwise they will be just refreshed.
        if (preview != nullptr)
        {
            // An edit made with the Preview and its sidebar up re-slices in place and keeps the layers on
            // view; any other edit shows the full object once it is sliced.
            if (background_processing_enabled() && !model.objects.empty())
                preview->hold_layers();
            else
                preview->release_layers();
            // If the preview is not visible, the following line just invalidates the preview,
            // but the G-code paths are calculated first once the preview is made visible.
            reset_gcode_toolpaths();
            preview->reload_print();
        }

        // Return to the 3D view when slicing becomes invalid, unless a re-slice follows in place:
        // then the Preview stays current and its tab stays enabled.
        const bool stay_in_preview = background_processing_enabled();
        if (current_panel == preview && !stay_in_preview)
        {
            set_current_panel(view3D);
            view_toolbar.select_item("3D");
        }

        if (wxGetApp().mainframe && wxGetApp().mainframe->m_modern_tabbar)
        {
            if (!stay_in_preview)
                wxGetApp().mainframe->m_modern_tabbar->EnableTab(DSKY::ModernTabBar::TAB_PREVIEW, false);
            wxGetApp().mainframe->m_modern_tabbar->UpdateSliceButtonState(false);
        }

        // The 3D scene has to be reloaded because of the wipe tower preview box.
        if (config->opt_bool("wipe_tower"))
            return_state |= UPDATE_BACKGROUND_PROCESS_REFRESH_SCENE;

        notification_manager->set_slicing_progress_hidden();
    }

    if ((invalidated != Print::APPLY_STATUS_UNCHANGED || force_validation) && !background_process.empty())
    {
        // The delayed error message is no more valid.
        delayed_error_message.clear();
        // The state of the Print changed, and it is non-zero. Let's validate it and give the user feedback on errors.
        std::string err = background_process.validate(&warnings);
        if (err.empty())
        {
            notification_manager->set_all_slicing_errors_gray(true);
            notification_manager->close_notification_of_type(NotificationType::ValidateError);
            if (invalidated != Print::APPLY_STATUS_UNCHANGED && background_processing_enabled())
                return_state |= UPDATE_BACKGROUND_PROCESS_RESTART;

            // Pass a warning from validation and either show a notification,
            // or hide the old one.
            process_validation_warning(warnings);
            GLCanvas3D *canvas = view3D->get_canvas3d();
            canvas->set_as_dirty();
            canvas->request_extra_frame();
        }
        else
        {
            // The print is not valid.
            // Show error as notification. With a calibration open the test's notice says why instead.
            if (model.calibration() == nullptr)
                notification_manager->push_validate_error_notification(err);
            // The typed warnings are of the print as it last validated; the next valid update shows them again
            close_typed_validation_warnings();
            return_state |= UPDATE_BACKGROUND_PROCESS_INVALID;
        }
    }
    else
    {
        if (invalidated == Print::APPLY_STATUS_UNCHANGED && !background_process.empty())
        {
            std::vector<std::string> warnings;
            std::string err = background_process.validate(&warnings);
            if (!err.empty())
            {
                // An unchanged, invalid print ends the update here, and the notice is made at this end too
                finish_calibration_update(first_bed_error);
                return return_state;
            }
        }

        if (!this->delayed_error_message.empty())
            // Reusing the old state.
            return_state |= UPDATE_BACKGROUND_PROCESS_INVALID;
    }

    //actualizate warnings
    if (invalidated != Print::APPLY_STATUS_UNCHANGED || background_process.empty())
    {
        if (background_process.empty())
            process_validation_warning(std::vector<std::string>());
        actualize_slicing_warnings(*this->background_process.current_print());
        actualize_object_warnings(*this->background_process.current_print());
        show_warning_dialog = false;
    }

    // The warnings under both Tuned for nozzle lines name the extruders the print uses, which the apply above may
    // have changed whether the print validated or not
    if (auto *print_tab = dynamic_cast<TabPrint *>(wxGetApp().get_tab(Preset::TYPE_PRINT)))
        print_tab->update_tuned_nozzle_line();
    sidebar->update_tuned_nozzle_row();

    if (invalidated != Print::APPLY_STATUS_UNCHANGED && was_running && !this->background_process.running() &&
        (return_state & UPDATE_BACKGROUND_PROCESS_RESTART) == 0)
    {
        // The background processing was killed and it will not be restarted.
        // Post the "canceled" callback message, so that it will be processed after any possible pending status bar update messages.
        wxQueueEvent(DSKY::wxGetApp().mainframe->m_plater,
                     new SlicingProcessCompletedEvent(EVT_PROCESS_COMPLETED, 0, SlicingProcessCompletedEvent::Cancelled,
                                                      std::exception_ptr{}));
    }

    if ((return_state & UPDATE_BACKGROUND_PROCESS_INVALID) != 0)
    {
        // Validation of the background data failed. With a calibration open the test's notice says so, and no
        // button is relabelled.
        if (model.calibration() == nullptr)
        {
            const wxString invalid_str = _L("Invalid data");
            for (auto btn : {ActionButtonType::Reslice, ActionButtonType::SendGCode, ActionButtonType::Export})
                set_action_label(btn, invalid_str);
        }
        s_print_statuses[s_multiple_beds.get_active_bed()] = PrintStatus::invalid;
        if (wxGetApp().mainframe && wxGetApp().mainframe->m_modern_tabbar)
            wxGetApp().mainframe->m_modern_tabbar->UpdateSliceButtonState(false);
    }
    else
    {
        // Background data is valid.
        if ((return_state & UPDATE_BACKGROUND_PROCESS_RESTART) != 0 ||
            (return_state & UPDATE_BACKGROUND_PROCESS_REFRESH_SCENE) != 0)
            notification_manager->set_slicing_progress_hidden();

        set_action_label(ActionButtonType::Export, _(label_btn_export));
        set_action_label(ActionButtonType::SendGCode, _(label_btn_send));
        dirty_state.update_from_preview();

        const wxString slice_string = background_process.running() && wxGetApp().get_mode() == comSimple
                                          ? _L("Slicing") + dots
                                          : _L("Slice now");
        set_action_label(ActionButtonType::Reslice, slice_string);
        if (background_process.finished())
            show_action_buttons(false);
        else if (!background_process.empty() &&
                 !background_process.running()) /* Do not update buttons if background process is running
                                                 * This condition is important when this function is called
                                                 * several times during calculations
                                                 * */
            show_action_buttons(true);
    }

    // Keep ModernTabBar slice button in sync with actual print state.
    // The button shows "Export G-code" only when the active bed has finished slicing.
    if (invalidated != Print::APPLY_STATUS_UNCHANGED && wxGetApp().mainframe && wxGetApp().mainframe->m_modern_tabbar)
        wxGetApp().mainframe->m_modern_tabbar->UpdateSliceButtonState(
            s_print_statuses[s_multiple_beds.get_active_bed()] == PrintStatus::finished);

    // The notice is made before the Slice button is enabled, whose tooltip gives it
    finish_calibration_update(first_bed_error);
    this->q->object_list_changed();
    return return_state;
}

// Restart background processing thread based on a bitmask of UpdateBackgroundProcessReturnState.
bool Plater::priv::restart_background_process(unsigned int state)
{
    if (!m_worker.is_idle())
    {
        // Avoid a race condition
        return false;
    }

    // An update the calibration's plate held applied nothing, so nothing starts from it
    if (!this->background_process.empty() && (state & priv::UPDATE_BACKGROUND_PROCESS_INVALID) == 0 &&
        (state & priv::UPDATE_BACKGROUND_PROCESS_HELD) == 0 &&
        (((state & UPDATE_BACKGROUND_PROCESS_FORCE_RESTART) != 0 && !this->background_process.finished()) ||
         (state & UPDATE_BACKGROUND_PROCESS_FORCE_EXPORT) != 0 || (state & UPDATE_BACKGROUND_PROCESS_RESTART) != 0))
    {
        // The print is valid and it can be started.

        if (this->background_process.start())
        {
            crash::note_action(crash::Action::SliceStart, s_multiple_beds.get_active_bed());
            // A slice started while the Preview is up was not asked for by the user, so its completion
            // must not move them; a slice started from Prepare still lands in the Preview.
            sidebar_auto_reslice = sidebar_processing_active();
            // Only a slice started from the Preview keeps the layers on view.
            if (!sidebar_auto_reslice && preview != nullptr)
                preview->release_layers();
            if (!show_warning_dialog)
                on_slicing_began();
            return true;
        }
    }
    return false;
}

void Plater::priv::export_gcode(fs::path output_path, bool output_path_on_removable_media, PrintHostJob upload_job)
{
    wxCHECK_RET(!(output_path.empty() && upload_job.empty()), "export_gcode: output_path and upload_job empty");

    // After a fault no G-code is exported or uploaded
    if (model.objects.empty() || crash::tainted())
        return;

    if (background_process.is_export_scheduled())
    {
        DSKY::show_error(q, _L("Another export job is currently running."));
        return;
    }

    // The slicing thread is still writing the G-code buffer; reading it now would export a torn copy.
    if (background_process.in_flight())
    {
        DSKY::show_error(q, _L("Slicing is in progress. Export the G-code when it finishes."));
        return;
    }

    // A calibration file is never overwritten, under the name the exported print's statistics finally give the file
    // either
    if (const Print *print = background_process.fff_print();
        print != nullptr && !output_path.empty() &&
        q->refuses_calibration_target(fs::path(print->print_statistics().finalize_output_path(output_path.string()))))
        return;

    show_warning_dialog = true;
    if (!output_path.empty())
    {
        // Show export notification
        notification_manager->push_delayed_notification(NotificationType::ExportOngoing, []() { return true; }, 1000, 0);

        try
        {
            // Export directly from memory - no re-slicing needed!
            background_process.direct_export_gcode(output_path.string(), output_path_on_removable_media);

            // Close "Exporting..." notification
            notification_manager->stop_delayed_notifications_of_type(NotificationType::ExportOngoing);
            notification_manager->close_notification_of_type(NotificationType::ExportOngoing);

            // Show "Export finished" notification with open folder option
            notification_manager->push_exporting_finished_notification(
                output_path.string(), output_path.parent_path().string(),
                output_path_on_removable_media && platform_flavor() != PlatformFlavor::LinuxOnChromium);
        }
        catch (const std::exception &e)
        {
            notification_manager->stop_delayed_notifications_of_type(NotificationType::ExportOngoing);
            notification_manager->close_notification_of_type(NotificationType::ExportOngoing);
            DSKY::show_error(q, e.what());
            return;
        }
        // A test's run is recorded under the name its file was written with
        if (const GCodeObject *text = finished_gcode_text(); text != nullptr && model.calibration() != nullptr)
        {
            fs::path written = output_path;
            if (const Print *print = background_process.fff_print(); print != nullptr)
                written = print->print_statistics().finalize_output_path(output_path.string());
            if (const std::optional<Luminary::CalibrationRun> run = make_calibration_run(text->text_buffer(),
                                                                                         written.filename().string()))
                append_calibration_run(*run);
        }
    }
    else
    {
        // The name the upload is sent under, kept before the job is handed to the queue
        const std::string sent_name = upload_job.upload_data.upload_path.filename().string();
        // Upload directly from in-memory G-code, no re-slicing needed.
        // Same approach as direct_export_gcode() but routes through the upload queue.
        try
        {
            background_process.direct_prepare_upload(upload_job);

            wxGetApp().printhost_job_queue().enqueue(std::move(upload_job));
        }
        catch (const std::exception &e)
        {
            DSKY::show_error(q, e.what());
            return;
        }
        // A test's run is recorded when its send has been queued
        if (const GCodeObject *text = finished_gcode_text(); text != nullptr && model.calibration() != nullptr)
            if (const std::optional<Luminary::CalibrationRun> run = make_calibration_run(text->text_buffer(),
                                                                                         sent_name))
                append_calibration_run(*run);
    }
}

unsigned int Plater::priv::update_restart_background_process(bool force_update_scene, bool force_update_preview)
{
    // bitmask of UpdateBackgroundProcessReturnState
    unsigned int state = this->update_background_process(false);
    if (force_update_scene || (state & UPDATE_BACKGROUND_PROCESS_REFRESH_SCENE) != 0)
        view3D->reload_scene(false);

    if (force_update_preview)
        this->preview->reload_print();
    this->restart_background_process(state);
    return state;
}

void Plater::priv::update_fff_scene()
{
    if (this->preview != nullptr)
    {
        this->preview->reload_print();
    }
    // In case this was MM print, wipe tower bounding box on 3D tab might need redrawing with exact depth:
    // However, if user is viewing Preview tab, skip this expensive operation (~10 seconds)
    if (!is_preview_shown())
    {
        view3D->reload_scene(true);
    }
    else
    {
        // Mark that 3D scene needs refresh when user switches back to Prepare tab
        delayed_scene_refresh = true;
    }
}

// class used to show a wxBusyCursor and a wxBusyInfo
// and hide them on demand
class Busy
{
    wxWindow *m_parent{nullptr};
    std::unique_ptr<wxBusyCursor> m_cursor;
    std::unique_ptr<wxBusyInfo> m_dlg;

public:
    Busy(const wxString &message, wxWindow *parent = nullptr)
    {
        m_parent = parent;
        m_cursor = std::make_unique<wxBusyCursor>();
        m_dlg = std::make_unique<wxBusyInfo>(message, m_parent);
    }

    ~Busy() { reset(); }

    void update(const wxString &message)
    {
        // wxBusyInfo::UpdateLabel() has no effect, so the message is changed by building a new dialog.
        m_dlg = std::make_unique<wxBusyInfo>(message, m_parent);
        //        m_dlg->UpdateLabel(message);
    }

    void reset()
    {
        m_cursor.reset();
        m_dlg.reset();
    }
};

bool Plater::priv::replace_volume_with_stl(int object_idx, int volume_idx, const fs::path &new_path,
                                           const wxString &snapshot)
{
    // A calibration's meshes are its own
    if (q->calibration_refuses("replace_volume"))
        return false;
    const std::string path = new_path.string();
    Busy busy(_L("Replace from:") + " " + from_u8(path), q->get_current_canvas3D()->get_wxglcanvas());

    Model new_model;
    try
    {
        new_model = FileReader::load_model(path);
        for (ModelObject *model_object : new_model.objects)
        {
            model_object->center_around_origin();
            model_object->ensure_on_bed();
        }
    }
    catch (std::exception &e)
    {
        // error while loading
        busy.reset();
        DSKY::show_error(q, e.what());
        return false;
    }

    // A project file that holds settings and no object loads without an error
    if (new_model.objects.empty() || new_model.objects.front()->volumes.empty())
    {
        busy.reset();
        DSKY::show_error(q, _L("The supplied file couldn't be read because it's empty"));
        return false;
    }

    if (new_model.objects.size() > 1 || new_model.objects.front()->volumes.size() > 1)
    {
        MessageDialog dlg(q, _L("Unable to replace with more than one volume"), _L("Error during replace"),
                          wxOK | wxOK_DEFAULT | wxICON_WARNING);
        dlg.ShowModal();
        return false;
    }

    if (!snapshot.empty())
        q->take_snapshot(snapshot);

    ModelObject *old_model_object = model.objects[object_idx];
    ModelVolume *old_volume = old_model_object->volumes[volume_idx];

    bool sinking = old_model_object->min_z() < SINKING_Z_THRESHOLD;

    ModelObject *new_model_object = new_model.objects.front();
    old_model_object->add_volume(*new_model_object->volumes.front());
    ModelVolume *new_volume = old_model_object->volumes.back();
    new_volume->set_new_unique_id();
    new_volume->config.apply(old_volume->config);
    new_volume->set_type(old_volume->type());
    new_volume->set_material_id(old_volume->material_id());
    new_volume->set_transformation(old_volume->get_transformation());
    new_volume->translate(new_volume->get_transformation().get_matrix_no_offset() *
                          (new_volume->source.mesh_offset - old_volume->source.mesh_offset));
    assert(!old_volume->source.is_converted_from_inches || !old_volume->source.is_converted_from_meters);
    if (old_volume->source.is_converted_from_inches)
        ModelProcessing::convert_from_imperial_units(new_volume);
    else if (old_volume->source.is_converted_from_meters)
        ModelProcessing::convert_from_meters(new_volume);

    if (old_volume->mesh().its == new_volume->mesh().its)
    {
        // This function is called both from reload_from_disk and replace_with_stl.
        // We need to make sure that the painted data point to existing triangles.
        new_volume->supported_facets.assign(old_volume->supported_facets);
        new_volume->seam_facets.assign(old_volume->seam_facets);
        new_volume->mm_segmentation_facets.assign(old_volume->mm_segmentation_facets);
        new_volume->fuzzy_skin_facets.assign(old_volume->fuzzy_skin_facets);
        new_volume->counterbore_bridge_facets.assign(old_volume->counterbore_bridge_facets);
    }
    std::swap(old_model_object->volumes[volume_idx], old_model_object->volumes.back());
    old_model_object->delete_volume(old_model_object->volumes.size() - 1);
    if (!sinking)
        old_model_object->ensure_on_bed();
    old_model_object->sort_volumes(get_config_bool("order_volumes"));

    // if object has just one volume, rename object too
    if (old_model_object->volumes.size() == 1)
        old_model_object->name = old_model_object->volumes.front()->name;

    // update new name in ObjectList
    sidebar->obj_list()->update_name_in_list(object_idx, volume_idx);
    sidebar->obj_list()->update_item_error_icon(object_idx, volume_idx);

    return true;
}

void Plater::priv::replace_with_stl()
{
    // A calibration's meshes are its own
    if (q->calibration_refuses("replace"))
        return;
    if (!q->canvas3D()->get_gizmos_manager().check_gizmos_closed_except(GLGizmosManager::EType::Undefined))
        return;

    const Selection &selection = get_selection();

    if (selection.is_wipe_tower() || get_selection().get_volume_idxs().size() != 1)
        return;

    const GLVolume *v = selection.get_first_volume();
    int object_idx = v->object_idx();
    int volume_idx = v->volume_idx();

    // collects paths of files to load

    const ModelObject *object = model.objects[object_idx];
    const ModelVolume *volume = object->volumes[volume_idx];

    fs::path input_path;
    if (!volume->source.input_file.empty() && fs::exists(volume->source.input_file))
        input_path = volume->source.input_file;

    wxString title = _L("Select the new file");
    title += ":";
    wxFileDialog dialog(q, title, "", from_u8(input_path.filename().string()), file_wildcards(FT_MODEL),
                        wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    if (dialog.ShowModal() != wxID_OK)
        return;

    fs::path out_path = dialog.GetPath().ToUTF8().data();
    if (out_path.empty())
    {
        MessageDialog dlg(q, _L("File for the replace wasn't selected"), _L("Error during replace"),
                          wxOK | wxOK_DEFAULT | wxICON_WARNING);
        dlg.ShowModal();
        return;
    }

    if (!replace_volume_with_stl(object_idx, volume_idx, out_path, _L("Replace with STL")))
        return;

    // update 3D scene
    update();

    // new GLVolumes have been created at this point, so update their printable state
    for (size_t i = 0; i < model.objects.size(); ++i)
    {
        view3D->get_canvas3d()->update_instance_printable_state_for_object(i);
    }
}

static std::vector<std::pair<int, int>> reloadable_volumes(const Model &model, const Selection &selection)
{
    std::vector<std::pair<int, int>> ret;
    const std::set<unsigned int> &selected_volumes_idxs = selection.get_volume_idxs();
    for (unsigned int idx : selected_volumes_idxs)
    {
        const GLVolume &v = *selection.get_volume(idx);
        const int o_idx = v.object_idx();
        if (0 <= o_idx && o_idx < int(model.objects.size()))
        {
            const ModelObject *obj = model.objects[o_idx];
            const int v_idx = v.volume_idx();
            if (0 <= v_idx && v_idx < int(obj->volumes.size()))
            {
                const ModelVolume *vol = obj->volumes[v_idx];
                if (!vol->source.is_from_builtin_objects && !vol->source.input_file.empty() &&
                    !fs::path(vol->source.input_file).extension().string().empty())
                    ret.push_back({o_idx, v_idx});
            }
        }
    }
    return ret;
}

void Plater::priv::reload_from_disk()
{
    // A calibration's meshes are its own
    if (q->calibration_refuses("reload"))
        return;
    // collect selected reloadable ModelVolumes
    std::vector<std::pair<int, int>> selected_volumes = reloadable_volumes(model, get_selection());

    // nothing to reload, return
    if (selected_volumes.empty())
        return;

    std::sort(selected_volumes.begin(), selected_volumes.end(),
              [](const std::pair<int, int> &v1, const std::pair<int, int> &v2)
              { return (v1.first < v2.first) || (v1.first == v2.first && v1.second < v2.second); });

    selected_volumes.erase(std::unique(selected_volumes.begin(), selected_volumes.end(),
                                       [](const std::pair<int, int> &v1, const std::pair<int, int> &v2)
                                       { return (v1.first == v2.first) && (v1.second == v2.second); }),
                           selected_volumes.end());

    // collects paths of files to load
    std::vector<fs::path> input_paths;
    std::vector<fs::path> missing_input_paths;
    std::vector<std::pair<fs::path, fs::path>> replace_paths;
    for (auto [obj_idx, vol_idx] : selected_volumes)
    {
        const ModelObject *object = model.objects[obj_idx];
        const ModelVolume *volume = object->volumes[vol_idx];
        if (fs::exists(volume->source.input_file))
            input_paths.push_back(volume->source.input_file);
        else
        {
            // searches the source in the same folder containing the object
            bool found = false;
            if (!object->input_file.empty())
            {
                fs::path object_path = fs::path(object->input_file).remove_filename();
                if (!object_path.empty())
                {
                    object_path /= fs::path(volume->source.input_file).filename();
                    if (fs::exists(object_path))
                    {
                        input_paths.push_back(object_path);
                        found = true;
                    }
                }
            }
            if (!found)
                missing_input_paths.push_back(volume->source.input_file);
        }
    }

    std::sort(missing_input_paths.begin(), missing_input_paths.end());
    missing_input_paths.erase(std::unique(missing_input_paths.begin(), missing_input_paths.end()),
                              missing_input_paths.end());

    while (!missing_input_paths.empty())
    {
        // ask user to select the missing file
        fs::path search = missing_input_paths.back();
        wxString title = _L("Please select the file to reload");
#if defined(__APPLE__)
        title += " (" + from_u8(search.filename().string()) + ")";
#endif // __APPLE__
        title += ":";
        wxFileDialog dialog(q, title, "", from_u8(search.filename().string()), file_wildcards(FT_MODEL),
                            wxFD_OPEN | wxFD_FILE_MUST_EXIST);
        if (dialog.ShowModal() != wxID_OK)
            return;

        std::string sel_filename_path = dialog.GetPath().ToUTF8().data();
        std::string sel_filename = fs::path(sel_filename_path).filename().string();
        if (boost::algorithm::iequals(search.filename().string(), sel_filename))
        {
            input_paths.push_back(sel_filename_path);
            missing_input_paths.pop_back();

            fs::path sel_path = fs::path(sel_filename_path).remove_filename().string();

            std::vector<fs::path>::iterator it = missing_input_paths.begin();
            while (it != missing_input_paths.end())
            {
                // try to use the path of the selected file with all remaining missing files
                fs::path repathed_filename = sel_path;
                repathed_filename /= it->filename();
                if (fs::exists(repathed_filename))
                {
                    input_paths.push_back(repathed_filename.string());
                    it = missing_input_paths.erase(it);
                }
                else
                    ++it;
            }
        }
        else
        {
            wxString message = _L("The selected file") + " (" + from_u8(sel_filename) + ") " +
                               _L("differs from the original file") + " (" + from_u8(search.filename().string()) +
                               ").\n" + _L("Do you want to replace it") + " ?";
            //wxMessageDialog dlg(q, message, wxMessageBoxCaptionStr, wxYES_NO | wxYES_DEFAULT | wxICON_QUESTION);
            MessageDialog dlg(q, message, wxMessageBoxCaptionStr, wxYES_NO | wxYES_DEFAULT | wxICON_QUESTION);
            if (dlg.ShowModal() == wxID_YES)
                replace_paths.emplace_back(search, sel_filename_path);

            missing_input_paths.pop_back();
        }
    }

    std::sort(input_paths.begin(), input_paths.end());
    input_paths.erase(std::unique(input_paths.begin(), input_paths.end()), input_paths.end());

    std::sort(replace_paths.begin(), replace_paths.end());
    replace_paths.erase(std::unique(replace_paths.begin(), replace_paths.end()), replace_paths.end());

    Plater::TakeSnapshot snapshot(q, _L("Reload from disk"));

    std::vector<wxString> fail_list;

    Busy busy(_L("Reload from:"), q->get_current_canvas3D()->get_wxglcanvas());

    // load one file at a time
    for (size_t i = 0; i < input_paths.size(); ++i)
    {
        const auto &path = input_paths[i].string();

        busy.update(_L("Reload from:") + " " + from_u8(path));

        Model new_model;
        try
        {
            new_model = FileReader::load_model(path);
            for (ModelObject *model_object : new_model.objects)
            {
                model_object->center_around_origin();
                model_object->ensure_on_bed();
            }
        }
        catch (std::exception &e)
        {
            // error while loading
            busy.reset();
            DSKY::show_error(q, e.what());
            return;
        }

        // update the selected volumes whose source is the current file
        for (auto [obj_idx, vol_idx] : selected_volumes)
        {
            ModelObject *old_model_object = model.objects[obj_idx];
            ModelVolume *old_volume = old_model_object->volumes[vol_idx];

            bool sinking = old_model_object->min_z() < SINKING_Z_THRESHOLD;

            bool has_source = !old_volume->source.input_file.empty() &&
                              boost::algorithm::iequals(fs::path(old_volume->source.input_file).filename().string(),
                                                        fs::path(path).filename().string());
            bool has_name = !old_volume->name.empty() &&
                            boost::algorithm::iequals(old_volume->name, fs::path(path).filename().string());
            if (has_source || has_name)
            {
                int new_volume_idx = -1;
                int new_object_idx = -1;
                bool match_found = false;
                // take idxs from the matching volume
                // A project's source indices can be missing (-1) or written out of range
                if (has_source && old_volume->source.object_idx >= 0 &&
                    old_volume->source.object_idx < int(new_model.objects.size()))
                {
                    const ModelObject *obj = new_model.objects[old_volume->source.object_idx];
                    if (old_volume->source.volume_idx >= 0 && old_volume->source.volume_idx < int(obj->volumes.size()))
                    {
                        if (obj->volumes[old_volume->source.volume_idx]->name == old_volume->name)
                        {
                            new_volume_idx = old_volume->source.volume_idx;
                            new_object_idx = old_volume->source.object_idx;
                            match_found = true;
                        }
                    }
                }

                if (!match_found && has_name)
                {
                    // take idxs from the 1st matching volume
                    for (size_t o = 0; o < new_model.objects.size(); ++o)
                    {
                        ModelObject *obj = new_model.objects[o];
                        bool found = false;
                        for (size_t v = 0; v < obj->volumes.size(); ++v)
                        {
                            if (obj->volumes[v]->name == old_volume->name)
                            {
                                new_volume_idx = (int) v;
                                new_object_idx = (int) o;
                                found = true;
                                break;
                            }
                        }
                        if (found)
                            break;
                    }
                }

                if (new_object_idx < 0 || int(new_model.objects.size()) <= new_object_idx)
                {
                    fail_list.push_back(from_u8(has_source ? old_volume->source.input_file : old_volume->name));
                    continue;
                }
                ModelObject *new_model_object = new_model.objects[new_object_idx];
                if (new_volume_idx < 0 || int(new_model_object->volumes.size()) <= new_volume_idx)
                {
                    fail_list.push_back(from_u8(has_source ? old_volume->source.input_file : old_volume->name));
                    continue;
                }

                old_model_object->add_volume(*new_model_object->volumes[new_volume_idx]);
                ModelVolume *new_volume = old_model_object->volumes.back();
                new_volume->set_new_unique_id();
                new_volume->config.apply(old_volume->config);
                new_volume->set_type(old_volume->type());
                new_volume->set_material_id(old_volume->material_id());
                new_volume->set_transformation(
                    old_volume->get_transformation().get_matrix() *
                    old_volume->source.transform.get_matrix_no_offset() *
                    Geometry::translation_transform(new_volume->source.mesh_offset - old_volume->source.mesh_offset) *
                    new_volume->source.transform.get_matrix_no_offset().inverse());
                new_volume->source.object_idx = old_volume->source.object_idx;
                new_volume->source.volume_idx = old_volume->source.volume_idx;
                assert(!old_volume->source.is_converted_from_inches || !old_volume->source.is_converted_from_meters);
                if (old_volume->source.is_converted_from_inches)
                    ModelProcessing::convert_from_imperial_units(new_volume);
                else if (old_volume->source.is_converted_from_meters)
                    ModelProcessing::convert_from_meters(new_volume);
                std::swap(old_model_object->volumes[vol_idx], old_model_object->volumes.back());
                old_model_object->delete_volume(old_model_object->volumes.size() - 1);
                if (!sinking)
                    old_model_object->ensure_on_bed();
                old_model_object->sort_volumes(get_config_bool("order_volumes"));

                // Fix warning icon in object list
                wxGetApp().obj_list()->update_item_error_icon(obj_idx, vol_idx);
            }
        }
    }

    busy.reset();

    for (auto [src, dest] : replace_paths)
    {
        for (auto [obj_idx, vol_idx] : selected_volumes)
        {
            if (boost::algorithm::iequals(model.objects[obj_idx]->volumes[vol_idx]->source.input_file, src.string()))
                replace_volume_with_stl(obj_idx, vol_idx, dest, "");
        }
    }

    if (!fail_list.empty())
    {
        wxString message = _L("Unable to reload:") + "\n";
        for (const wxString &s : fail_list)
        {
            message += s + "\n";
        }
        //wxMessageDialog dlg(q, message, _L("Error during reload"), wxOK | wxOK_DEFAULT | wxICON_WARNING);
        MessageDialog dlg(q, message, _L("Error during reload"), wxOK | wxOK_DEFAULT | wxICON_WARNING);
        dlg.ShowModal();
    }

    // update 3D scene
    update();

    // new GLVolumes have been created at this point, so update their printable state
    for (size_t i = 0; i < model.objects.size(); ++i)
    {
        view3D->get_canvas3d()->update_instance_printable_state_for_object(i);
    }
}

void Plater::priv::reload_all_from_disk()
{
    // A calibration's meshes are its own
    if (q->calibration_refuses("reload_all"))
        return;
    if (model.objects.empty())
        return;

    Plater::TakeSnapshot snapshot(q, _L("Reload all from disk"));
    Plater::SuppressSnapshots suppress(q);

    Selection &selection = get_selection();
    Selection::IndicesList curr_idxs = selection.get_volume_idxs();
    // reload from disk uses selection
    select_all();
    reload_from_disk();
    // restore previous selection
    selection.clear();
    for (unsigned int idx : curr_idxs)
    {
        selection.add(idx, false);
    }
}

void Plater::priv::set_current_panel(wxPanel *panel)
{
    if (std::find(panels.begin(), panels.end(), panel) == panels.end())
        return;

    // The calibration window's pending edit is committed before the view changes, where the plate can be rebuilt;
    // the panel switches either way, and an edit not committed stays pending
    if (model.calibration() != nullptr && q->calibration_can_rebuild())
        take_calibration_pending_edit();

#ifdef __WXMAC__
    bool force_render = (current_panel != nullptr);
#endif // __WXMAC__

    ScopeGuard guard([]() { s_reload_preview_after_switching_beds = false; });

    if (current_panel == panel)
    {
        // Back from a Settings tab: re-assert the floating sidebar's place and z-order over the canvas.
        apply_sidebar();
        if (!s_reload_preview_after_switching_beds)
            return;
        else
        {
            // Another plate holds other objects: it shows in full.
            if (preview != nullptr)
                preview->release_layers();
            update_background_process();
        }
    }

    // see: Plater::priv::object_list_changed()
    const bool slice_on_entry = panel == preview && wxGetApp().is_editor() &&
                                !background_process.is_export_scheduled() &&
                                s_multiple_beds.is_bed_occupied(s_multiple_beds.get_active_bed()) &&
                                is_sliceable(s_print_statuses[s_multiple_beds.get_active_bed()]);
    // The shells are loaded, unfilled, while the Preview is still hidden, so the first frame it presents holds them
    if (slice_on_entry)
    {
        preview->get_canvas3d()->load_gcode_shells();
        preview->get_canvas3d()->set_shell_progress(0.0);
    }

    wxPanel *old_panel = current_panel;
    current_panel = panel;

    // Deactivate the preview clip controller when navigating away from Preview
    if (old_panel == preview && panel != preview)
    {
        // Leaving the Preview with no finished slice: its tab goes dark until a slice lands, as before.
        if (s_print_statuses[s_multiple_beds.get_active_bed()] != PrintStatus::finished && wxGetApp().mainframe &&
            wxGetApp().mainframe->m_modern_tabbar)
            wxGetApp().mainframe->m_modern_tabbar->EnableTab(DSKY::ModernTabBar::TAB_PREVIEW, false);

        GCodeViewer &gcode_viewer = preview->get_canvas3d()->get_gcode_viewer();
        if (gcode_viewer.get_preview_clip_controller().is_active())
            gcode_viewer.get_preview_clip_controller().deactivate();
        gcode_viewer.get_libvgcode_viewer().reset_clipping_plane();
    }

    // to reduce flickering when changing view, first set as visible the new current panel
    for (wxPanel *p : panels)
    {
        if (p == current_panel)
        {
#ifdef __WXMAC__
            // On Mac we need also to force a render to avoid flickering when changing view
            if (force_render)
            {
                if (p == view3D)
                    dynamic_cast<View3D *>(p)->get_canvas3d()->render();
                else if (p == preview)
                    dynamic_cast<Preview *>(p)->get_canvas3d()->render();
            }
#endif // __WXMAC__
            p->Show();
        }
    }
#ifdef _WIN32
    // The sidebar is a child of the panel it floats over. One that stays shown moves to the new panel before the
    // old one hides, so it never hides with the old panel.
    if (sidebar->IsShown() && sidebar_wanted() && sidebar->GetParent() != current_panel)
        sidebar->Reparent(current_panel);
    // The Preview's canvas is left holding the background alone, so the next time the Preview is shown it never
    // shows a slice that has changed since
    if (old_panel == preview && current_panel != preview)
        preview->get_canvas3d()->present_background_frame();
#endif
    // then set to invisible the other
    for (wxPanel *p : panels)
    {
        if (p != current_panel)
            p->Hide();
    }

    panel_sizer->Layout();

    // The sidebar floats over the new panel, or hides, as that panel's state says.
    apply_sidebar();

#ifdef _WIN32
    // A window just shown or grown shows its old pixels at the top left and the background brush elsewhere until
    // its first paint, and the work below (starting the slice) runs before the event loop would paint. Presenting
    // a frame now, with the canvas shown and laid out, puts a complete image on screen first.
    if (old_panel != current_panel)
    {
        if (GLCanvas3D *canvas = get_current_canvas3D(); canvas != nullptr)
            canvas->render();
        // The sidebar paints what it has pending now as well, before that work starts
        if (sidebar->IsShown())
            paint_pending_now(sidebar);
    }
#endif

    if (current_panel == view3D)
    {
        if (s_multiple_beds.stop_autoslice(true))
        {
            sidebar->switch_from_autoslicing_mode();
            update_background_process();
        }

        if (old_panel == preview)
            preview->get_canvas3d()->unbind_event_handlers();

        view3D->get_canvas3d()->bind_event_handlers();

        if (view3D->is_reload_delayed())
        {
            // Delayed loading of the 3D scene.
            view3D->reload_scene(true);
        }

        // sets the canvas as dirty to force a render at the 1st idle event (wxWidgets IsShownOnScreen() is buggy and cannot be used reliably)
        view3D->set_as_dirty();
        // reset cached size to force a resize on next call to render() to keep imgui in synch with canvas size
        view3D->get_canvas3d()->reset_old_size();
        view_toolbar.select_item("3D");
        if (notification_manager != nullptr)
            notification_manager->set_in_preview(false);

        if (wxGetApp().mainframe && wxGetApp().mainframe->m_modern_tabbar)
        {
            // Only switch to Prepare tab if currently on Preview tab
            if (wxGetApp().mainframe->m_modern_tabbar->IsSelected(DSKY::ModernTabBar::TAB_PREVIEW))
            {
                wxGetApp().mainframe->m_modern_tabbar->SelectTab(DSKY::ModernTabBar::TAB_PREPARE);
            }
        }
    }
    else if (current_panel == preview)
    {
        if (old_panel == view3D)
        {
            view3D->get_canvas3d()->unbind_event_handlers();
            // Coming from Prepare, the Preview opens on the full object.
            preview->release_layers();
        }

        preview->get_canvas3d()->bind_event_handlers();

        if (wxGetApp().is_editor())
        {
            if (slice_on_entry)
            {
                preview->get_canvas3d()->init_gcode_viewer();
                q->reslice();
            }
            // keeps current gcode preview, if any
            preview->reload_print();

            if (!s_multiple_beds.is_bed_occupied(s_multiple_beds.get_active_bed()))
                preview->get_canvas3d()->reset_gcode_toolpaths();
        }

        preview->set_as_dirty();
        // reset cached size to force a resize on next call to render() to keep imgui in synch with canvas size
        preview->get_canvas3d()->reset_old_size();
        view_toolbar.select_item("Preview");
        if (notification_manager != nullptr)
            notification_manager->set_in_preview(true);

        if (wxGetApp().mainframe && wxGetApp().mainframe->m_modern_tabbar)
        {
            wxGetApp().mainframe->m_modern_tabbar->SelectTab(DSKY::ModernTabBar::TAB_PREVIEW);
        }
    }

#ifdef _WIN32
    // The shells or the reloaded scene are on screen before the slice's first status arrives
    if (old_panel != current_panel)
        if (GLCanvas3D *canvas = get_current_canvas3D(); canvas != nullptr)
            canvas->render();
#endif

    current_panel->SetFocusFromKbd();
}

void Plater::priv::on_slicing_update(SlicingStatusEvent &evt)
{
    if (evt.status.percent >= -1)
    {
        if (!m_worker.is_idle())
        {
            // Avoid a race condition
            return;
        }
        // Don't call set_slicing_progress_rendering() as it resets progress to 0%
        // Just update the percentage and text normally - stays at 100% when rendering
        notification_manager->set_slicing_progress_percentage(evt.status.text, (float) evt.status.percent / 100.0f);

        if (preview && preview->IsShown() && evt.status.percent >= 0 && evt.status.percent <= 100)
        {
            // The shells scale the progress by their own height: the print's layers belong to the slicing thread,
            // which deletes and rebuilds them while this event waits in the queue
            preview->get_canvas3d()->set_shell_progress(evt.status.percent / 100.0);
            preview->get_canvas3d()->set_as_dirty();
            preview->get_canvas3d()->request_extra_frame();
        }
    }

    if (evt.status.flags & PrintBase::SlicingStatus::RELOAD_SCENE)
    {
        this->update_fff_scene();
    }

    // Plain progress ticks carry no warning flags. Only warning events touch the notification
    // lists (a new warning, or the deliberate warning_step == -1 full refresh sent on a bed
    // switch and at process completion), so a warning is pushed once and a user's dismissal
    // sticks; slice start closes the previous slice's warnings via clear_warnings().
    if ((evt.status.flags & (PrintBase::SlicingStatus::UPDATE_PRINT_STEP_WARNINGS |
                             PrintBase::SlicingStatus::UPDATE_PRINT_OBJECT_STEP_WARNINGS)) == 0)
        return;

    // Warnings belong to the print the background process is slicing, which under multi-bed
    // autoslicing is not necessarily the active bed's print.
    const Print *warning_print = this->background_process.fff_print();
    if (warning_print == nullptr)
        return;

    std::vector<ObjectID> object_ids = {evt.status.warning_object_id};
    std::vector<int> warning_steps = {evt.status.warning_step};
    std::vector<int> flagss = {int(evt.status.flags)};

    // A warning_step of -1 asks for a full refresh: close every slicing warning, then push
    // again every warning that is still current, for both print and object steps.
    const bool refresh_all_warnings = warning_steps.front() == -1;
    if (refresh_all_warnings)
    {
        flagss = {PrintBase::SlicingStatus::UPDATE_PRINT_STEP_WARNINGS,
                  PrintBase::SlicingStatus::UPDATE_PRINT_OBJECT_STEP_WARNINGS};
        // Warnings only: the loop below re-pushes warnings but never errors, which are pushed
        // solely at process completion, so closing errors here would lose them for good.
        notification_manager->close_slicing_warnings();
    }

    for (int flags : flagss)
    {
        // Rebuild the step and object lists for EACH pass: the print pass and the object pass
        // enumerate different step counts, and the object pass needs the real object ids.
        if (refresh_all_warnings)
        {
            warning_steps.clear();
            object_ids.clear();
            if (flags == PrintBase::SlicingStatus::UPDATE_PRINT_STEP_WARNINGS)
            {
                int i = 0;
                while (i < int(psCount))
                {
                    warning_steps.push_back(i);
                    ++i;
                }
                // The print pass reads the print state directly; one entry drives the loop.
                object_ids.push_back(warning_print->id());
            }
            else
            {
                int i = 0;
                while (i < int(posCount))
                {
                    warning_steps.push_back(i);
                    ++i;
                }
                for (const PrintObject *po : warning_print->objects())
                    object_ids.push_back(po->id());
            }
        }

        for (int warning_step : warning_steps)
        {
            for (ObjectID object_id : object_ids)
            {
                if ((flags & PrintBase::SlicingStatus::UPDATE_PRINT_STEP_WARNINGS) &&
                    static_cast<PrintStep>(warning_step) == psAlertWhenSupportsNeeded &&
                    !get_app_config()->get_bool("alert_when_supports_needed"))
                {
                    // This alerts are from psAlertWhenSupportsNeeded and the respective app settings is not Enabled, so discard the alerts.
                }
                else if (flags & (PrintBase::SlicingStatus::UPDATE_PRINT_STEP_WARNINGS |
                                  PrintBase::SlicingStatus::UPDATE_PRINT_OBJECT_STEP_WARNINGS))
                {
                    // Update notification center with warnings of object_id and its warning_step.

                    PrintStateBase::StateWithWarnings state;
                    if (flags & PrintBase::SlicingStatus::UPDATE_PRINT_STEP_WARNINGS)
                    {
                        state = warning_print->step_state_with_warnings(static_cast<PrintStep>(warning_step));
                    }
                    else
                    {
                        const PrintObject *print_object = warning_print->get_object(object_id);
                        if (print_object)
                            state = print_object->step_state_with_warnings(static_cast<PrintObjectStep>(warning_step));
                    }
                    // Now process state.warnings.
                    for (auto const &warning : state.warnings)
                    {
                        if (warning.current)
                        {
                            // A step-event push re-asserts the warning over a user dismissal;
                            // refresh re-pushes respect it.
                            notification_manager->push_slicing_warning_notification(warning.message, false, object_id,
                                                                                    warning_step,
                                                                                    !refresh_all_warnings);
                            add_warning(warning, object_id.id);
                        }
                    }
                }
            }
        }
    }
}

void Plater::priv::on_slicing_completed(wxCommandEvent &evt)
{
    if (view3D->is_dragging()) // updating scene now would interfere with the gizmo dragging
        delayed_scene_refresh = true;
    else
        this->update_fff_scene();
}

void Plater::priv::on_export_began(wxCommandEvent &evt)
{
    if (show_warning_dialog)
        warnings_dialog();
}
void Plater::priv::on_slicing_began()
{
    clear_warnings();
    notification_manager->close_notification_of_type(NotificationType::SignDetected);
    notification_manager->close_notification_of_type(NotificationType::ExportFinished);
    notification_manager->set_slicing_progress_began();
    s_print_statuses[s_multiple_beds.get_active_bed()] = PrintStatus::running;

    if (preview && preview->IsShown())
    {
        preview->get_canvas3d()->set_shell_progress(0.0);
        preview->get_canvas3d()->set_as_dirty();
        preview->get_canvas3d()->request_extra_frame();
    }
}
void Plater::priv::add_warning(const Luminary::PrintStateBase::Warning &warning, size_t oid)
{
    for (auto const &it : current_warnings)
    {
        if (warning.message_id == it.first.message_id)
        {
            if (warning.message_id != 0 || (warning.message_id == 0 && warning.message == it.first.message))
                return;
        }
    }
    current_warnings.emplace_back(std::pair<Luminary::PrintStateBase::Warning, size_t>(warning, oid));
}
void Plater::priv::actualize_slicing_warnings(const PrintBase &print)
{
    std::vector<ObjectID> ids = print.print_object_ids();
    if (ids.empty())
    {
        clear_warnings();
        return;
    }
    ids.emplace_back(print.id());
    std::sort(ids.begin(), ids.end());
    notification_manager->remove_slicing_warnings_of_released_objects(ids);
    notification_manager->set_all_slicing_warnings_gray(true);
}
void Plater::priv::actualize_object_warnings(const PrintBase &print)
{
    std::vector<ObjectID> ids;
    for (const ModelObject *object : print.model().objects)
    {
        ids.push_back(object->id());
    }
    std::sort(ids.begin(), ids.end());
    notification_manager->remove_simplify_suggestion_of_released_objects(ids);
}
void Plater::priv::clear_warnings()
{
    notification_manager->close_slicing_errors_and_warnings();
    notification_manager->clear_slicing_warning_dismissals();
    this->current_warnings.clear();
}
bool Plater::priv::warnings_dialog()
{
    std::vector<std::pair<Luminary::PrintStateBase::Warning, size_t>> current_critical_warnings{};
    for (const auto &w : current_warnings)
    {
        if (w.first.level == PrintStateBase::WarningLevel::CRITICAL)
        {
            current_critical_warnings.push_back(w);
        }
    }

    if (current_critical_warnings.empty())
        return true;
    std::string text = _u8L("There are active warnings concerning sliced models:") + "\n";
    for (auto const &it : current_critical_warnings)
    {
        text += "\n\n";
        text += it.first.message;
    }
    // Changed to InfoDialog so it can show hyperlinks
    InfoDialog msg_wingow(this->q, format_wxstr("%1% %2%", PREFLIGHT_APP_NAME, _L("generated warnings")), from_u8(text),
                          true);
    const auto res = msg_wingow.ShowModal();
    return res == wxID_OK;
}
void Plater::priv::on_process_completed(SlicingProcessCompletedEvent &evt)
{
    // A completion that arrives after a newer slice has already started belongs to the superseded
    // slice; handling it would stop the running one. The newer slice reports on its own.
    if (this->background_process.in_flight())
        return;
    // An open test's rows are built again however the process ended
    if (model.calibration() != nullptr)
        raise_calibration_rows();

    // Stop the background task, wait until the thread goes into the "Idle" state.
    // At this point of time the thread should be either finished or canceled,
    // so the following call just confirms, that the produced data were consumed.
    this->background_process.stop();
    notification_manager->set_slicing_progress_export_possible();

    // Only a slice the user asked for selects the Preview tab on completion.
    const bool auto_reslice = sidebar_auto_reslice;
    sidebar_auto_reslice = false;

    // Reset the "export G-code path" name, so that the automatic background processing will be enabled again.
    this->background_process.reset_export();
    // This bool stops showing export finished notification even when process_completed_with_error is false
    bool has_error = false;
    if (evt.error())
    {
        std::pair<std::string, bool> message = evt.format_error_message();
        if (evt.critical_error())
        {
            if (q->m_tracking_popup_menu)
            {
                // We don't want to pop-up a message box when tracking a pop-up menu.
                // We postpone the error message instead.
                q->m_tracking_popup_menu_error_message = message.first;
            }
            else
            {
                show_error(q, message.first, message.second);
                notification_manager->set_slicing_progress_hidden();
                notification_manager->stop_delayed_notifications_of_type(NotificationType::ExportOngoing);
            }
        }
        else
            notification_manager->push_slicing_error_notification(message.first);
        if (evt.invalidate_plater())
        {
            const wxString invalid_str = _L("Invalid data");
            for (auto btn : {ActionButtonType::Reslice, ActionButtonType::SendGCode, ActionButtonType::Export})
                set_action_label(btn, invalid_str);
        }
        has_error = true;

        // If slicing failed while on Preview (the Slice button switches to Preview
        // before starting), switch back to Prepare so the sidebar and hamburger icon are restored.
        // Reset print status to idle so the Slice button remains active and the user can retry.
        s_print_statuses[s_multiple_beds.get_active_bed()] = PrintStatus::idle;
        if (wxGetApp().mainframe && wxGetApp().mainframe->m_modern_tabbar)
            wxGetApp().mainframe->m_modern_tabbar->UpdateSliceButtonState(false);
        if (is_preview_shown())
        {
            set_current_panel(view3D);
            if (wxGetApp().mainframe && wxGetApp().mainframe->m_modern_tabbar)
            {
                wxGetApp().mainframe->m_modern_tabbar->SelectTab(DSKY::ModernTabBar::TAB_PREPARE);
                wxGetApp().mainframe->m_modern_tabbar->EnableTab(DSKY::ModernTabBar::TAB_PREVIEW, false);
            }
        }
    }
    if (evt.cancelled())
    {
        this->notification_manager->set_slicing_progress_canceled(_u8L("Slicing Cancelled."));
        // A slice cancelled by a change that made the print invalid leaves the print invalid, not idle
        if (!background_process.empty() && !background_process.validate().empty())
        {
            s_print_statuses[s_multiple_beds.get_active_bed()] = PrintStatus::invalid;
            DBG_COUNT_LOAD("PRINT_STATUS_KEPT_INVALID");
            kept_invalid_reason = "cancelled";
            dbg_log(DBG_ALL, 0., "CALLOCK", "KEPT_INVALID reason=cancelled");
        }
        else
            s_print_statuses[s_multiple_beds.get_active_bed()] = PrintStatus::idle;
        if (wxGetApp().mainframe && wxGetApp().mainframe->m_modern_tabbar)
            wxGetApp().mainframe->m_modern_tabbar->UpdateSliceButtonState(false);
    }

    this->sidebar->show_sliced_info_sizer(evt.success());
    if (evt.success())
    {
        s_print_statuses[s_multiple_beds.get_active_bed()] = PrintStatus::finished;
        if (wxGetApp().mainframe && wxGetApp().mainframe->m_modern_tabbar)
        {
            wxGetApp().mainframe->m_modern_tabbar->EnableTab(DSKY::ModernTabBar::TAB_PREVIEW, true);
            if (!auto_reslice)
                wxGetApp().mainframe->m_modern_tabbar->SelectTab(DSKY::ModernTabBar::TAB_PREVIEW);
            wxGetApp().mainframe->m_modern_tabbar->UpdateSliceButtonState(true);
        }

        // The user controls sidebar visibility manually. The sidebar is hidden in Preview
        // via set_current_panel() and restored when returning to the Prepare view if
        // is_collapsed is false.
    }

    // Reconcile warning notifications with the print state. A partial re-slice leaves cached
    // steps' warnings current without any step event to re-push them, while slice start closed
    // their toasts; one full refresh here restores them. Warnings the user dismissed stay
    // dismissed until their owning step re-runs and re-asserts them.
    if (this->background_process.fff_print() != nullptr)
    {
        PrintBase::SlicingStatus status(*this->background_process.fff_print(), -1);
        SlicingStatusEvent warn_evt(EVT_SLICING_UPDATE, 0, status);
        on_slicing_update(warn_evt);
    }

    // This updates the "Slice now", "Export G-code", "Arrange" buttons status.
    // Namely, it refreshes the "Out of print bed" property of all the ModelObjects, and it enables
    // the "Slice now" and "Export G-code" buttons based on their "out of bed" status.
    this->object_list_changed();

    // refresh preview
    if (view3D->is_dragging()) // updating scene now would interfere with the gizmo dragging
        delayed_scene_refresh = true;
    else
        this->update_fff_scene();

    if (evt.cancelled())
    {
        if (wxGetApp().get_mode() == comSimple)
            set_action_label(ActionButtonType::Reslice, "Slice now");
        show_action_buttons(true);
    }
    else
    {
        if (wxGetApp().get_mode() == comSimple)
        {
            show_action_buttons(false);
        }
        if (exporting_status != ExportingStatus::NOT_EXPORTING && !has_error)
        {
            notification_manager->stop_delayed_notifications_of_type(NotificationType::ExportOngoing);
            notification_manager->close_notification_of_type(NotificationType::ExportOngoing);
        }
        // If writing to removable drive was scheduled, show notification with eject button
        if (exporting_status == ExportingStatus::EXPORTING_TO_REMOVABLE && !has_error)
        {
            show_action_buttons(false);
            notification_manager->push_exporting_finished_notification(
                last_output_path, last_output_dir_path,
                // Don't offer the "Eject" button on ChromeOS, the Linux side has no control over it.
                platform_flavor() != PlatformFlavor::LinuxOnChromium);
            wxGetApp().removable_drive_manager()->set_exporting_finished(true);
        }
        else if (exporting_status == ExportingStatus::EXPORTING_TO_LOCAL && !has_error)
            notification_manager->push_exporting_finished_notification(last_output_path, last_output_dir_path, false);
    }
    exporting_status = ExportingStatus::NOT_EXPORTING;
}

void Plater::priv::on_layer_editing_toggled(bool enable)
{
    view3D->enable_layers_editing(enable);
    view3D->set_as_dirty();
}

void Plater::priv::on_action_add(SimpleEvent &)
{
    if (q != nullptr)
        q->add_model();
}

void Plater::priv::on_action_split_objects(SimpleEvent &)
{
    split_object();
}

void Plater::priv::on_action_split_volumes(SimpleEvent &)
{
    split_volume();
}

void Plater::priv::on_action_layersediting(SimpleEvent &)
{
    // A calibration's layers are its own
    if (q->calibration_refuses("layers_editing_toolbar"))
        return;
    const bool enable_layersediting = !view3D->is_layers_editing_enabled();
    view3D->enable_layers_editing(enable_layersediting);
    if (enable_layersediting)
        view3D->get_canvas3d()->reset_all_gizmos();
    notification_manager->set_move_from_overlay(view3D->is_layers_editing_enabled());
}

void Plater::priv::on_object_select(SimpleEvent &evt)
{
    if (auto obj_list = wxGetApp().obj_list())
        obj_list->update_selections();
    else
        return;
    selection_changed();
}

const GLVolume *Plater::priv::preview_shell_at(const Vec2d &logical_pos)
{
    GLCanvas3D *canvas3d = preview->get_canvas3d();
    if (canvas3d == nullptr)
        return nullptr;
    const GLVolumeCollection &shells = canvas3d->get_gcode_viewer().get_shells_volumes();
    if (shells.volumes.empty())
        return nullptr;

    // The canvas size is in physical pixels, the position in logical ones.
    const Size cnv_size = canvas3d->get_canvas_size();
    const Vec2d mouse = logical_pos * double(cnv_size.get_scale_factor());

    // The scene is projected into the camera viewport, which is narrower than the canvas while the Preview
    // reserves its strip. The viewport's origin is the canvas's bottom left.
    const std::array<int, 4> &viewport = camera.get_viewport();
    const double gl_y = double(cnv_size.get_height()) - mouse.y();
    const double ndc_x = (2.0 * (mouse.x() - viewport[0]) / viewport[2]) - 1.0;
    const double ndc_y = (2.0 * (gl_y - viewport[1]) / viewport[3]) - 1.0;
    // A position on the strip is outside the scene: no object is drawn there.
    if (std::abs(ndc_x) > 1.0 || std::abs(ndc_y) > 1.0)
        return nullptr;

    const Eigen::Matrix4d inv_vp =
        (camera.get_projection_matrix().matrix() * camera.get_view_matrix().matrix()).inverse();
    Vec4d near_w = inv_vp * Vec4d(ndc_x, ndc_y, -1.0, 1.0);
    Vec4d far_w = inv_vp * Vec4d(ndc_x, ndc_y, 1.0, 1.0);
    near_w /= near_w.w();
    far_w /= far_w.w();
    const Vec3d ray_origin = near_w.head<3>();
    const Vec3d ray_dir = (far_w.head<3>() - near_w.head<3>()).normalized();

    const GLVolume *best = nullptr;
    double best_t = std::numeric_limits<double>::max();
    for (const GLVolume *vol : shells.volumes)
    {
        if (vol == nullptr || vol->composite_id.volume_id < 0)
            continue;

        // Slab test against the bounding box.
        const BoundingBoxf3 &bb = vol->transformed_bounding_box();
        double tmin = -std::numeric_limits<double>::max();
        double tmax = std::numeric_limits<double>::max();
        bool miss = false;
        for (int a = 0; a < 3 && !miss; ++a)
        {
            if (std::abs(ray_dir[a]) < 1e-12)
                miss = ray_origin[a] < bb.min[a] || ray_origin[a] > bb.max[a];
            else
            {
                double t1 = (bb.min[a] - ray_origin[a]) / ray_dir[a];
                double t2 = (bb.max[a] - ray_origin[a]) / ray_dir[a];
                if (t1 > t2)
                    std::swap(t1, t2);
                tmin = std::max(tmin, t1);
                tmax = std::min(tmax, t2);
            }
        }
        if (miss || tmin > tmax || tmax < 0.0)
            continue;

        // Bounding boxes of neighbouring objects overlap on screen, so the mesh decides where the volume has one.
        double t = tmin;
        if (vol->mesh_raycaster != nullptr)
        {
            const Transform3d world = vol->world_matrix();
            Vec3f hit;
            Vec3f normal;
            if (!vol->mesh_raycaster->closest_hit(mouse, world, camera, hit, normal))
                continue;
            t = (world * hit.cast<double>() - ray_origin).dot(ray_dir);
        }

        if (t < best_t)
        {
            best_t = t;
            best = vol;
        }
    }
    return best;
}

void Plater::priv::on_preview_left_click(RBtnEvent &evt)
{
    const bool shift = evt.data.second;
    const GLVolume *shell = preview_shell_at(evt.data.first);

    // The object list and the Preview's bounding box both follow the Prepare canvas's selection.
    GLCanvas3D *canvas = view3D->get_canvas3d();
    Selection &selection = canvas->get_selection();

    if (shell == nullptr)
    {
        // A click beside every object deselects, unless Shift is building a selection.
        if (shift || selection.is_empty())
            return;
        selection.remove_all();
    }
    else
    {
        const int object_idx = shell->composite_id.object_id;
        const int instance_idx = shell->composite_id.instance_id;
        if (object_idx < 0 || object_idx >= int(model.objects.size()) || instance_idx < 0 ||
            instance_idx >= int(model.objects[object_idx]->instances.size()))
            return;

        const Selection::ObjectIdxsToInstanceIdxsMap &content = selection.get_content();
        const auto it = content.find(object_idx);
        const bool already_selected = it != content.end() && it->second.count(instance_idx) > 0;
        if (already_selected && shift)
            selection.remove_instance(object_idx, instance_idx);
        else
            selection.add_instance(object_idx, instance_idx, !shift);
    }

    preview_selection_changed();
}

void Plater::priv::on_preview_rectangle_select(const Vec2d &corner_min, const Vec2d &corner_max, bool deselect)
{
    GLCanvas3D *preview_canvas = preview->get_canvas3d();
    if (preview_canvas == nullptr)
        return;

    std::set<std::pair<int, int>> hits;
    auto add_hit = [this, &hits](const GLVolume &shell)
    {
        const int object_idx = shell.composite_id.object_id;
        const int instance_idx = shell.composite_id.instance_id;
        if (object_idx >= 0 && object_idx < int(model.objects.size()) && instance_idx >= 0 &&
            instance_idx < int(model.objects[object_idx]->instances.size()))
            hits.emplace(object_idx, instance_idx);
    };

    // The shells project into canvas pixels, the corners are logical ones.
    const double scale = double(preview_canvas->get_canvas_size().get_scale_factor());
    const Vec2d rect_min = corner_min * scale;
    const Vec2d rect_max = corner_max * scale;

    // A shell is inside when a point of its convex hull, or of its bounding box when it has no hull, projects
    // into the rectangle.
    for (const GLVolume *shell : preview_canvas->get_gcode_viewer().get_shells_volumes().volumes)
    {
        if (shell == nullptr || shell->composite_id.volume_id < 0 || shell->is_wipe_tower())
            continue;
        std::vector<Vec3d> points;
        const TriangleMesh *hull = shell->convex_hull();
        if (hull != nullptr && !hull->its.vertices.empty())
        {
            const Transform3d world_matrix = shell->world_matrix();
            points.reserve(hull->its.vertices.size());
            for (const Vec3f &v : hull->its.vertices)
                points.emplace_back(world_matrix * v.cast<double>());
        }
        else
        {
            const BoundingBoxf3 &bb = shell->transformed_bounding_box();
            for (int c = 0; c < 8; ++c)
                points.emplace_back((c & 1) ? bb.max.x() : bb.min.x(), (c & 2) ? bb.max.y() : bb.min.y(),
                                    (c & 4) ? bb.max.z() : bb.min.z());
        }
        for (const Point &p : CameraUtils::project(camera, points))
        {
            if (double(p.x()) >= rect_min.x() && double(p.x()) <= rect_max.x() && double(p.y()) >= rect_min.y() &&
                double(p.y()) <= rect_max.y())
            {
                add_hit(*shell);
                break;
            }
        }
    }

    // A rectangle drawn inside one object's silhouette holds none of its hull points: the shell under its center
    // or a corner counts too.
    const Vec2d samples[5] = {0.5 * (corner_min + corner_max), corner_min, corner_max,
                              Vec2d(corner_min.x(), corner_max.y()), Vec2d(corner_max.x(), corner_min.y())};
    for (const Vec2d &sample : samples)
        if (const GLVolume *shell = preview_shell_at(sample); shell != nullptr && !shell->is_wipe_tower())
            add_hit(*shell);

    Selection &selection = view3D->get_canvas3d()->get_selection();
    if (deselect)
    {
        for (const auto &[object_idx, instance_idx] : hits)
            selection.remove_instance(object_idx, instance_idx);
    }
    else
    {
        if (!wxGetKeyState(WXK_CONTROL))
            selection.remove_all();
        for (const auto &[object_idx, instance_idx] : hits)
            selection.add_instance(object_idx, instance_idx, false);
    }

    preview_selection_changed();
}

void Plater::priv::preview_selection_changed()
{
    view3D->get_canvas3d()->update_gizmos_on_off_state();
    if (auto obj_list = wxGetApp().obj_list())
        obj_list->update_selections();
    selection_changed();
    preview->set_as_dirty();
}

void Plater::priv::add_export_gcode_entry(const std::shared_ptr<CustomMenu> &menu, bool prepend)
{
    ModernTabBar *tabbar = (wxGetApp().is_editor() && wxGetApp().mainframe) ? wxGetApp().mainframe->m_modern_tabbar
                                                                            : nullptr;
    if (menu == nullptr || tabbar == nullptr || !tabbar->HasSlicedObject())
        return;

    const bool can_send = tabbar->CanSendToPrinter();
    const bool can_script = tabbar->CanExportToScript();
    if (!can_send && !can_script)
    {
        // Save to disk is the only destination, so invoke it directly.
        int exportId = wxNewId();
        if (prepend)
            menu->Prepend(exportId, _L("Export G-code"), *get_bmp_bundle("export_gcode"));
        else
            menu->Append(exportId, _L("Export G-code"), *get_bmp_bundle("export_gcode"));
        menu->SetCallback(exportId, [this]() { q->export_gcode(false); });
    }
    else
    {
        // Multiple destinations, so mirror the slice-button dropdown as a submenu.
        auto exportSub = std::shared_ptr<CustomMenu>(new CustomMenu());
        int saveId = wxNewId();
        exportSub->Append(saveId, _L("Save locally"), *get_bmp_bundle("save"));
        exportSub->SetCallback(saveId, [this]() { q->export_gcode(false); });
        if (can_send)
        {
            int sendId = wxNewId();
            exportSub->Append(sendId, _L("Send to printer"), *get_bmp_bundle("export_gcode"));
            exportSub->SetCallback(sendId, [this]() { q->send_gcode(); });
        }
        if (can_script)
        {
            int scriptId = wxNewId();
            exportSub->Append(scriptId, _L("Export to Script"), *get_bmp_bundle("cog"));
            exportSub->SetCallback(scriptId, [this]() { q->export_to_script(); });
        }
        if (prepend)
            menu->PrependSubMenu(exportSub, _L("Export G-code"), *get_bmp_bundle("export_gcode"));
        else
            menu->AppendSubMenu(exportSub, _L("Export G-code"), *get_bmp_bundle("export_gcode"));
    }
}

void Plater::priv::prepend_slice_or_export_entry(const std::shared_ptr<CustomMenu> &menu, bool factory_has_items)
{
    ModernTabBar *tabbar = (wxGetApp().is_editor() && wxGetApp().mainframe) ? wxGetApp().mainframe->m_modern_tabbar
                                                                            : nullptr;
    if (menu == nullptr || tabbar == nullptr)
        return;

    const bool sliced = tabbar->HasSlicedObject();
    if (!sliced && !tabbar->IsSliceButtonEnabled())
        return; // nothing to export and nothing to slice (e.g. empty platter)

    // Divider first so the action lands on top; only when there are factory items below it.
    if (factory_has_items)
        menu->PrependSeparator();

    if (sliced)
    {
        // Export G-code, then the Preview nav item on top (mirrors the Prepare item in Preview).
        add_export_gcode_entry(menu, /*prepend=*/true);
        int previewId = wxNewId();
        menu->Prepend(previewId, _L("Show Preview"), *get_bmp_bundle("switch_presets"));
        menu->SetCallback(previewId,
                          []()
                          {
                              if (wxGetApp().mainframe && wxGetApp().mainframe->m_modern_tabbar)
                                  wxGetApp().mainframe->m_modern_tabbar->SelectTab(ModernTabBar::TAB_PREVIEW);
                          });
    }
    else
    {
        int sliceId = wxNewId();
        menu->Prepend(sliceId, _L("Slice Platter"), *get_bmp_bundle("re_slice"));
        menu->SetCallback(sliceId,
                          []()
                          {
                              if (wxGetApp().mainframe && wxGetApp().mainframe->m_modern_tabbar)
                                  wxGetApp().mainframe->m_modern_tabbar->TriggerSlice();
                          });
    }
}

void Plater::priv::on_right_click(RBtnEvent &evt)
{
    int obj_idx = get_selected_object_idx();

    wxMenu *menu = nullptr;

    if (obj_idx == -1)
    { // no one or several object are selected
        if (evt.data.second)
        {                                    // right button was clicked on empty space
            if (!get_selection().is_empty()) // several objects are selected in 3DScene
                return;
            if (s_multiple_beds.get_last_hovered_bed() != -1)
                menu = menus.default_menu();
        }
        else
            menu = menus.multi_selection_menu();
    }
    else
    {
        // If in 3DScene is(are) selected volume(s), but right button was clicked on empty space
        if (evt.data.second)
            return;

        // Each context menu respects to the selected item in ObjectList,
        // so this selection should be updated before menu creation
        wxGetApp().obj_list()->update_selections();

        const Selection &selection = get_selection();
        // show "Object menu" for each one or several FullInstance instead of FullObject
        const bool is_some_full_instances = selection.is_single_full_instance() || selection.is_single_full_object() ||
                                            selection.is_multiple_full_instance();
        const bool is_part = selection.is_single_volume_or_modifier() && !selection.is_any_connector();
        if (is_some_full_instances)
            menu = menus.object_menu();
        else if (is_part)
        {
            const GLVolume *gl_volume = selection.get_first_volume();
            const ModelVolume *model_volume = get_model_volume(*gl_volume, selection.get_model()->objects);
            menu = (model_volume != nullptr && model_volume->is_text())  ? menus.text_part_menu()
                   : (model_volume != nullptr && model_volume->is_svg()) ? menus.svg_part_menu()
                                                                         : menus.part_menu();
        }
        else
            menu = menus.multi_selection_menu();
    }

    if (q != nullptr && menu)
    {
        Vec2d mouse_position = evt.data.first;
        GLCanvas3D &canvas = *q->canvas3D();
        wxPoint position(static_cast<int>(mouse_position.x()), static_cast<int>(mouse_position.y()));
        canvas.apply_retina_scale(mouse_position);
        canvas.set_popup_menu_position(mouse_position);

        // Use CustomMenu for consistent theming
        auto customMenu = CustomMenu::FromWxMenu(menu, canvas.get_wxglcanvas());
        if (customMenu)
        {
            // Top action above a divider: Export G-code once sliced, else Slice Platter.
            prepend_slice_or_export_entry(customMenu, menu->GetMenuItemCount() > 0);

            // Capture Plater pointer for dismiss callback (safer than capturing canvas reference)
            Plater *plater = q;
            customMenu->SetDismissCallback(
                [plater]()
                {
                    if (plater && plater->canvas3D())
                        plater->canvas3D()->clear_popup_menu_position();
                });
            customMenu->KeepAliveUntilDismissed(customMenu);
            if (!customMenu->GetParent())
                customMenu->Create(canvas.get_wxglcanvas());
            wxPoint screenPos = canvas.get_wxglcanvas()->ClientToScreen(position);
            customMenu->ShowAt(screenPos, canvas.get_wxglcanvas());
        }
        else
        {
#ifdef __linux__
            // Native PopupMenu on Linux/GTK has issues when an explicit position is specified,
            // so fall back to default positioning (near the mouse cursor) for the native path.
            position = wxDefaultPosition;
#endif
            // Fallback to native menu
            canvas.get_wxglcanvas()->PopupMenu(menu, position);
            canvas.clear_popup_menu_position();
        }
    }
}

void Plater::priv::on_update_geometry(Vec3dsEvent<2> &)
{
    // No-op.
}

void Plater::priv::on_3dcanvas_mouse_dragging_started(SimpleEvent &) {}

// Update the scene from the background processing,
// if the update message was received during mouse manipulation.
void Plater::priv::on_3dcanvas_mouse_dragging_finished(SimpleEvent &)
{
    if (delayed_scene_refresh)
    {
        delayed_scene_refresh = false;
        update_fff_scene();
    }
}

void Plater::priv::generate_thumbnail(ThumbnailData &data, unsigned int w, unsigned int h,
                                      const ThumbnailsParams &thumbnail_params, Camera::EType camera_type)
{
    view3D->get_canvas3d()->render_thumbnail(data, w, h, thumbnail_params, camera_type);
}

ThumbnailsList Plater::priv::generate_thumbnails(const ThumbnailsParams &params, Camera::EType camera_type)
{
    s_multiple_beds.set_thumbnail_bed_idx(s_multiple_beds.get_active_bed());
    ScopeGuard guard([]() { s_multiple_beds.set_thumbnail_bed_idx(-1); });
    ThumbnailsList thumbnails;
    for (const Vec2d &size : params.sizes)
    {
        thumbnails.push_back(ThumbnailData());
        Point isize(size); // round to ints
        generate_thumbnail(thumbnails.back(), isize.x(), isize.y(), params, camera_type);
        if (!thumbnails.back().is_valid())
            thumbnails.pop_back();
    }
    return thumbnails;
}

wxString Plater::priv::get_project_filename(const wxString &extension) const
{
    return m_project_filename.empty() ? "" : m_project_filename + extension;
}

void Plater::priv::set_project_filename(const wxString &filename, bool add_to_recent)
{
    boost::filesystem::path full_path = into_path(filename);
    boost::filesystem::path ext = full_path.extension();
    if (boost::iequals(ext.string(), ".amf"))
    {
        // Remove the first extension.
        full_path.replace_extension("");
        // It may be ".zip.amf".
        if (boost::iequals(full_path.extension().string(), ".zip"))
            // Remove the 2nd extension.
            full_path.replace_extension("");
    }
    else
    {
        // Remove just one extension.
        full_path.replace_extension("");
    }

    m_project_filename = from_path(full_path);
    wxGetApp().mainframe->update_title();

    const fs::path temp_path = wxStandardPaths::Get().GetTempDir().utf8_str().data();
    bool in_temp = (temp_path == full_path.parent_path().make_preferred());

    if (add_to_recent && !filename.empty() && !in_temp)
        wxGetApp().mainframe->add_to_recent_projects(filename);
}

void Plater::priv::init_notification_manager()
{
    if (!notification_manager)
        return;
    notification_manager->init();

    auto cancel_callback = [this]()
    {
        if (this->background_process.idle())
            return false;
        crash::note_action(crash::Action::Cancel);
        this->background_process.stop();
        return true;
    };
    notification_manager->init_slicing_progress_notification(cancel_callback);
    notification_manager->set_fff(true);
    notification_manager->init_progress_indicator();
}

void Plater::priv::set_current_canvas_as_dirty()
{
    if (current_panel == view3D)
        view3D->set_as_dirty();
    else if (current_panel == preview)
        preview->set_as_dirty();
}

GLCanvas3D *Plater::priv::get_current_canvas3D()
{
    return (current_panel == view3D) ? view3D->get_canvas3d()
                                     : ((current_panel == preview) ? preview->get_canvas3d() : nullptr);
}

void Plater::priv::render_sliders(GLCanvas3D &canvas)
{
    if (current_panel == preview)
        preview->render_sliders(canvas);
}

void Plater::priv::unbind_canvas_event_handlers()
{
    if (view3D != nullptr)
        view3D->get_canvas3d()->unbind_event_handlers();

    if (preview != nullptr)
        preview->get_canvas3d()->unbind_event_handlers();
}

void Plater::priv::reset_canvas_volumes()
{
    if (view3D != nullptr)
        view3D->get_canvas3d()->reset_volumes();

    if (preview != nullptr)
        preview->get_canvas3d()->reset_volumes();
}

bool Plater::priv::init_view_toolbar()
{
    //if (wxGetApp().is_gcode_viewer())
    //    return true;

    if (view_toolbar.get_items_count() > 0)
        // already initialized
        return true;

    BackgroundTexture::Metadata background_data;
    background_data.filename = "toolbar_background.png";
    background_data.left = 16;
    background_data.top = 16;
    background_data.right = 16;
    background_data.bottom = 16;

    if (!view_toolbar.init(background_data))
        return false;

    // The view toolbar needs to be explicitly set as vertical for right-side placement
    view_toolbar.set_layout_type(GLToolbar::Layout::Vertical);
    view_toolbar.set_horizontal_orientation(GLToolbar::Layout::HO_Center);
    view_toolbar.set_vertical_orientation(GLToolbar::Layout::VO_Bottom);
    // Force layout recalculation by getting dimensions
    view_toolbar.get_width();
    view_toolbar.get_height();
    //view_toolbar.set_border(5.0f);
    //view_toolbar.set_gap_size(1.0f);

    GLToolbarItem::Data item;

    unsigned int sprite_id = 0;

    item.name = "3D";
    item.icon_filename = "editor.svg";
    item.tooltip = _u8L("3D editor view") + " [" + DSKY::shortkey_ctrl_prefix() + "5]";
    item.sprite_id = sprite_id++;
    item.left.action_callback = [this]()
    {
        if (this->q != nullptr)
            wxPostEvent(this->q, SimpleEvent(EVT_GLVIEWTOOLBAR_3D));
    };
    if (!view_toolbar.add_item(item))
        return false;

    item.name = "Preview";
    item.icon_filename = "preview.svg";
    item.tooltip = _u8L("Preview") + " [" + DSKY::shortkey_ctrl_prefix() + "6]";
    item.sprite_id = sprite_id++;
    item.left.action_callback = [this]()
    {
        if (this->q != nullptr)
            wxPostEvent(this->q, SimpleEvent(EVT_GLVIEWTOOLBAR_PREVIEW));
    };
    if (!view_toolbar.add_item(item))
        return false;

    if (!view_toolbar.generate_icons_texture())
        return false;

    view_toolbar.select_item("3D");
    if (wxGetApp().is_editor())
        view_toolbar.set_enabled(true);

    return true;
}

bool Plater::priv::init_collapse_toolbar()
{
    //if (wxGetApp().is_gcode_viewer())
    //    return true;

    if (collapse_toolbar.get_items_count() > 0)
        // already initialized
        return true;

    BackgroundTexture::Metadata background_data;
    background_data.filename = "toolbar_background.png";
    background_data.left = 16;
    background_data.top = 16;
    background_data.right = 16;
    background_data.bottom = 16;

    if (!collapse_toolbar.init(background_data))
        return false;

    collapse_toolbar.set_layout_type(GLToolbar::Layout::Vertical);
    collapse_toolbar.set_horizontal_orientation(GLToolbar::Layout::HO_Right);
    collapse_toolbar.set_vertical_orientation(GLToolbar::Layout::VO_Top);
    //collapse_toolbar.set_border(5.0f);
    //collapse_toolbar.set_separator_size(5);
    //collapse_toolbar.set_gap_size(2);

    GLToolbarItem::Data item;

    item.name = "collapse_sidebar";
    item.icon_filename = "collapse.svg";
    item.sprite_id = 0;
    item.left.action_callback = []()
    {
        wxGetApp().plater()->collapse_sidebar(!wxGetApp().plater()->is_sidebar_collapsed());
    };

    if (!collapse_toolbar.add_item(item))
        return false;

    if (!collapse_toolbar.generate_icons_texture())
        return false;

    // Now "collapse" sidebar to current state. This is done so the tooltip
    // is updated before the toolbar is first used.
    if (wxGetApp().is_editor())
        wxGetApp().plater()->collapse_sidebar(wxGetApp().plater()->is_sidebar_collapsed());
    return true;
}

void Plater::priv::set_preview_layers_slider_values_range(int bottom, int top)
{
    preview->set_layers_slider_values_range(bottom, top);
}

void Plater::priv::update_preview_moves_slider(std::optional<int> visible_range_min,
                                               std::optional<int> visible_range_max)
{
    preview->update_moves_slider(visible_range_min, visible_range_max);
}

void Plater::priv::enable_preview_moves_slider(bool enable)
{
    preview->enable_moves_slider(enable);
}

void Plater::priv::reset_gcode_toolpaths()
{
    preview->get_canvas3d()->reset_gcode_toolpaths();
}

bool Plater::priv::can_set_instance_to_object() const
{
    const int obj_idx = get_selected_object_idx();
    return 0 <= obj_idx && obj_idx < (int) model.objects.size() && model.objects[obj_idx]->instances.size() > 1;
}

bool Plater::priv::can_split(bool to_objects) const
{
    return sidebar->obj_list()->is_splittable(to_objects);
}

bool Plater::priv::can_scale_to_print_volume() const
{
    const BuildVolume::Type type = this->bed.build_volume().type();
    return !sidebar->obj_list()->has_selected_cut_object() && !view3D->get_canvas3d()->get_selection().is_empty() &&
           (type == BuildVolume::Type::Rectangle || type == BuildVolume::Type::Circle);
}

bool Plater::priv::layers_height_allowed() const
{
    int obj_idx = get_selected_object_idx();
    return 0 <= obj_idx && obj_idx < (int) model.objects.size() &&
           model.objects[obj_idx]->max_z() > SINKING_Z_THRESHOLD && config->opt_bool("variable_layer_height") &&
           view3D->is_layers_editing_allowed();
}

bool Plater::priv::can_mirror() const
{
    return !sidebar->obj_list()->has_selected_cut_object();
}

bool Plater::priv::can_replace_with_stl() const
{
    return !sidebar->obj_list()->has_selected_cut_object() && get_selection().get_volume_idxs().size() == 1;
}

bool Plater::priv::can_reload_from_disk() const
{
    if (sidebar->obj_list()->has_selected_cut_object())
        return false;

    // collect selected reloadable ModelVolumes
    std::vector<std::pair<int, int>> selected_volumes = reloadable_volumes(model, get_selection());
    // nothing to reload, return
    if (selected_volumes.empty())
        return false;

    std::sort(selected_volumes.begin(), selected_volumes.end(),
              [](const std::pair<int, int> &v1, const std::pair<int, int> &v2)
              { return (v1.first < v2.first) || (v1.first == v2.first && v1.second < v2.second); });
    selected_volumes.erase(std::unique(selected_volumes.begin(), selected_volumes.end(),
                                       [](const std::pair<int, int> &v1, const std::pair<int, int> &v2)
                                       { return (v1.first == v2.first) && (v1.second == v2.second); }),
                           selected_volumes.end());

    // collects paths of files to load
    std::vector<fs::path> paths;
    for (auto [obj_idx, vol_idx] : selected_volumes)
    {
        paths.push_back(model.objects[obj_idx]->volumes[vol_idx]->source.input_file);
    }

    std::sort(paths.begin(), paths.end());
    paths.erase(std::unique(paths.begin(), paths.end()), paths.end());

    return !paths.empty();
}

void Plater::priv::set_bed_shape(const Pointfs &shape, const double max_print_height, const std::string &custom_texture,
                                 const std::string &custom_model, bool force_as_custom)
{
    bool new_shape = bed.set_shape(shape, max_print_height, custom_texture, custom_model, force_as_custom);
    if (new_shape)
    {
        if (view3D)
            view3D->bed_shape_changed();
        if (preview)
            preview->bed_shape_changed();
    }
}

bool Plater::priv::can_delete() const
{
    return !get_selection().is_empty() && !get_selection().is_wipe_tower() && !sidebar->obj_list()->is_editing();
}

bool Plater::priv::can_delete_all() const
{
    return !model.objects.empty() && !sidebar->obj_list()->is_editing();
}

bool Plater::priv::can_fix_through_winsdk() const
{
    std::vector<int> obj_idxs, vol_idxs;
    sidebar->obj_list()->get_selection_indexes(obj_idxs, vol_idxs);

#if FIX_THROUGH_WINSDK_ALWAYS
    // Fixing always.
    return !obj_idxs.empty() || !vol_idxs.empty();
#else  // FIX_THROUGH_WINSDK_ALWAYS
    // Fixing only if the model is not manifold.
    if (vol_idxs.empty())
    {
        for (auto obj_idx : obj_idxs)
            if (get_repaired_errors_count(model.objects[obj_idx]) > 0)
                return true;
        return false;
    }

    int obj_idx = obj_idxs.front();
    for (auto vol_idx : vol_idxs)
        if (get_repaired_errors_count(model.objects[obj_idx], vol_idx) > 0)
            return true;
    return false;
#endif // FIX_THROUGH_WINSDK_ALWAYS
}

bool Plater::priv::can_simplify() const
{
    const int obj_idx = get_selected_object_idx();
    // is object for simplification selected
    // cut object can't be simplify
    if (obj_idx < 0 || model.objects[obj_idx]->is_cut())
        return false;

    // is already opened?
    if (q->canvas3D()->get_gizmos_manager().get_current_type() == GLGizmosManager::EType::Simplify)
        return false;
    return true;
}

bool Plater::priv::can_increase_instances() const
{
    if (!m_worker.is_idle() || q->canvas3D()->get_gizmos_manager().is_in_editing_mode())
        return false;

    // Disallow arrange and add instance when emboss gizmo is opend
    // Prevent strobo effect during editing emboss parameters.
    if (q->canvas3D()->get_gizmos_manager().get_current_type() == GLGizmosManager::Emboss)
        return false;

    const auto obj_idxs = get_selection().get_object_idxs();
    return !obj_idxs.empty() && !get_selection().is_wipe_tower() && !sidebar->obj_list()->has_selected_cut_object();
}

bool Plater::priv::can_decrease_instances(int obj_idx /*= -1*/) const
{
    if (!m_worker.is_idle() || q->canvas3D()->get_gizmos_manager().is_in_editing_mode())
        return false;

    if (obj_idx < 0)
        obj_idx = get_selected_object_idx();

    if (obj_idx < 0)
    {
        if (const auto obj_ids = get_selection().get_object_idxs(); !obj_ids.empty())
            for (const size_t obj_id : obj_ids)
                if (can_decrease_instances(obj_id))
                    return true;
        return false;
    }

    return obj_idx < (int) model.objects.size() && (model.objects[obj_idx]->instances.size() > 1) &&
           !sidebar->obj_list()->has_selected_cut_object();
}

bool Plater::priv::can_split_to_objects() const
{
    return q->can_split(true);
}

bool Plater::priv::can_split_to_volumes() const
{
    return q->can_split(false);
}

bool Plater::priv::can_arrange() const
{
    if (model.objects.empty() || !m_worker.is_idle())
        return false;
    // An open calibration test with no bands cannot be built, so Arrange has no places to put its objects at
    if (const Luminary::CalibrationPtr &calibration = model.calibration();
        calibration != nullptr && calibration->resolved().bands.empty())
        return false;
    return q->canvas3D()->get_gizmos_manager().get_current_type() == GLGizmosManager::Undefined;
}

bool Plater::priv::can_layers_editing() const
{
    return layers_height_allowed();
}

bool Plater::priv::can_show_upload_to_connect() const
{
    return false;
}

void Plater::priv::show_action_buttons(const bool ready_to_slice_) const
{
    // Cache this value, so that the callbacks from the RemovableDriveManager may repeat that value when calling show_action_buttons().
    this->ready_to_slice = ready_to_slice_;

    wxWindowUpdateLocker noUpdater(sidebar);

    DynamicPrintConfig *selected_printer_config =
        wxGetApp().preset_bundle->physical_printers.get_selected_printer_config();
    const auto print_host_opt = selected_printer_config
                                    ? selected_printer_config->option<ConfigOptionString>("print_host")
                                    : nullptr;
    const bool send_gcode_shown = print_host_opt != nullptr && !print_host_opt->value.empty();
    const bool connect_gcode_shown = print_host_opt == nullptr && can_show_upload_to_connect();
    {
        RemovableDriveManager::RemovableDrivesStatus removable_media_status;
        if (!ready_to_slice)
            removable_media_status = wxGetApp().removable_drive_manager()->status();
        // Every call runs, since each one shows or hides its own button
        bool updated{sidebar->show_reslice(ready_to_slice)};
        updated = sidebar->show_export(!ready_to_slice) || updated;
        updated = sidebar->show_send(send_gcode_shown && !ready_to_slice) || updated;
        updated = sidebar->show_connect(connect_gcode_shown && !ready_to_slice) || updated;
        updated = sidebar->show_export_removable(!ready_to_slice && removable_media_status.has_removable_drives) ||
                  updated;
        if (updated)
            sidebar->Layout();
    }

    if (wxGetApp().mainframe && wxGetApp().mainframe->m_modern_tabbar)
    {
        wxGetApp().mainframe->m_modern_tabbar->RefreshPrinterConnectionState();
        wxGetApp().mainframe->m_modern_tabbar->RefreshExportScriptState();
    }
}

void Plater::priv::show_autoslicing_action_buttons() const
{
    if (!s_multiple_beds.is_autoslicing())
    {
        return;
    }

    DynamicPrintConfig *selected_printer_config =
        wxGetApp().preset_bundle->physical_printers.get_selected_printer_config();
    const auto print_host_opt = selected_printer_config
                                    ? selected_printer_config->option<ConfigOptionString>("print_host")
                                    : nullptr;
    const bool connect_gcode_shown = print_host_opt == nullptr && can_show_upload_to_connect();

    RemovableDriveManager::RemovableDrivesStatus removable_media_status = wxGetApp().removable_drive_manager()->status();

    bool updated{sidebar->show_export_all(true)};
    updated = sidebar->show_connect_all(connect_gcode_shown) || updated;
    updated = sidebar->show_export_removable_all(removable_media_status.has_removable_drives) || updated;
    if (updated)
    {
        sidebar->Layout();
    }

    bool all_finished{true};
    for (int bed_index{}; bed_index < s_multiple_beds.get_number_of_beds(); ++bed_index)
    {
        const std::unique_ptr<Print> &print{this->fff_prints[bed_index]};
        if (!print->finished() && is_sliceable(s_print_statuses[bed_index]))
        {
            all_finished = false;
            break;
        }
    }

    sidebar->enable_bulk_buttons(all_finished);
}

void Plater::priv::enter_gizmos_stack()
{
    assert(m_undo_redo_stack_active == &m_undo_redo_stack_main);
    if (m_undo_redo_stack_active == &m_undo_redo_stack_main)
    {
        m_undo_redo_stack_active = &m_undo_redo_stack_gizmos;
        assert(m_undo_redo_stack_active->empty());
        // Take the initial snapshot of the gizmos.
        // Not localized on purpose, the text will never be shown to the user.
        this->take_snapshot(std::string("Gizmos-Initial"));
    }
}

void Plater::priv::leave_gizmos_stack()
{
    assert(m_undo_redo_stack_active == &m_undo_redo_stack_gizmos);
    if (m_undo_redo_stack_active == &m_undo_redo_stack_gizmos)
    {
        assert(!m_undo_redo_stack_active->empty());
        m_undo_redo_stack_active->clear();
        m_undo_redo_stack_active = &m_undo_redo_stack_main;
    }
}

int Plater::priv::get_active_snapshot_index()
{
    const size_t active_snapshot_time = this->undo_redo_stack().active_snapshot_time();
    const std::vector<UndoRedo::Snapshot> &ss_stack = this->undo_redo_stack().snapshots();
    const auto it = std::lower_bound(ss_stack.begin(), ss_stack.end(), UndoRedo::Snapshot(active_snapshot_time));
    return it - ss_stack.begin();
}

// Workflow actions in progress (Plater::CrashActionNote): the snapshots they take are not noted as other edits
static int s_crash_action_depth = 0;

Plater::CrashActionNote::CrashActionNote(crash::Action action, bool note)
{
    if (note && s_crash_action_depth == 0)
        crash::note_action(action);
    ++s_crash_action_depth;
}

Plater::CrashActionNote::~CrashActionNote()
{
    --s_crash_action_depth;
}

void Plater::priv::take_snapshot(const std::string &snapshot_name, const UndoRedo::SnapshotType snapshot_type)
{
    if (m_prevent_snapshots > 0)
        return;
    assert(m_prevent_snapshots >= 0);
    // A snapshot no workflow action notes is an other edit in the crash report's user actions
    if (s_crash_action_depth == 0)
        crash::note_action(crash::Action::EditOther);
    UndoRedo::SnapshotData snapshot_data;
    snapshot_data.snapshot_type = snapshot_type;
    if (this->view3D->is_layers_editing_enabled())
        snapshot_data.flags |= UndoRedo::SnapshotData::VARIABLE_LAYER_EDITING_ACTIVE;
    if (this->sidebar->obj_list()->is_selected(itLayer))
    {
        snapshot_data.flags |= UndoRedo::SnapshotData::SELECTED_LAYER_ON_SIDEBAR;
        snapshot_data.layer_range_idx = this->sidebar->obj_list()->get_selected_layers_range_idx();
    }
    else if (this->sidebar->obj_list()->is_selected(itLayerRoot))
        snapshot_data.flags |= UndoRedo::SnapshotData::SELECTED_LAYERROOT_ON_SIDEBAR;

    const GLGizmosManager &gizmos = view3D->get_canvas3d()->get_gizmos_manager();

    // With a calibration open a project separator always clears the stack, so that no snapshot of the test's objects
    // can be reached by an undo once the test ends
    if (snapshot_type == UndoRedo::SnapshotType::ProjectSeparator &&
        (get_config_bool("clear_undo_redo_stack_on_new_project") || model.calibration() != nullptr))
        this->undo_redo_stack().clear();
    this->undo_redo_stack().take_snapshot(snapshot_name, model, view3D->get_canvas3d()->get_selection(), gizmos,
                                          snapshot_data);
    if (snapshot_type == UndoRedo::SnapshotType::LeavingGizmoWithAction)
    {
        // Filter all but the last UndoRedo::SnapshotType::GizmoAction in a row between the last UndoRedo::SnapshotType::EnteringGizmo and UndoRedo::SnapshotType::LeavingGizmoWithAction.
        // The remaining snapshot will be renamed to a more generic name,
        // depending on what gizmo is being left.
        assert(gizmos.get_current() != nullptr);
        std::string new_name = gizmos.get_current()->get_action_snapshot_name();
        this->undo_redo_stack().reduce_noisy_snapshots(new_name);
    }
    else if (snapshot_type == UndoRedo::SnapshotType::ProjectSeparator)
    {
        // Reset the "dirty project" flag.
        m_undo_redo_stack_main.mark_current_as_saved();
    }
    this->undo_redo_stack().release_least_recently_used();

    dirty_state.update_from_undo_redo_stack(m_undo_redo_stack_main.project_modified());

    BOOST_LOG_TRIVIAL(info) << "Undo / Redo snapshot taken: " << snapshot_name << ", Undo / Redo stack memory: "
                            << Luminary::format_memsize_MB(this->undo_redo_stack().memsize()) << log_memory_info();
}

void Plater::priv::undo()
{
    Plater::CrashActionNote crash_note(crash::Action::Undo);
    const std::vector<UndoRedo::Snapshot> &snapshots = this->undo_redo_stack().snapshots();
    auto it_current = std::lower_bound(snapshots.begin(), snapshots.end(),
                                       UndoRedo::Snapshot(this->undo_redo_stack().active_snapshot_time()));
    // At the first snapshot there is nothing to undo (a caller that did not ask can_undo); stepping
    // before it would read outside the snapshot list
    if (it_current == snapshots.begin())
    {
        DBG_COUNT_LOAD("UNDO_AT_FIRST_SNAPSHOT");
        return;
    }
    if (--it_current != snapshots.begin())
        this->undo_redo_to(it_current);
}

void Plater::priv::redo()
{
    Plater::CrashActionNote crash_note(crash::Action::Redo);
    const std::vector<UndoRedo::Snapshot> &snapshots = this->undo_redo_stack().snapshots();
    auto it_current = std::lower_bound(snapshots.begin(), snapshots.end(),
                                       UndoRedo::Snapshot(this->undo_redo_stack().active_snapshot_time()));
    if (++it_current != snapshots.end())
        this->undo_redo_to(it_current);
}

void Plater::priv::undo_redo_to(size_t time_to_load)
{
    const std::vector<UndoRedo::Snapshot> &snapshots = this->undo_redo_stack().snapshots();
    auto it_current = std::lower_bound(snapshots.begin(), snapshots.end(), UndoRedo::Snapshot(time_to_load));
    assert(it_current != snapshots.end());
    this->undo_redo_to(it_current);
}

void Plater::priv::undo_redo_to(std::vector<UndoRedo::Snapshot>::const_iterator it_snapshot)
{
    // With a calibration open no undo or redo runs while the plate cannot be rebuilt
    if (model.calibration() != nullptr)
        if (const char *clause = calibration_hold_clause())
        {
            note_calibration_action_held("undo", clause);
            return;
        }
    // Make sure that no updating function calls take_snapshot until we are done.
    SuppressSnapshots snapshot_supressor(q);

    bool temp_snapshot_was_taken = this->undo_redo_stack().temp_snapshot_active();
    const int layer_range_idx = it_snapshot->snapshot_data.layer_range_idx;
    // Flags made of Snapshot::Flags enum values.
    unsigned int new_flags = it_snapshot->snapshot_data.flags;
    UndoRedo::SnapshotData top_snapshot_data;
    if (this->view3D->is_layers_editing_enabled())
        top_snapshot_data.flags |= UndoRedo::SnapshotData::VARIABLE_LAYER_EDITING_ACTIVE;
    if (this->sidebar->obj_list()->is_selected(itLayer))
    {
        top_snapshot_data.flags |= UndoRedo::SnapshotData::SELECTED_LAYER_ON_SIDEBAR;
        top_snapshot_data.layer_range_idx = this->sidebar->obj_list()->get_selected_layers_range_idx();
    }
    else if (this->sidebar->obj_list()->is_selected(itLayerRoot))
        top_snapshot_data.flags |= UndoRedo::SnapshotData::SELECTED_LAYERROOT_ON_SIDEBAR;
    bool new_variable_layer_editing_active = (new_flags & UndoRedo::SnapshotData::VARIABLE_LAYER_EDITING_ACTIVE) != 0;
    bool new_selected_layer_on_sidebar = (new_flags & UndoRedo::SnapshotData::SELECTED_LAYER_ON_SIDEBAR) != 0;
    bool new_selected_layerroot_on_sidebar = (new_flags & UndoRedo::SnapshotData::SELECTED_LAYERROOT_ON_SIDEBAR) != 0;

    // Disable layer editing before the Undo / Redo jump.
    if (!new_variable_layer_editing_active && view3D->is_layers_editing_enabled())
        view3D->get_canvas3d()->force_main_toolbar_left_action(
            view3D->get_canvas3d()->get_main_toolbar_item_id("layersediting"));

    // Make a copy of the snapshot, undo/redo could invalidate the iterator
    const UndoRedo::Snapshot snapshot_copy = *it_snapshot;
    // Do the jump in time.
    if (it_snapshot->timestamp < this->undo_redo_stack().active_snapshot_time()
            ? this->undo_redo_stack().undo(model, this->view3D->get_canvas3d()->get_selection(),
                                           this->view3D->get_canvas3d()->get_gizmos_manager(), top_snapshot_data,
                                           it_snapshot->timestamp)
            : this->undo_redo_stack().redo(model, this->view3D->get_canvas3d()->get_gizmos_manager(),
                                           it_snapshot->timestamp))
    {
        // set selection mode for ObjectList on sidebar
        this->sidebar->obj_list()->set_selection_mode(
            new_selected_layer_on_sidebar       ? ObjectList::SELECTION_MODE::smLayer
            : new_selected_layerroot_on_sidebar ? ObjectList::SELECTION_MODE::smLayerRoot
                                                : ObjectList::SELECTION_MODE::smUndef);
        if (new_selected_layer_on_sidebar)
            this->sidebar->obj_list()->set_selected_layers_range_idx(layer_range_idx);

        this->update_after_undo_redo(snapshot_copy, temp_snapshot_was_taken);
        // Enable layer editing after the Undo / Redo jump.
        if (!view3D->is_layers_editing_enabled() && this->layers_height_allowed() && new_variable_layer_editing_active)
            view3D->get_canvas3d()->force_main_toolbar_left_action(
                view3D->get_canvas3d()->get_main_toolbar_item_id("layersediting"));
    }

    dirty_state.update_from_undo_redo_stack(m_undo_redo_stack_main.project_modified());
}

void Plater::priv::update_after_undo_redo(const UndoRedo::Snapshot &snapshot, bool /* temp_snapshot_was_taken */)
{
    // The extruder count is a printer setting, which undo does not restore: a snapshot taken before
    // the count was lowered still names the removed extruders, and they go to default again here,
    // before the scene and the object list read the model
    if (const size_t count = size_t(std::max(1, wxGetApp().extruders_edited_cnt())); model.has_extruders_above(count))
    {
        // The reset is the application's own and no path round the calibration's lock: the seal follows it where it
        // was whole before, and a change it did not hold stays for the next update to count
        const bool reseal = calibration_seal_whole();
        const size_t reset = model.reset_extruders_above(count);
        if (reseal)
            take_calibration_seal();
        DBG_COUNT_LOAD("EXTRUDER_ASSIGNMENTS_RESET_ON_UNDO");
        GuiBudget::measure("extruders.assignments_reset_on_undo", static_cast<long long>(reset));
    }
    // A step back or forward is made with the lock's leave: a calibration test's instances stand where it put them
    keep_calibration_places();
    this->view3D->get_canvas3d()->get_selection().clear();
    // Update volumes from the deserializd model, always stop / update the background processing.
    this->update((unsigned int) UpdateParams::FORCE_BACKGROUND_PROCESSING_UPDATE |
                 (unsigned int) UpdateParams::POSTPONE_VALIDATION_ERROR_MESSAGE);
    // Release old snapshots if the memory allocated is excessive. This may remove the top most snapshot if jumping to the very first snapshot.
    //if (temp_snapshot_was_taken)
    // Release the old snapshots always, as it may have happened, that some of the triangle meshes got deserialized from the snapshot, while some
    // triangle meshes may have gotten released from the scene or the background processing, therefore now being calculated into the Undo / Redo stack size.
    this->undo_redo_stack().release_least_recently_used();
    this->view3D->get_canvas3d()->get_selection().set_deserialized(
        DSKY::Selection::EMode(this->undo_redo_stack().selection_deserialized().mode),
        this->undo_redo_stack().selection_deserialized().volumes_and_instances);
    this->view3D->get_canvas3d()->get_gizmos_manager().update_after_undo_redo(snapshot);

    s_multiple_beds.update_shown_beds(model, q->build_volume(), false);
    wxGetApp().obj_list()->update_after_undo_redo();

    if (wxGetApp().get_mode() == comSimple && model_has_advanced_features(this->model))
    {
        // If the user jumped to a snapshot that require user interface with advanced features, switch to the advanced mode without asking.
        // There is a little risk of surprising the user, as he already must have had the advanced or expert mode active for such a snapshot to be taken.
        if (wxGetApp().save_mode(comAdvanced))
            view3D->set_as_dirty();
    }

    // this->update() above was called with POSTPONE_VALIDATION_ERROR_MESSAGE, so that if an error message was generated when updating the back end, it would not open immediately,
    // but it would be saved to be show later. Let's do it now. We do not want to display the message box earlier, because on Windows & OSX the message box takes over the message
    // queue pump, which in turn executes the rendering function before a full update after the Undo / Redo jump.
    this->show_delayed_error_message();

    BOOST_LOG_TRIVIAL(info) << "Undo / Redo snapshot reloaded. Undo / Redo stack memory: "
                            << Luminary::format_memsize_MB(this->undo_redo_stack().memsize()) << log_memory_info();
}

void Plater::priv::bring_instance_forward() const
{
#ifdef __APPLE__
    wxGetApp().other_instance_message_handler()->bring_instance_forward();
    return;
#endif //__APPLE__
    if (main_frame == nullptr)
    {
        BOOST_LOG_TRIVIAL(debug) << "Couldnt bring instance forward - mainframe is null";
        return;
    }
    BOOST_LOG_TRIVIAL(debug) << "preFlight window going forward";
    //this code maximize app window on Fedora
    {
        main_frame->Iconize(false);
        if (main_frame->IsMaximized())
            main_frame->Maximize(true);
        else
            main_frame->Maximize(false);
    }
    //this code maximize window on Ubuntu
    {
        main_frame->Restore();
        wxGetApp().GetTopWindow()->SetFocus(); // focus on my window
        wxGetApp().GetTopWindow()->Raise();    // bring window to front
        wxGetApp().GetTopWindow()->Show(true); // show the window
    }
}

// Plater / Public

Plater::Plater(wxWindow *parent, MainFrame *main_frame)
    : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxGetApp().get_min_size(parent))
{
    // Creation and initialization is separated, the initialization needs
    // Plater::p pointer already set up.
    p = std::make_unique<priv>(this, main_frame);
    p->init();
}

Plater::~Plater() = default;

bool Plater::is_project_dirty() const
{
    return p->is_project_dirty();
}
bool Plater::is_presets_dirty() const
{
    return p->is_presets_dirty();
}
void Plater::update_project_dirty_from_presets()
{
    p->update_project_dirty_from_presets();
}
void Plater::set_project_dirty()
{
    p->set_project_dirty();
}
int Plater::save_project_if_dirty(const wxString &reason)
{
    return p->save_project_if_dirty(reason);
}
void Plater::reset_project_dirty_after_save()
{
    p->reset_project_dirty_after_save();
}
void Plater::reset_project_dirty_initial_presets()
{
    p->reset_project_dirty_initial_presets();
}
#if ENABLE_PROJECT_DIRTY_STATE_DEBUG_WINDOW
void Plater::render_project_state_debug_window() const
{
    p->render_project_state_debug_window();
}
#endif // ENABLE_PROJECT_DIRTY_STATE_DEBUG_WINDOW

Sidebar &Plater::sidebar()
{
    return *p->sidebar;
}
const Model &Plater::model() const
{
    return p->model;
}
Model &Plater::model()
{
    return p->model;
}

bool Plater::is_project_temp() const
{
    return false;
}

void Plater::new_project()
{
    if (int saved_project = p->save_project_if_dirty(
            _L("Creating a new project while the current project is modified."));
        saved_project == wxID_CANCEL)
        return;
    else
    {
        wxString header =
            _L("Creating a new project while some presets are modified.") + "\n" +
            (saved_project == wxID_YES
                 ? _L("You can keep presets modifications to the new project or discard them")
                 : _L("You can keep presets modifications to the new project, discard them or save changes as new presets.\n"
                      "Note, if changes will be saved then new project wouldn't keep them"));
        int act_buttons = ActionButtons::KEEP;
        if (saved_project == wxID_NO)
            act_buttons |= ActionButtons::SAVE;
        if (!wxGetApp().check_and_keep_current_preset_changes(_L("Creating a new project"), header, act_buttons))
            return;
    }

    // A pending edit of a calibration test that ends here is dropped, not committed by the switch of view
    clear_calibration_pending_edit();
    p->select_view_3D("3D");
    take_snapshot(_L("New Project"), UndoRedo::SnapshotType::ProjectSeparator);
    Plater::SuppressSnapshots suppress(this);
    reset();
    // Save the names of active presets and project specific config into ProjectDirtyStateManager.
    reset_project_dirty_initial_presets();
    // Make a copy of the active presets for detecting changes in preset values.
    wxGetApp().update_saved_preset_from_current_preset();
    // Update Project dirty state, update application title bar.
    update_project_dirty_from_presets();
}

void Plater::load_project()
{
    if (!wxGetApp().can_load_project())
        return;

    // Ask user for a project file name.
    wxString input_file;
    wxGetApp().load_project(this, input_file);
    // And finally load the new project.
    load_project(input_file);
}

// Whether Save writes back to this file. Save writes the open project's path with its last extension replaced by
// ".3mf": another file for a project named .zip, and for another letter case of the extension where the file system
// tells letter cases apart. A file directly in the temporary folder is a copy that its opener removes.
static bool save_writes_back_to(const fs::path &file)
{
    const fs::path temp_path = wxStandardPaths::Get().GetTempDir().utf8_str().data();
    if (temp_path == file.parent_path().make_preferred())
        return false;
    fs::path saved = file;
    saved.replace_extension(".3mf");
    if (saved == file)
        return true;
    // Another spelling of the same file
    boost::system::error_code ec;
    return fs::equivalent(file, saved, ec) && !ec;
}

void Plater::load_project(const wxString &filename)
{
    if (filename.empty())
        return;

    // A calibration test opens only from the Calibration menu. A calibration file, known by its content whatever its
    // ending, is refused here: after the open project's questions, which every caller has asked, and before anything
    // of the project or the plate changes.
    if (Luminary::is_calibration_3mf(into_path(filename).string()))
    {
        show_calibration_as_plain_input(this, into_path(filename), "open_project");
        return;
    }

    // A pending edit of a calibration test that ends here is dropped, not committed
    clear_calibration_pending_edit();
    CrashActionNote crash_note(crash::Action::LoadProject);
    // Take the Undo / Redo snapshot.
    Plater::TakeSnapshot snapshot(this,
                                  _L("Load Project") + ": " +
                                      wxString::FromUTF8(into_path(filename).stem().string().c_str()),
                                  UndoRedo::SnapshotType::ProjectSeparator);

    p->reset();

    s_multiple_beds.set_loading_project_flag(true);
    ScopeGuard guard([]() { s_multiple_beds.set_loading_project_flag(false); });

    const std::vector<fs::path> &input_paths = {into_path(filename)};
    bool project_loaded = false;
    const bool objects_loaded = !p->load_files(input_paths, true, true, false, &project_loaded).empty();
    // A project that holds settings and no object is open as that project too, where Save writes back to its file
    bool named_without_object = false;
    if (!objects_loaded && project_loaded)
    {
        named_without_object = save_writes_back_to(input_paths.front());
        if (named_without_object)
            DBG_COUNT_LOAD("PROJECT_OPENED_WITHOUT_OBJECT");
        else
        {
            DBG_COUNT_LOAD("PROJECT_NOT_NAMED_SAVE_ELSEWHERE");
            BOOST_LOG_TRIVIAL(warning) << "Project without objects not named, Save would write another file: "
                                       << input_paths.front().string();
        }
    }
    if (objects_loaded || named_without_object)
    {
        p->set_project_filename(filename);
        // Save the names of active presets and project specific config into ProjectDirtyStateManager.
        reset_project_dirty_initial_presets();
        // Make a copy of the active presets for detecting changes in preset values.
        wxGetApp().update_saved_preset_from_current_preset();
        // Update Project dirty state, update application title bar.
        update_project_dirty_from_presets();
    }
}

void Plater::add_model(bool imperial_units /* = false*/)
{
    // Nothing is added to a calibration's plate, refused before the files are asked for
    if (calibration_refuses("add_model"))
        return;
    wxArrayString input_files;
    wxGetApp().import_model(this, input_files);
    if (input_files.empty())
        return;

    CrashActionNote crash_note(crash::Action::AddPart);

    std::vector<fs::path> paths;
    for (const auto &file : input_files)
        paths.emplace_back(into_path(file));

    wxString snapshot_label;
    assert(!paths.empty());
    if (paths.size() == 1)
    {
        snapshot_label = _L("Import Object");
        snapshot_label += ": ";
        snapshot_label += wxString::FromUTF8(paths.front().filename().string().c_str());
    }
    else
    {
        snapshot_label = _L("Import Objects");
        snapshot_label += ": ";
        snapshot_label += wxString::FromUTF8(paths.front().filename().string().c_str());
        for (size_t i = 1; i < paths.size(); ++i)
        {
            snapshot_label += ", ";
            snapshot_label += wxString::FromUTF8(paths[i].filename().string().c_str());
        }
    }

    Plater::TakeSnapshot snapshot(this, snapshot_label);
    if (!load_files(paths, true, false, imperial_units).empty())
        wxGetApp().mainframe->update_title();
}

void Plater::import_zip_archive()
{
    wxString input_file;
    wxGetApp().import_zip(this, input_file);
    if (input_file.empty())
        return;
    // A calibration file given as the archive is refused here, so that it is counted as the import's
    if (Luminary::is_calibration_3mf(into_path(input_file).string()))
    {
        show_calibration_as_plain_input(this, into_path(input_file), "zip_import");
        return;
    }

    wxArrayString arr;
    arr.Add(input_file);
    load_files(arr, false);
}

void Plater::extract_config_from_project()
{
    // A calibration's plate takes no project's configuration, refused before the file is asked for
    if (calibration_refuses("import_config"))
        return;
    wxString input_file;
    wxGetApp().load_project(this, input_file);

    if (!input_file.empty())
        load_files({into_path(input_file)}, false, true);
}

void Plater::load_gcode()
{
    // Ask user for a gcode file name.
    wxString input_file;
    wxGetApp().load_gcode(this, input_file);
    // And finally load the gcode file.
    load_gcode(input_file);
}

void Plater::load_gcode(const wxString &filename)
{
    if (!is_gcode_file(into_u8(filename)) || m_last_loaded_gcode == filename)
        return;

    m_last_loaded_gcode = filename;

    // cleanup view before to start loading/processing
    std::for_each(p->gcode_results.begin(), p->gcode_results.end(), [](auto &g) { g.reset(); });
    reset_gcode_toolpaths();
    p->preview->release_layers();
    p->preview->reload_print();
    p->get_current_canvas3D()->render();

    wxBusyCursor wait;

    // process gcode
    GCodeProcessor processor;
    processor.set_preview_detail_threshold(BackgroundSlicingProcess::preview_detail_threshold(wxGetApp().app_config));
    try
    {
        p->notification_manager->push_download_progress_notification("Loading...", []() { return false; });
        processor.process_file(filename.ToUTF8().data(),
                               [this](float value)
                               {
                                   p->notification_manager->set_download_progress_percentage(value);
                                   static auto clock = std::chrono::steady_clock();
                                   static auto old_t = clock.now();
                                   auto t = clock.now();
                                   if (std::chrono::duration_cast<std::chrono::milliseconds>(t - old_t).count() > 200)
                                   {
                                       p->get_current_canvas3D()->render();
                                       old_t = t;
                                   }
                               });
    }
    catch (const std::exception &ex)
    {
        show_error(this, ex.what());
        return;
    }
    p->gcode_results.front() = std::move(processor.extract_result());
    // A loaded G-code has no Print to carry the warning a slice shows, so the plater raises it; the notice of an
    // earlier file goes
    p->notification_manager->close_notification_of_type(NotificationType::PreviewDetailReduced);
    if (processor.preview_detail_reduced())
        p->notification_manager->push_notification(NotificationType::PreviewDetailReduced,
                                                   NotificationManager::NotificationLevel::WarningNotificationLevel,
                                                   GCodeProcessor::preview_detail_reduced_message(
                                                       p->gcode_results.front().moves.size()));

    // show results
    try
    {
        p->preview->reload_print();
    }
    catch (const std::exception &)
    {
        wxEndBusyCursor();
        p->gcode_results.front().reset();
        reset_gcode_toolpaths();
        set_default_bed_shape();
        p->preview->reload_print();
        p->get_current_canvas3D()->render();
        MessageDialog(this, _L("The selected file") + ":\n" + filename + "\n" + _L("does not contain valid gcode."),
                      wxString(GCODEVIEWER_APP_NAME) + " - " + _L("Error while loading .gcode file"),
                      wxOK | wxICON_WARNING | wxCENTRE)
            .ShowModal();
        set_project_filename(wxEmptyString);
        return;
    }
    p->preview->get_canvas3d()->zoom_to_gcode();

    if (p->preview->get_canvas3d()->get_gcode_layers_zs().empty())
    {
        wxEndBusyCursor();
        //wxMessageDialog(this, _L("The selected file") + ":\n" + filename + "\n" + _L("does not contain valid gcode."),
        MessageDialog(this, _L("The selected file") + ":\n" + filename + "\n" + _L("does not contain valid gcode."),
                      wxString(GCODEVIEWER_APP_NAME) + " - " + _L("Error while loading .gcode file"),
                      wxOK | wxICON_WARNING | wxCENTRE)
            .ShowModal();
        set_project_filename(wxEmptyString);
    }
    else
        set_project_filename(filename);
}

void Plater::reload_gcode_from_disk()
{
    wxString filename(m_last_loaded_gcode);
    m_last_loaded_gcode.clear();
    load_gcode(filename);
}

static std::string rename_file(const std::string &filename, const std::string &extension)
{
    const boost::filesystem::path src_path(filename);
    std::string src_stem = src_path.stem().string();
    int value = 0;
    if (src_stem.back() == ')')
    {
        const size_t pos = src_stem.find_last_of('(');
        if (pos != std::string::npos)
        {
            const std::string value_str = src_stem.substr(pos + 1, src_stem.length() - pos);
            try
            {
                value = std::stoi(value_str);
                src_stem = src_stem.substr(0, pos);
            }
            catch (...)
            {
                // do nothing
            }
        }
    }

    boost::filesystem::path dst_path(filename);
    dst_path.remove_filename();
    dst_path /= src_stem + "(" + std::to_string(value + 1) + ")" + extension;
    return dst_path.string();
}

void Plater::convert_gcode_to_ascii()
{
    // Ask user for a gcode file name.
    wxString input_file;
    wxGetApp().load_gcode(this, input_file);
    if (input_file.empty())
        return;

    // Open source file
    FilePtr in_file{boost::nowide::fopen(into_u8(input_file).c_str(), "rb")};
    if (in_file.f == nullptr)
    {
        MessageDialog msg_dlg(this, _L("Unable to open the selected file."), _L("Error"), wxICON_ERROR | wxOK);
        msg_dlg.ShowModal();
        return;
    }

    // Set out filename
    const boost::filesystem::path input_path(into_u8(input_file));
    boost::filesystem::path output_path(into_u8(input_file));
    std::string output_file = output_path.replace_extension("gcode").string();

    if (input_file == output_file)
    {
        using namespace bgcode::core;
        EResult res = is_valid_binary_gcode(*in_file.f);
        if (res == EResult::InvalidMagicNumber)
        {
            MessageDialog msg_dlg(this, _L("The selected file is already in ASCII format."), _L("Warning"), wxOK);
            msg_dlg.ShowModal();
            return;
        }
        else
        {
            output_file = rename_file(output_file, ".gcode");
            wxString msg = DSKY::format_wxstr("The converted binary G-code file has '.gcode' extension.\n"
                                              "The exported file will be renamed to:\n\n%1%\n\nDo you want to continue?",
                                              output_file);
            MessageDialog msg_dlg(this, msg, _L("Warning"), wxYES_NO);
            if (msg_dlg.ShowModal() != wxID_YES)
                return;
        }
    }

    // The output is named from the input and asks no path: a calibration file of that name is never overwritten
    if (refuses_calibration_target(fs::path(output_file)))
        return;

    const bool exists = boost::filesystem::exists(output_file);
    if (exists)
    {
        MessageDialog msg_dlg(this,
                              DSKY::format_wxstr(_L("File %1% already exists. Do you wish to overwrite it?"),
                                                 output_file),
                              _L("Notice"), wxYES_NO);
        if (msg_dlg.ShowModal() != wxID_YES)
            return;
    }

    // Open destination file
    FilePtr out_file{boost::nowide::fopen(output_file.c_str(), "wb")};
    if (out_file.f == nullptr)
    {
        MessageDialog msg_dlg(this, _L("Unable to open output file."), _L("Error"), wxICON_ERROR | wxOK);
        msg_dlg.ShowModal();
        return;
    }

    // Perform conversion
    {
        wxBusyCursor busy;
        using namespace bgcode::core;
        EResult res = bgcode::convert::from_binary_to_ascii(*in_file.f, *out_file.f, true);
        if (res == EResult::InvalidMagicNumber)
        {
            in_file.close();
            out_file.close();
            boost::filesystem::copy_file(input_path, output_path, boost::filesystem::copy_options::overwrite_existing);
        }
        else if (res != EResult::Success)
        {
            MessageDialog msg_dlg(this, _L(std::string(translate_result(res))), _L("Error converting G-code file"),
                                  wxICON_INFORMATION | wxOK);
            msg_dlg.ShowModal();
            out_file.close();
            boost::nowide::remove(output_file.c_str());
            return;
        }
    }

    MessageDialog msg_dlg(this,
                          DSKY::format_wxstr("%1%\n%2%", _L("Successfully created G-code ASCII file"), output_file),
                          _L("Convert G-code file to ASCII format"), wxICON_ERROR | wxOK);
    msg_dlg.ShowModal();
}

void Plater::convert_gcode_to_binary()
{
    // Ask user for a gcode file name.
    wxString input_file;
    wxGetApp().load_gcode(this, input_file);
    if (input_file.empty())
        return;

    // Open source file
    FilePtr in_file{boost::nowide::fopen(into_u8(input_file).c_str(), "rb")};
    if (in_file.f == nullptr)
    {
        MessageDialog msg_dlg(this, _L("Unable to open the selected file."), _L("Error"), wxICON_ERROR | wxOK);
        msg_dlg.ShowModal();
        return;
    }

    // Set out filename
    const boost::filesystem::path input_path(into_u8(input_file));
    boost::filesystem::path output_path(into_u8(input_file));
    std::string output_file = output_path.replace_extension("bgcode").string();

    if (input_file == output_file)
    {
        using namespace bgcode::core;
        EResult res = is_valid_binary_gcode(*in_file.f);
        if (res == EResult::Success)
        {
            MessageDialog msg_dlg(this, _L("The selected file is already in binary format."), _L("Warning"), wxOK);
            msg_dlg.ShowModal();
            return;
        }
        else
        {
            output_file = rename_file(output_file, ".bgcode");
            wxString msg = DSKY::format_wxstr("The converted ASCII G-code file has '.bgcode' extension.\n"
                                              "The exported file will be renamed to:\n\n%1%\n\nDo you want to continue?",
                                              output_file);
            MessageDialog msg_dlg(this, msg, _L("Warning"), wxYES_NO);
            if (msg_dlg.ShowModal() != wxID_YES)
                return;
        }
    }

    // The output is named from the input and asks no path: a calibration file of that name is never overwritten
    if (refuses_calibration_target(fs::path(output_file)))
        return;

    const bool exists = boost::filesystem::exists(output_file);
    if (exists)
    {
        MessageDialog msg_dlg(this,
                              DSKY::format_wxstr(_L("File %1% already exists. Do you wish to overwrite it?"),
                                                 output_file),
                              _L("Notice"), wxYES_NO);
        if (msg_dlg.ShowModal() != wxID_YES)
            return;
    }

    // Open destination file
    FilePtr out_file{boost::nowide::fopen(output_file.c_str(), "wb")};
    if (out_file.f == nullptr)
    {
        MessageDialog msg_dlg(this, _L("Unable to open output file."), _L("Error"), wxICON_ERROR | wxOK);
        msg_dlg.ShowModal();
        return;
    }

    // Perform conversion
    {
        wxBusyCursor busy;
        using namespace bgcode::core;
        const bgcode::binarize::BinarizerConfig &binarizer_config = GCodeProcessor::get_binarizer_config();
        const EResult res = bgcode::convert::from_ascii_to_binary(*in_file.f, *out_file.f, binarizer_config);
        if (res == EResult::AlreadyBinarized)
        {
            in_file.close();
            out_file.close();
            boost::filesystem::copy_file(input_path, output_path, boost::filesystem::copy_options::overwrite_existing);
        }
        else if (res != EResult::Success)
        {
            MessageDialog msg_dlg(this, _L(std::string(translate_result(res))), _L("Error converting G-code file"),
                                  wxICON_INFORMATION | wxOK);
            msg_dlg.ShowModal();
            out_file.close();
            boost::nowide::remove(output_file.c_str());
            return;
        }
    }

    MessageDialog msg_dlg(this,
                          DSKY::format_wxstr("%1%\n%2%", _L("Successfully created G-code binary file"), output_file),
                          _L("Convert G-code file to binary format"), wxICON_ERROR | wxOK);
    msg_dlg.ShowModal();
}

void Plater::reload_print()
{
    p->preview->reload_print();
}

void Plater::object_list_changed()
{
    p->object_list_changed();
}

std::vector<size_t> Plater::load_files(const std::vector<fs::path> &input_files, bool load_model, bool load_config,
                                       bool imperial_units /*= false*/)
{
    return p->load_files(input_files, load_model, load_config, imperial_units);
}

// To be called when providing a list of files to the GUI on the command line.
std::vector<size_t> Plater::load_files(const std::vector<std::string> &input_files, bool load_model, bool load_config,
                                       bool imperial_units /*= false*/)
{
    std::vector<fs::path> paths;
    paths.reserve(input_files.size());
    for (const std::string &path : input_files)
        paths.emplace_back(path);
    return p->load_files(paths, load_model, load_config, imperial_units);
}

class LoadProjectsDialog : public DPIDialog
{
    int m_action{0};
    bool m_all{false};
    wxComboBox *m_combo_project{nullptr};
    wxComboBox *m_combo_config{nullptr};

public:
    enum class LoadProjectOption : unsigned char
    {
        Unknown,
        AllGeometry,
        AllNewWindow,
        OneProject,
        OneConfig
    };

    LoadProjectsDialog(const std::vector<fs::path> &paths);

    int get_action() const { return m_action + 1; }
    bool get_all() const { return m_all; }
    int get_selected() const
    {
        if (m_combo_project && m_combo_project->IsEnabled())
            return m_combo_project->GetSelection();
        else if (m_combo_config && m_combo_config->IsEnabled())
            return m_combo_config->GetSelection();
        else
            return -1;
    }

protected:
    void on_dpi_changed(const wxRect &suggested_rect) override;
    void on_sys_color_changed() override;

private:
    void apply_theme();
};

LoadProjectsDialog::LoadProjectsDialog(const std::vector<fs::path> &paths)
    : DPIDialog(static_cast<wxWindow *>(wxGetApp().mainframe), wxID_ANY,
                format_wxstr(_L("%1% - Multiple projects file"), PREFLIGHT_APP_NAME), wxDefaultPosition, wxDefaultSize,
                wxDEFAULT_DIALOG_STYLE)
{
    SetFont(wxGetApp().normal_font());
    int em = wxGetApp().em_unit();

    wxBoxSizer *main_sizer = new wxBoxSizer(wxVERTICAL);
    bool contains_projects = !paths.empty();
    bool instances_allowed = !wxGetApp().app_config->get_bool("single_instance");
    if (contains_projects)
        main_sizer->Add(new wxStaticText(this, wxID_ANY,
                                         get_wraped_wxString(
                                             _L("There are several files being loaded, including Project files.") +
                                             "\n" + _L("Select an action to apply to all files."))),
                        0, wxEXPAND | wxALL, em);
    else
        main_sizer->Add(new wxStaticText(this, wxID_ANY,
                                         get_wraped_wxString(_L("There are several files being loaded.") + "\n" +
                                                             _L("Select an action to apply to all files."))),
                        0, wxEXPAND | wxALL, em);

    wxStaticBox *action_stb = new wxStaticBox(this, wxID_ANY, _L("Action"));
    if (!wxOSX)
        action_stb->SetBackgroundStyle(wxBG_STYLE_PAINT);
    action_stb->SetFont(wxGetApp().normal_font());

    if (contains_projects)
    {
        wxArrayString filenames;
        for (const fs::path &path : paths)
        {
            filenames.push_back(from_u8(path.filename().string()));
        }
        m_combo_project = new wxComboBox(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, filenames,
                                         wxCB_READONLY);
        m_combo_project->SetValue(filenames.front());
        m_combo_project->Enable(false);

        m_combo_config = new wxComboBox(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, filenames,
                                        wxCB_READONLY);
        m_combo_config->SetValue(filenames.front());
        m_combo_config->Enable(false);
    }
    wxStaticBoxSizer *stb_sizer = new wxStaticBoxSizer(action_stb, wxVERTICAL);
    int id = 0;

    // all geometry
    wxRadioButton *btn = new wxRadioButton(this, wxID_ANY, _L("Import 3D models"), wxDefaultPosition, wxDefaultSize,
                                           id == 0 ? wxRB_GROUP : 0);
    btn->SetValue(id == m_action);
    btn->Bind(wxEVT_RADIOBUTTON,
              [this, id, contains_projects](wxCommandEvent &)
              {
                  m_action = id;
                  if (contains_projects)
                  {
                      m_combo_project->Enable(false);
                      m_combo_config->Enable(false);
                  }
              });
    stb_sizer->Add(btn, 0, wxEXPAND | wxTOP, em / 2);
    id++;
    // all new window
    if (instances_allowed)
    {
        btn = new wxRadioButton(this, wxID_ANY, _L("Start a new instance of preFlight"), wxDefaultPosition,
                                wxDefaultSize, id == 0 ? wxRB_GROUP : 0);
        btn->SetValue(id == m_action);
        btn->Bind(wxEVT_RADIOBUTTON,
                  [this, id, contains_projects](wxCommandEvent &)
                  {
                      m_action = id;
                      if (contains_projects)
                      {
                          m_combo_project->Enable(false);
                          m_combo_config->Enable(false);
                      }
                  });
        stb_sizer->Add(btn, 0, wxEXPAND | wxTOP, em / 2);
    }
    id++; // the id advances even when the option is not added
    if (contains_projects)
    {
        // one project
        btn = new wxRadioButton(this, wxID_ANY, _L("Select one to load as project"), wxDefaultPosition, wxDefaultSize,
                                id == 0 ? wxRB_GROUP : 0);
        btn->SetValue(false);
        btn->Bind(wxEVT_RADIOBUTTON,
                  [this, id](wxCommandEvent &)
                  {
                      m_action = id;
                      m_combo_project->Enable(true);
                      m_combo_config->Enable(false);
                  });
        stb_sizer->Add(btn, 0, wxEXPAND | wxTOP, em / 2);
        stb_sizer->Add(m_combo_project, 0, wxEXPAND | wxTOP, em / 2);
        // one config
        id++;
        btn = new wxRadioButton(this, wxID_ANY, _L("Select only one file to load the configuration."),
                                wxDefaultPosition, wxDefaultSize, id == 0 ? wxRB_GROUP : 0);
        btn->SetValue(id == m_action);
        btn->Bind(wxEVT_RADIOBUTTON,
                  [this, id, instances_allowed](wxCommandEvent &)
                  {
                      m_action = id;
                      if (instances_allowed)
                          m_combo_project->Enable(false);
                      m_combo_config->Enable(true);
                  });
        stb_sizer->Add(btn, 0, wxEXPAND | wxTOP, em / 2);
        stb_sizer->Add(m_combo_config, 0, wxEXPAND | wxTOP, em / 2);
    }

    main_sizer->Add(stb_sizer, 1, wxEXPAND | wxRIGHT | wxLEFT, em);
    wxBoxSizer *bottom_sizer = new wxBoxSizer(wxHORIZONTAL);
    bottom_sizer->Add(CreateStdDialogButtonSizer(wxOK | wxCANCEL), 0, wxEXPAND | wxLEFT, em / 2);
    main_sizer->Add(bottom_sizer, 0, wxEXPAND | wxALL, em);
    SetSizer(main_sizer);
    main_sizer->SetSizeHints(this);

    apply_theme();
}

// The dialog takes the window colour that UpdateDlgDarkUI gives its controls: the "Action" box paints
// its interior in the dialog's colour, and each radio button paints its own row in the window colour.
void LoadProjectsDialog::apply_theme()
{
#ifdef _WIN32
    wxGetApp().UpdateDarkUI(this);
#else
    SetBackgroundColour(wxGetApp().get_window_default_clr());
#endif
    // Every child (text, radio buttons, combo boxes, buttons) on Windows and Linux; the dialog is themed above
    wxGetApp().UpdateDlgDarkUI(this, true);
}

void LoadProjectsDialog::on_sys_color_changed()
{
    apply_theme();
    Refresh();
}

void LoadProjectsDialog::on_dpi_changed(const wxRect &suggested_rect)
{
    const int em = em_unit();
    SetMinSize(wxSize(65 * em, 30 * em));
    Fit();
    Refresh();
}

bool Plater::preview_zip_archive(const boost::filesystem::path &archive_path)
{
    //std::vector<fs::path> unzipped_paths;
    std::vector<fs::path> non_project_paths;
    std::vector<fs::path> project_paths;
    try
    {
        mz_zip_archive archive;
        mz_zip_zero_struct(&archive);

        if (!open_zip_reader(&archive, archive_path.string()))
        {
            // TRN %1% is archive path
            std::string err_msg = DSKY::format(_u8L("Loading of a ZIP archive on path %1% has failed."),
                                               archive_path.string());
            throw Luminary::FileIOError(err_msg);
        }
        mz_uint num_entries = mz_zip_reader_get_num_files(&archive);
        mz_zip_archive_file_stat stat;
        // selected_paths contains paths and its uncompressed size. The size is used to distinguish between files with same path.
        std::vector<std::pair<fs::path, size_t>> selected_paths;
        FileArchiveDialog dlg(static_cast<wxWindow *>(wxGetApp().mainframe), &archive, selected_paths);
        if (dlg.ShowModal() == wxID_OK)
        {
            std::string archive_path_string = archive_path.string();
            archive_path_string = archive_path_string.substr(0, archive_path_string.size() - 4);
            fs::path archive_dir(wxStandardPaths::Get().GetTempDir().utf8_str().data());

            for (auto &path_w_size : selected_paths)
            {
                const fs::path &path = path_w_size.first;
                size_t size = path_w_size.second;
                // find path in zip archive
                for (mz_uint i = 0; i < num_entries; ++i)
                {
                    if (mz_zip_reader_file_stat(&archive, i, &stat))
                    {
                        if (size != stat.m_uncomp_size) // size must fit
                            continue;
                        wxString wname = boost::nowide::widen(stat.m_filename);
                        std::string name = into_u8(wname);
                        fs::path archive_path(name);

                        std::string extra(1024, 0);
                        size_t extra_size = mz_zip_reader_get_filename_from_extra(&archive, i, extra.data(),
                                                                                  extra.size());
                        if (extra_size > 0)
                        {
                            archive_path = fs::path(extra.substr(0, extra_size));
                            name = archive_path.string();
                        }

                        if (archive_path.empty())
                            continue;
                        if (path != archive_path)
                            continue;
                        // decompressing
                        try
                        {
                            std::replace(name.begin(), name.end(), '\\', '/');
                            // rename if file exists
                            std::string filename = path.filename().string();
                            std::string extension = path.extension().string();
                            std::string just_filename = filename.substr(0, filename.size() - extension.size());
                            std::string final_filename = just_filename;

                            size_t version = 0;
                            while (fs::exists(archive_dir / (final_filename + extension)))
                            {
                                ++version;
                                final_filename = just_filename + "(" + std::to_string(version) + ")";
                            }
                            filename = final_filename + extension;
                            fs::path final_path = archive_dir / filename;
                            std::string buffer((size_t) stat.m_uncomp_size, 0);
                            // Decompress action. We already has correct file index in stat structure.
                            mz_bool res = mz_zip_reader_extract_to_mem(&archive, stat.m_file_index,
                                                                       (void *) buffer.data(),
                                                                       (size_t) stat.m_uncomp_size, 0);
                            if (res == 0)
                            {
                                // TRN: First argument = path to file, second argument = error description
                                wxString error_log = DSKY::format_wxstr(_L("Failed to unzip file to %1%: %2%"),
                                                                        final_path.string(),
                                                                        mz_zip_get_error_string(
                                                                            mz_zip_get_last_error(&archive)));
                                BOOST_LOG_TRIVIAL(error) << error_log;
                                show_error(nullptr, error_log);
                                break;
                            }
                            // write buffer to file
                            fs::fstream file(final_path, std::ios::out | std::ios::binary | std::ios::trunc);
                            file.write(buffer.c_str(), buffer.size());
                            file.close();
                            if (!fs::exists(final_path))
                            {
                                wxString error_log = DSKY::format_wxstr(
                                    _L("Failed to find unzipped file at %1%. Unzipping of file has failed."),
                                    final_path.string());
                                BOOST_LOG_TRIVIAL(error) << error_log;
                                show_error(nullptr, error_log);
                                break;
                            }
                            BOOST_LOG_TRIVIAL(info) << "Unzipped " << final_path;
                            if (!boost::algorithm::iends_with(filename, ".3mf") &&
                                !boost::algorithm::iends_with(filename, ".amf"))
                            {
                                non_project_paths.emplace_back(final_path);
                                break;
                            }
                            // if 3mf - read archive headers to find project file
                            auto file_info = is_project_3mf(final_path.string());
                            if ((boost::algorithm::iends_with(filename, ".3mf") && !file_info.has_config) ||
                                (boost::algorithm::iends_with(filename, ".amf") &&
                                 !boost::algorithm::iends_with(filename, ".zip.amf")))
                            {
                                non_project_paths.emplace_back(final_path);
                                break;
                            }

                            project_paths.emplace_back(final_path);
                            break;
                        }
                        catch (const std::exception &e)
                        {
                            // ensure the zip archive is closed and rethrow the exception
                            close_zip_reader(&archive);
                            throw Luminary::FileIOError(e.what());
                        }
                    }
                }
            }
            close_zip_reader(&archive);
            if (non_project_paths.size() + project_paths.size() != selected_paths.size())
                BOOST_LOG_TRIVIAL(error) << "Decompresing of archive did not retrieve all files. Expected files: "
                                         << selected_paths.size()
                                         << " Decopressed files: " << non_project_paths.size() + project_paths.size();
        }
        else
        {
            close_zip_reader(&archive);
            return false;
        }
    }
    catch (const Luminary::FileIOError &e)
    {
        // zip reader should be already closed or not even opened
        DSKY::show_error(this, e.what());
        return false;
    }
    // none selected
    if (project_paths.empty() && non_project_paths.empty())
    {
        return false;
    }
    // 1 project file and some models - behave like drag n drop of 3mf and then load models
    if (project_paths.size() == 1)
    {
        wxArrayString aux;
        aux.Add(from_u8(project_paths.front().string()));
        bool loaded3mf = load_files(aux, true);
        load_files(non_project_paths, true, false);
        boost::system::error_code ec;
        if (loaded3mf)
        {
            fs::remove(project_paths.front(), ec);
            if (ec)
                BOOST_LOG_TRIVIAL(error) << ec.message();
        }
        for (const fs::path &path : non_project_paths)
        {
            // Delete file from temp file (path variable), it will stay only in app memory.
            boost::system::error_code ec;
            fs::remove(path, ec);
            if (ec)
                BOOST_LOG_TRIVIAL(error) << ec.message();
        }
        return true;
    }

    // load all projects and all models as geometry
    load_files(project_paths, true, false);
    load_files(non_project_paths, true, false);

    for (const fs::path &path : project_paths)
    {
        // Delete file from temp file (path variable), it will stay only in app memory.
        boost::system::error_code ec;
        fs::remove(path, ec);
        if (ec)
            BOOST_LOG_TRIVIAL(error) << ec.message();
    }
    for (const fs::path &path : non_project_paths)
    {
        // Delete file from temp file (path variable), it will stay only in app memory.
        boost::system::error_code ec;
        fs::remove(path, ec);
        if (ec)
            BOOST_LOG_TRIVIAL(error) << ec.message();
    }

    return true;
}

class ProjectDropDialog : public DPIDialog
{
    int m_action{0};
    ::CheckBox *m_dont_show_again{nullptr};

public:
    enum class LoadType : unsigned char
    {
        Unknown,
        OpenProject,
        LoadGeometry,
        LoadConfig,
        OpenWindow
    };
    ProjectDropDialog(const std::string &filename);

    int get_action() const { return m_action + 1; }

#ifdef PREFLIGHT_TEST_HOOKS
    // Under PREFLIGHT_AUTO_DISMISS_DIALOGS (a test hook) the dialog is not shown and returns
    // wxID_CANCEL, so the load is abandoned as on a Cancel click
    int ShowModal() override;
#endif

protected:
    void on_dpi_changed(const wxRect &suggested_rect) override;
    void on_sys_color_changed() override;

private:
    void apply_theme();

#ifdef PREFLIGHT_TEST_HOOKS
    std::string m_filename; // named in the log line of a declined dialog
#endif
};

ProjectDropDialog::ProjectDropDialog(const std::string &filename)
    : DPIDialog(static_cast<wxWindow *>(wxGetApp().mainframe), wxID_ANY,
                format_wxstr("%1% - %2%", PREFLIGHT_APP_NAME, _L("Load project file")), wxDefaultPosition,
                wxDefaultSize, wxDEFAULT_DIALOG_STYLE)
{
#ifdef PREFLIGHT_TEST_HOOKS
    m_filename = filename;
#endif
    SetFont(wxGetApp().normal_font());
    int em = wxGetApp().em_unit();

    bool single_instance_only = wxGetApp().app_config->get_bool("single_instance");
    wxBoxSizer *main_sizer = new wxBoxSizer(wxVERTICAL);
    wxArrayString choices;
    choices.reserve(4);
    choices.Add(_L("Open as project"));
    choices.Add(_L("Import 3D models only"));
    choices.Add(_L("Import config only"));
    if (!single_instance_only)
        choices.Add(_L("Start new preFlight instance"));

    main_sizer->Add(new wxStaticText(this, wxID_ANY,
                                     get_wraped_wxString(_L("Select an action to apply to the file") + ": " +
                                                         from_u8(filename))),
                    0, wxEXPAND | wxALL, em);

    m_action = std::clamp(std::stoi(wxGetApp().app_config->get("drop_project_action")),
                          static_cast<int>(LoadType::OpenProject),
                          single_instance_only ? static_cast<int>(LoadType::LoadConfig)
                                               : static_cast<int>(LoadType::OpenWindow)) -
               1;

    wxStaticBox *action_stb = new wxStaticBox(this, wxID_ANY, _L("Action"));
    if (!wxOSX)
        action_stb->SetBackgroundStyle(wxBG_STYLE_PAINT);
    action_stb->SetFont(wxGetApp().normal_font());

    wxStaticBoxSizer *stb_sizer = new wxStaticBoxSizer(action_stb, wxVERTICAL);
    int id = 0;
    for (const wxString &label : choices)
    {
        wxRadioButton *btn = new wxRadioButton(this, wxID_ANY, label, wxDefaultPosition, wxDefaultSize,
                                               id == 0 ? wxRB_GROUP : 0);
        btn->SetValue(id == m_action);
        btn->Bind(wxEVT_RADIOBUTTON, [this, id](wxCommandEvent &) { m_action = id; });
        stb_sizer->Add(btn, 0, wxEXPAND | wxTOP, em / 2);
        id++;
    }
    main_sizer->Add(stb_sizer, 1, wxEXPAND | wxRIGHT | wxLEFT, em);

    wxBoxSizer *bottom_sizer = new wxBoxSizer(wxHORIZONTAL);
    m_dont_show_again = new ::CheckBox(this, _L("Don't show again"));
    m_dont_show_again->Bind(wxEVT_CHECKBOX, [](wxCommandEvent &evt)
                            { wxGetApp().app_config->set("show_drop_project_dialog", evt.IsChecked() ? "0" : "1"); });

    bottom_sizer->Add(m_dont_show_again, 0, wxEXPAND | wxRIGHT, em / 2);
    bottom_sizer->Add(CreateStdDialogButtonSizer(wxOK | wxCANCEL), 0, wxEXPAND | wxLEFT, em / 2);
    main_sizer->Add(bottom_sizer, 0, wxEXPAND | wxALL, em);

    SetSizer(main_sizer);
    main_sizer->SetSizeHints(this);

    apply_theme();
}

// The dialog takes the window colour that UpdateDlgDarkUI gives its controls: the "Action" box paints
// its interior in the dialog's colour, and each radio button paints its own row in the window colour.
void ProjectDropDialog::apply_theme()
{
#ifdef _WIN32
    wxGetApp().UpdateDarkUI(this);
#else
    SetBackgroundColour(wxGetApp().get_window_default_clr());
#endif
    // Every child (text, radio buttons, check box, buttons) on Windows and Linux; the dialog is themed above
    wxGetApp().UpdateDlgDarkUI(this, true);
}

void ProjectDropDialog::on_sys_color_changed()
{
    apply_theme();
    m_dont_show_again->sys_color_changed();
    Refresh();
}

#ifdef PREFLIGHT_TEST_HOOKS
int ProjectDropDialog::ShowModal()
{
    if (!auto_dismiss_dialogs())
        return DPIDialog::ShowModal();
    // Declined and reported as MsgDialog declines a question: an automated run answers this one ahead
    // through the application config (show_drop_project_dialog, drop_project_action)
    GuiBudget::dialog_dismissed(into_u8(GetTitle()) + " | " + m_filename, true);
    return wxID_CANCEL;
}
#endif

void ProjectDropDialog::on_dpi_changed(const wxRect &suggested_rect)
{
    const int em = em_unit();
    SetMinSize(wxSize(65 * em, 30 * em));
    Fit();
    Refresh();
}

bool Plater::load_files(const wxArrayString &filenames, bool delete_after_load /*=false*/)
{
    const std::regex pattern_drop(".*[.](stl|obj|amf|3mf|step|stp|zip)", std::regex::icase);
    // Every extension is_gcode_file accepts, so a dropped or handed-over file the viewer can open is not ignored
    const std::regex pattern_gcode_drop(".*[.](gcode|gco|g|ngc|bgcode|bgc)", std::regex::icase);

    std::vector<fs::path> paths;

    // gcode viewer section
    if (wxGetApp().is_gcode_viewer())
    {
        for (const auto &filename : filenames)
        {
            fs::path path(into_path(filename));
            if (std::regex_match(path.string(), pattern_gcode_drop))
                paths.push_back(std::move(path));
        }

        if (paths.size() > 1)
        {
            //wxMessageDialog(static_cast<wxWindow*>(this), _L("You can open only one .gcode file at a time."),
            MessageDialog(static_cast<wxWindow *>(this), _L("You can open only one .gcode file at a time."),
                          wxString(PREFLIGHT_APP_NAME) + " - " + _L("Drag and drop G-code file"),
                          wxCLOSE | wxICON_WARNING | wxCENTRE)
                .ShowModal();
            return false;
        }
        else if (paths.size() == 1)
        {
            load_gcode(from_path(paths.front()));
            return true;
        }
        return false;
    }

    // editor section
    for (const auto &filename : filenames)
    {
        fs::path path(into_path(filename));
        if (std::regex_match(path.string(), pattern_drop))
            paths.push_back(std::move(path));
        else if (std::regex_match(path.string(), pattern_gcode_drop))
            start_new_gcodeviewer(&filename);
        else
            continue;
    }
    if (paths.empty())
        // Likely all paths processed were gcodes, for which a G-code viewer instance has hopefully been started.
        return false;

    // A calibration test opens only from the Calibration menu. An arrival that contains a calibration file, known by
    // its content whatever its ending, is refused before any question and outside every snapshot: nothing of it is
    // loaded, and the box shows the name of its first calibration file.
    {
        std::vector<std::string> names;
        for (const fs::path &path : paths)
            names.push_back(path.string());
        const Luminary::CalibrationArrival arrival = Luminary::calibration_arrival(names);
        if (arrival != Luminary::CalibrationArrival::NotACalibration)
        {
            const auto first = std::find_if(paths.begin(), paths.end(), [](const fs::path &path)
                                            { return Luminary::is_calibration_3mf(path.string()); });
            show_calibration_as_plain_input(this, first != paths.end() ? *first : paths.front(),
                                            arrival == Luminary::CalibrationArrival::Open ? "alone" : "several");
            return false;
        }
    }

    // searches for project files

    bool load_just_one_file = paths.size() == 1;
    bool load_config = true;

    for (std::vector<fs::path>::const_reverse_iterator it = paths.rbegin(); it != paths.rend(); ++it)
    {
        std::string filename = (*it).filename().string();

        bool handle_as_project = boost::algorithm::iends_with(filename, ".3mf");
        auto file_info = is_project_3mf(it->string());

        if (boost::algorithm::iends_with(filename, ".zip") && file_info.has_config)
        {
            BOOST_LOG_TRIVIAL(warning)
                << "File with .zip extension is 3mf project, opening as it would have .3mf extension: " << *it;
            handle_as_project = true;
        }
        if (handle_as_project && load_just_one_file)
        {
            ProjectDropDialog::LoadType load_type = ProjectDropDialog::LoadType::Unknown;
            {
                if (boost::algorithm::iends_with(filename, ".3mf") &&
                    (!file_info.has_config && !file_info.saved_by_preflight))
                {
                    // Geometry alone only adds objects, so an open calibration test refuses it before the notice
                    // and the undo step
                    if (calibration_refuses("drop_model_3mf"))
                        return false;
                    // No config and not preFlight - load geometry only.
                    // Warn if the file came from another slicer (has Application tag).
                    if (!file_info.generator_application.empty())
                    {
                        MessageDialog dlg(static_cast<wxWindow *>(this),
                                          format_wxstr(_L("This file was saved by %1%.\n\n"
                                                          "No settings could be imported - only geometry was loaded.\n"
                                                          "Please configure your print settings before slicing."),
                                                       file_info.generator_application),
                                          _L("Import Notice"), wxICON_WARNING | wxOK);
                        dlg.ShowModal();
                    }
                    load_type = ProjectDropDialog::LoadType::LoadGeometry;
                }
                else
                {
                    if (wxGetApp().app_config->get_bool("show_drop_project_dialog"))
                    {
                        ProjectDropDialog dlg(filename);
                        if (dlg.ShowModal() == wxID_OK)
                        {
                            int choice = dlg.get_action();
                            load_type = static_cast<ProjectDropDialog::LoadType>(choice);
                            wxGetApp().app_config->set("drop_project_action", std::to_string(choice));
                        }
                    }
                    else
                        load_type = static_cast<ProjectDropDialog::LoadType>(
                            std::clamp(std::stoi(wxGetApp().app_config->get("drop_project_action")),
                                       static_cast<int>(ProjectDropDialog::LoadType::OpenProject),
                                       static_cast<int>(ProjectDropDialog::LoadType::LoadConfig)));
                }
            }

            if (load_type == ProjectDropDialog::LoadType::Unknown)
                return false;

            switch (load_type)
            {
            case ProjectDropDialog::LoadType::OpenProject:
            {
                if (wxGetApp().can_load_project())
                    load_project(from_path(*it));
                break;
            }
            case ProjectDropDialog::LoadType::LoadGeometry:
            {
                // An open calibration test refuses the import before its undo step is taken
                if (calibration_refuses("drop_project_geometry"))
                    return false;
                // The import is one undo step of its own, as any other loaded file is
                wxString snapshot_label = _L("Load File");
                snapshot_label += ": ";
                snapshot_label += from_path(it->filename());
                Plater::TakeSnapshot snapshot(this, snapshot_label);
                load_files({*it}, true, false);
                break;
            }
            case ProjectDropDialog::LoadType::LoadConfig:
            {
                load_files({*it}, false, true);
                break;
            }
            case ProjectDropDialog::LoadType::OpenWindow:
            {
                wxString f = from_path(*it);
                start_new_slicer(&f, false, delete_after_load);
                return false; // did not load anything to this instance
            }
            case ProjectDropDialog::LoadType::Unknown:
            {
                assert(false);
                break;
            }
            }

            return true;
        }
        else if (boost::algorithm::iends_with(filename, ".zip"))
        {
            if (!load_just_one_file)
            {
                WarningDialog dlg(static_cast<wxWindow *>(this),
                                  format_wxstr(_L("You have several files for loading and \"%1%\" is one of them.\n"
                                                  "Please note that only one .zip file can be loaded at a time.\n"
                                                  "In this case we can load just \"%1%\".\n\n"
                                                  "Would you like to continue anyway?"),
                                               filename),
                                  format_wxstr("%1% - %2%", PREFLIGHT_APP_NAME, _L("Drag and drop several files")),
                                  wxYES_NO);
                if (dlg.ShowModal() == wxID_NO)
                    return false;
            }
            return preview_zip_archive(*it);
        }
        else if (handle_as_project)
            load_config = false;
    }

    // The files left only add objects, so an open calibration test refuses them before the question and the undo
    // step. A single project and an archive are handled above, where opening a project ends the test.
    if (calibration_refuses("drop_files"))
        return false;

    if (!load_config)
    {
        // Means that we DnDing several files and 3mf file(s) is/are among selection
        // And as a result we need to upload just a geometry from all files
        WarningDialog dlg(static_cast<wxWindow *>(this),
                          _L("You have several files for loading.\n"
                             "Please note that only geometry will be uploaded from all 3mf files.\n\n"
                             "Would you like to continue anyway?"),
                          format_wxstr("%1% - %2%", PREFLIGHT_APP_NAME, _L("Drag and drop several files")), wxYES_NO);
        if (dlg.ShowModal() == wxID_NO)
            return false;
    }

    // other files
    wxString snapshot_label;
    assert(!paths.empty());
    if (paths.size() == 1)
    {
        snapshot_label = _L("Load File");
        snapshot_label += ": ";
        snapshot_label += wxString::FromUTF8(paths.front().filename().string().c_str());
    }
    else
    {
        snapshot_label = _L("Load Files");
        snapshot_label += ": ";
        snapshot_label += wxString::FromUTF8(paths.front().filename().string().c_str());
        for (size_t i = 1; i < paths.size(); ++i)
        {
            snapshot_label += ", ";
            snapshot_label += wxString::FromUTF8(paths[i].filename().string().c_str());
        }
    }
    Plater::TakeSnapshot snapshot(this, snapshot_label);
    load_files(paths, true, load_config);

    return true;
}

void Plater::update(unsigned int flags)
{
    p->update(flags);
}

Worker &Plater::get_ui_job_worker()
{
    return p->m_worker;
}

const Worker &Plater::get_ui_job_worker() const
{
    return p->m_worker;
}

void Plater::update_ui_from_settings()
{
    p->update_ui_from_settings();
}

void Plater::select_view(const std::string &direction)
{
    p->select_view(direction);
}

void Plater::select_view_3D(const std::string &name)
{
    p->select_view_3D(name);
}

bool Plater::is_preview_shown() const
{
    return p->is_preview_shown();
}
bool Plater::is_preview_loaded() const
{
    return p->is_preview_loaded();
}
bool Plater::is_view3D_shown() const
{
    return p->is_view3D_shown();
}
bool Plater::is_slicing() const
{
    return p->background_process.running();
}

bool Plater::are_view3D_labels_shown() const
{
    return p->are_view3D_labels_shown();
}
void Plater::show_view3D_labels(bool show)
{
    p->show_view3D_labels(show);
}

bool Plater::is_sidebar_collapsed() const
{
    return p->is_sidebar_collapsed();
}
void Plater::collapse_sidebar(bool show)
{
    p->collapse_sidebar(show);
}

bool Plater::is_view3D_layers_editing_enabled() const
{
    return p->is_view3D_layers_editing_enabled();
}

void Plater::select_all()
{
    p->select_all();
}
void Plater::deselect_all()
{
    p->deselect_all();
}

void Plater::remove(size_t obj_idx)
{
    p->remove(obj_idx);
}
void Plater::reset()
{
    p->reset();
}
void Plater::reset_with_confirm()
{
    // A calibration's objects are its own, refused before the question is asked
    if (calibration_refuses("delete_all_confirm"))
        return;
    if (p->model.objects.empty() ||
        //wxMessageDialog(static_cast<wxWindow*>(this), _L("All objects will be removed, continue?"), wxString(PREFLIGHT_APP_NAME) + " - " + _L("Delete all"), wxYES_NO | wxCANCEL | wxYES_DEFAULT | wxCENTRE).ShowModal() == wxID_YES)
        MessageDialog(static_cast<wxWindow *>(this), _L("All objects will be removed, continue?"),
                      wxString(PREFLIGHT_APP_NAME) + " - " + _L("Delete all"),
                      wxYES_NO | wxCANCEL | wxYES_DEFAULT | wxCENTRE)
                .ShowModal() == wxID_YES)
        reset();
}

bool Plater::delete_object_from_model(size_t obj_idx)
{
    return p->delete_object_from_model(obj_idx);
}

void Plater::remove_selected()
{
    // A calibration's objects are its own
    if (calibration_refuses("remove_selected"))
        return;
    if (p->get_selection().is_empty())
        return;

    // When a gizmo that uses the Delete key is active (e.g. Measure restarts its selection), the
    // Delete key belongs to the gizmo, not to object deletion. The Edit menu's "Del" accelerator
    // reaches object deletion here without passing through the canvas key handler, so give the
    // active gizmo a chance to consume it first.
    if (canvas3D()->get_gizmos_manager().process_delete_key())
        return;

    CrashActionNote crash_note(crash::Action::Delete);
    Plater::TakeSnapshot snapshot(this, _L("Delete Selected Objects"));
    get_ui_job_worker().cancel_all();
    p->view3D->delete_selected();
}

void Plater::increase_instances(size_t num, int obj_idx, int inst_idx)
{
    // The copies a calibration makes are its own
    if (calibration_refuses("copies_more"))
        return;
    if (!can_increase_instances())
    {
        return;
    }

    Plater::TakeSnapshot snapshot(this, _L("Increase Instances"));

    if (obj_idx < 0)
    {
        obj_idx = p->get_selected_object_idx();
        if (obj_idx < 0)
        {
            // It's a case of increasing per 1 instance, when multiple objects are selected
            if (const auto obj_idxs = get_selection().get_object_idxs(); !obj_idxs.empty())
            {
                // we need a copy made here because the selection changes at every call of increase_instances()
                const Selection::ObjectIdxsToInstanceIdxsMap content = p->get_selection().get_content();
                for (const unsigned int obj_id : obj_idxs)
                {
                    if (auto obj_it = content.find(int(obj_id)); obj_it != content.end())
                        increase_instances(1, int(obj_id), *obj_it->second.rbegin());
                }
            }
            return;
        }
    }
    assert(obj_idx >= 0);

    ModelObject *model_object = p->model.objects[obj_idx];

    if (inst_idx < 0 && get_selected_object_idx() >= 0)
    {
        inst_idx = get_selection().get_instance_idx();
        if (0 > inst_idx || inst_idx >= int(model_object->instances.size()))
            inst_idx = -1;
    }
    ModelInstance *model_instance = (inst_idx >= 0) ? model_object->instances[inst_idx]
                                                    : model_object->instances.back();

    bool was_one_instance = model_object->instances.size() == 1;

    double offset_base = canvas3D()->get_size_proportional_to_max_bed_size(0.05);
    double offset = offset_base;
    for (size_t i = 0; i < num; i++, offset += offset_base)
    {
        Vec3d offset_vec = model_instance->get_offset() + Vec3d(offset, offset, 0.0);
        Geometry::Transformation trafo = model_instance->get_transformation();
        trafo.set_offset(offset_vec);
        model_object->add_instance(trafo);
    }

    p->update();

    p->get_selection().add_instance(obj_idx, (int) model_object->instances.size() - 1);

    sidebar().obj_list()->increase_object_instances(obj_idx, was_one_instance ? num + 1 : num);

    p->selection_changed();
    this->p->schedule_background_process();
}

void Plater::decrease_instances(size_t num, int obj_idx /* = -1*/)
{
    // The copies a calibration makes are its own
    if (calibration_refuses("copies_fewer"))
        return;
    if (!can_decrease_instances(obj_idx))
    {
        return;
    }

    Plater::TakeSnapshot snapshot(this, _L("Decrease Instances"));

    if (obj_idx < 0)
        obj_idx = p->get_selected_object_idx();

    if (obj_idx < 0)
    {
        if (const auto obj_ids = get_selection().get_object_idxs(); !obj_ids.empty())
            for (const size_t obj_id : obj_ids)
                decrease_instances(1, int(obj_id));
        return;
    }

    ModelObject *model_object = p->model.objects[obj_idx];
    if (model_object->instances.size() > num)
    {
        for (size_t i = 0; i < num; ++i)
            model_object->delete_last_instance();
        p->update();
        // Delete object from Sidebar list. Do it after update, so that the GLScene selection is updated with the modified model.
        sidebar().obj_list()->decrease_object_instances(obj_idx, num);
    }
    else
    {
        remove(obj_idx);
    }

    if (!model_object->instances.empty())
        p->get_selection().add_instance(obj_idx, (int) model_object->instances.size() - 1);

    p->selection_changed();
    this->p->schedule_background_process();
}

static long GetNumberFromUser(const wxString &msg, const wxString &prompt, const wxString &title, long value, long min,
                              long max, wxWindow *parent)
{
#ifdef _WIN32
    wxNumberEntryDialog dialog(parent, msg, prompt, title, value, min, max, wxDefaultPosition);
    wxGetApp().UpdateDlgDarkUI(&dialog);
    if (dialog.ShowModal() == wxID_OK)
        return dialog.GetValue();

    return -1;
#else
    return wxGetNumberFromUser(msg, prompt, title, value, min, max, parent);
#endif
}

void Plater::set_number_of_copies()
{
    // The copies a calibration makes are its own, refused before the number is asked for
    if (calibration_refuses("copies_set"))
        return;
    const auto obj_idxs = get_selection().get_object_idxs();
    if (obj_idxs.empty())
        return;

    const size_t init_cnt = obj_idxs.size() == 1 ? p->model.objects[*obj_idxs.begin()]->instances.size() : 1;
    const int num = GetNumberFromUser(" ", _L("Enter the number of copies:"), _L("Copies of the selected object"),
                                      init_cnt, 0, 1000, this);
    if (num < 0)
        return;
    TakeSnapshot snapshot(this, wxString::Format(_L("Set numbers of copies to %d"), num));

    // we need a copy made here because the selection changes at every call of increase_instances()
    Selection::ObjectIdxsToInstanceIdxsMap content = p->get_selection().get_content();

    for (const auto &obj_idx : obj_idxs)
    {
        ModelObject *model_object = p->model.objects[obj_idx];
        const int diff = num - (int) model_object->instances.size();
        if (diff > 0)
        {
            if (auto obj_it = content.find(int(obj_idx)); obj_it != content.end())
                increase_instances(diff, int(obj_idx), *obj_it->second.rbegin());
        }
        else if (diff < 0)
            decrease_instances(-diff, int(obj_idx));
    }
}

void Plater::fill_bed_with_instances()
{
    // The copies a calibration makes are its own
    if (calibration_refuses("fill_bed"))
        return;
    auto &w = get_ui_job_worker();
    if (w.is_idle())
    {
        FillBedJob2::Callbacks cbs;
        cbs.on_processed = [this](arr2::ArrangeTaskBase &t)
        {
            p->take_snapshot(_L("Fill plate"));
        };

        auto scene = arr2::Scene{build_scene(*this, ArrangeSelectionMode::CurrentBedSelectionOnly)};

        cbs.on_finished = [this](arr2::FillBedTaskResult &result)
        {
            auto [prototype_mi, pos] = arr2::find_instance_by_id(model(), result.prototype_id);

            if (!prototype_mi)
                return;

            ModelObject *model_object = prototype_mi->get_object();
            assert(model_object);

            model_object->ensure_on_bed();

            size_t inst_cnt = model_object->instances.size();
            if (inst_cnt == 0)
                return;

            int object_idx = pos.obj_idx;

            if (object_idx < 0 || object_idx >= int(model().objects.size()))
                return;

            update(static_cast<unsigned int>(UpdateParams::FORCE_FULL_SCREEN_REFRESH));

            if (!result.to_add.empty())
            {
                auto added_cnt = result.to_add.size();

                // Needed for increase_object_instances.
                if (result.arranged_items.size() == 1)
                    added_cnt++;

                sidebar().obj_list()->increase_object_instances(object_idx, added_cnt);
            }
        };

        replace_job(w, std::make_unique<FillBedJob2>(std::move(scene), cbs));
        // Holds the open of a calibration test until the job has ended, as an arrange does
        p->calibration_arrange_running = true;
    }
}

bool Plater::is_selection_empty() const
{
    return p->get_selection().is_empty() || p->get_selection().is_wipe_tower();
}

void Plater::scale_selection_to_fit_print_volume()
{
    p->scale_selection_to_fit_print_volume();
}

void Plater::convert_unit(ConversionType conv_type)
{
    // A calibration's objects stand as built
    if (calibration_refuses("convert"))
        return;
    std::vector<int> obj_idxs, volume_idxs;
    wxGetApp().obj_list()->get_selection_indexes(obj_idxs, volume_idxs);
    if (obj_idxs.empty() && volume_idxs.empty())
        return;

    // We will remove object indexes after convertion
    // So, resort object indexes descending to avoid the crash after remove
    std::sort(obj_idxs.begin(), obj_idxs.end(), std::greater<int>());

    TakeSnapshot snapshot(this, conv_type == ConversionType::CONV_FROM_INCH ? _L("Convert from imperial units")
                                : conv_type == ConversionType::CONV_TO_INCH
                                    ? _L("Revert conversion from imperial units")
                                : conv_type == ConversionType::CONV_FROM_METER ? _L("Convert from meters")
                                                                               : _L("Revert conversion from meters"));
    wxBusyCursor wait;

    {
        Model tmp_model;
        for (int obj_idx : obj_idxs)
        {
            //ModelObject *object = p->model.objects[obj_idx];
            //object->convert_units(objects, conv_type, volume_idxs);
            ModelProcessing::convert_units(tmp_model, p->model.objects[obj_idx], conv_type, volume_idxs);
            remove(obj_idx);
        }
        p->load_model_objects(tmp_model.objects);
    }

    Selection &selection = p->view3D->get_canvas3d()->get_selection();
    size_t last_obj_idx = p->model.objects.size() - 1;

    if (volume_idxs.empty())
    {
        for (size_t i = 0; i < obj_idxs.size(); ++i)
            selection.add_object((unsigned int) (last_obj_idx - i), i == 0);
    }
    else
    {
        for (int vol_idx : volume_idxs)
            selection.add_volume(last_obj_idx, vol_idx, 0, false);
    }
}

void Plater::toggle_layers_editing(bool enable)
{
    // A calibration's layers are its own
    if (calibration_refuses("layers_editing"))
        return;
    if (canvas3D()->is_layers_editing_enabled() != enable)
        canvas3D()->force_main_toolbar_left_action(canvas3D()->get_main_toolbar_item_id("layersediting"));
}

void Plater::apply_cut_object_to_model(size_t obj_idx, const ModelObjectPtrs &new_objects)
{
    // A calibration's objects stand as built
    if (calibration_refuses("cut"))
        return;
    CrashActionNote crash_note(crash::Action::Cut);
    const int active_bed{s_multiple_beds.get_active_bed()};

    const ModelInstancePtrs &instances{model().objects[obj_idx]->instances};
    const ObjectID first_instance_id{instances.front()->id()};
    const std::optional<int> first_instance_bed_index{
        s_multiple_beds.get_inst_map().count(first_instance_id) > 0
            ? std::optional{s_multiple_beds.get_inst_map().at(first_instance_id)}
            : std::nullopt};

    const auto bed_index{instances.size() == 1 && first_instance_bed_index ? *first_instance_bed_index : active_bed};

    model().delete_object(obj_idx);
    sidebar().obj_list()->delete_object_from_list(obj_idx);

    // suppress to call selection update for Object List to avoid call of early Gizmos on/off update
    p->load_model_objects(new_objects, false, false);

    // now process all updates of the 3d scene
    update();

    // Update InfoItems in ObjectList after update() to use of a correct value of the GLCanvas3D::is_sinking(),
    // which is updated after a view3D->reload_scene(false, flags & (unsigned int)UpdateParams::FORCE_FULL_SCREEN_REFRESH) call
    for (size_t idx = 0; idx < p->model.objects.size(); idx++)
        wxGetApp().obj_list()->update_info_items(idx);

    Selection &selection = p->get_selection();
    size_t last_id = p->model.objects.size() - 1;
    for (size_t i = 0; i < new_objects.size(); ++i)
    {
        selection.add_object((unsigned int) (last_id - i), i == 0);
        const ModelInstance *mi = p->model.objects[last_id - i]->instances.front();
        const ObjectID instance_id{mi->id().id};
        s_multiple_beds.set_instance_bed(instance_id, mi->printable, bed_index);
    }

    s_multiple_beds.inst_map_updated();
    s_multiple_beds.set_active_bed(bed_index);

    UIThreadWorker w;
    arrange(w, ArrangeSelectionMode::CurrentBedSelectionOnly);
    w.wait_for_idle();
    s_multiple_beds.set_active_bed(active_bed);
}

static wxString check_binary_vs_ascii_gcode_extension(const std::string &ext, bool binary_output)
{
    wxString err_out;
    const bool binary_extension = (ext == ".bgcode" || ext == ".bgc");
    const bool ascii_extension = (ext == ".gcode" || ext == ".g" || ext == ".gco");
    if (binary_output && ascii_extension)
    {
        // TRN The placeholder %1% is the file extension the user has selected.
        err_out = format_wxstr(_L("Cannot save binary G-code with %1% extension.\n\n"
                                  "Use a different extension or disable <a href=%2%>binary G-code export</a> "
                                  "in Printer Settings."),
                               ext, "binary_gcode;printer");
    }
    if (!binary_output && binary_extension)
    {
        // TRN The placeholder %1% is the file extension the user has selected.
        err_out = format_wxstr(_L("Cannot save ASCII G-code with %1% extension.\n\n"
                                  "Use a different extension or enable <a href=%2%>binary G-code export</a> "
                                  "in Printer Settings."),
                               ext, "binary_gcode;printer");
    }
    return err_out;
}

std::optional<fs::path> Plater::get_default_output_file()
{
    try
    {
        // Update the background processing, so that the placeholder parser will get the correct values for the ouput file template.
        // Also if there is something wrong with the current configuration, a pop-up dialog will be shown and the export will not be performed.
        unsigned int state = this->p->update_restart_background_process(false, false);
        if (state & priv::UPDATE_BACKGROUND_PROCESS_INVALID)
        {
            return std::nullopt;
        }
        const std::string path{
            this->p->background_process.output_filepath_for_project(into_path(get_project_filename(".3mf")))};
        return p->calibration_default_output(fs::path(Luminary::fold_utf8_to_ascii(path)));
    }
    catch (const Luminary::PlaceholderParserError &ex)
    {
        // Show the error with monospaced font.
        show_error(this, ex.what(), true);
        return std::nullopt;
    }
    catch (const std::exception &ex)
    {
        show_error(this, ex.what(), false);
        return std::nullopt;
    }
}

std::string get_output_start_dir(const bool prefer_removable, const fs::path &default_output_file)
{
    const AppConfig &appconfig{*wxGetApp().app_config};
    RemovableDriveManager &removable_drive_manager{*wxGetApp().removable_drive_manager()};
    // Get a last save path, either to removable media or to an internal media.
    std::string last_output_dir{
        appconfig.get_last_output_dir(default_output_file.parent_path().string(), prefer_removable)};
    if (!prefer_removable)
    {
        return last_output_dir;
    }

    // Returns a path to a removable media if it exists, prefering start_dir. Update the internal removable drives database.
    std::string removable_dir{removable_drive_manager.get_removable_drive_path(last_output_dir)};
    if (removable_dir.empty())
    {
        // Direct user to the last internal media.
        return appconfig.get_last_output_dir(default_output_file.parent_path().string(), false);
    }

    return removable_dir;
}

std::optional<wxString> Plater::check_output_path_has_error(const boost::filesystem::path &path) const
{
    const std::string filename = path.filename().string();
    const std::string ext = boost::algorithm::to_lower_copy(path.extension().string());
    if (has_illegal_characters(filename))
    {
        return {_L("The provided file name is not valid.") + "\n" +
                _L("The following characters are not allowed by a FAT file system:") + " <>:/\\|?*\""};
    }
    bool supports_binary = wxGetApp().preset_bundle->printers.get_edited_preset().config.opt_bool("binary_gcode");
    bool uses_binary = wxGetApp().app_config->get_bool("use_binary_gcode_when_supported");
    const wxString error{check_binary_vs_ascii_gcode_extension(ext, supports_binary && uses_binary)};
    if (!error.IsEmpty())
    {
        return error;
    }
    return std::nullopt;
};

std::optional<fs::path> Plater::get_output_path(const std::string &start_dir, const fs::path &default_output_file)
{
    // The user is asked for a G-code path: counted whoever answers, the test hooks' stand-in too
    DBG_COUNT_LOAD("EXPORT_PATH_ASKED");
    fs::path output_path;
#ifdef PREFLIGHT_TEST_HOOKS
    // The test hooks' path stands in for the dialog's answer and goes on as a picked one does
    output_path = into_path(calibration_test_export_path());
    if (output_path.empty())
#endif
    {
        const std::string ext = default_output_file.extension().string();
        wxFileDialog dlg(this, _L("Save G-code file as:"), start_dir, from_path(default_output_file.filename()),
                         DSKY::file_wildcards(FT_GCODE, ext), wxFD_SAVE | wxFD_OVERWRITE_PROMPT);

        if (ShowFileDialogModal(dlg) != wxID_OK)
        {
            return std::nullopt;
        }

        output_path = into_path(dlg.GetPath());
    }
    // A calibration file is never overwritten
    if (refuses_calibration_target(output_path))
        return std::nullopt;
    if (auto error{check_output_path_has_error(output_path)})
    {
        const t_link_clicked on_link_clicked = [](const std::string &key) -> void
        {
            wxGetApp().jump_to_option(key);
        };
        ErrorDialog(this, *error, on_link_clicked).ShowModal();
        return std::nullopt;
    }
    return output_path;
}

std::optional<fs::path> Plater::get_multiple_output_dir(const std::string &start_dir)
{
    wxDirDialog dlg(this, _L("Choose export directory:"), start_dir);

    if (dlg.ShowModal() != wxID_OK)
    {
        return std::nullopt;
    }

    const fs::path output_path{into_path(dlg.GetPath())};
    return output_path;
}

void Plater::export_gcode(bool prefer_removable)
{
    // With a calibration open only a finished slice of the test as it now stands is exported
    if (!calibration_output_gate())
        return;
    if (p->model.objects.empty())
        return;

    if (canvas3D()->get_gizmos_manager().is_in_editing_mode(true))
        return;

    if (!is_sliceable(s_print_statuses[s_multiple_beds.get_active_bed()]))
        return;

    // If possible, remove accents from accented latin characters.
    // This function is useful for generating file names to be processed by legacy firmwares.
    const auto optional_default_output_file{this->get_default_output_file()};
    if (!optional_default_output_file)
    {
        return;
    }
    const fs::path &default_output_file{*optional_default_output_file};
    const std::string start_dir{
        p->calibration_offered_folder(get_output_start_dir(prefer_removable, default_output_file))};

    const auto optional_output_path{get_output_path(start_dir, default_output_file)};
    if (!optional_output_path)
    {
        return;
    }
    const fs::path &output_path{*optional_output_path};

    export_gcode_to_path(output_path, [&](const bool path_on_removable_media)
                         { p->export_gcode(output_path, path_on_removable_media, PrintHostJob()); });
}

void Plater::export_gcode_to_path(const fs::path &output_path, const std::function<void(bool)> &export_callback)
{
    AppConfig &appconfig{*wxGetApp().app_config};
    RemovableDriveManager &removable_drive_manager{*wxGetApp().removable_drive_manager()};
    bool path_on_removable_media = removable_drive_manager.set_and_verify_last_save_path(output_path.string());
    p->notification_manager->new_export_began(path_on_removable_media);
    p->exporting_status = path_on_removable_media ? ExportingStatus::EXPORTING_TO_REMOVABLE
                                                  : ExportingStatus::EXPORTING_TO_LOCAL;
    p->last_output_path = output_path.string();
    p->last_output_dir_path = output_path.parent_path().string();
    export_callback(path_on_removable_media);
    // Storing a path to AppConfig either as path to removable media or a path to internal media.
    // is_path_on_removable_drive() is called with the "true" parameter to update its internal database as the user may have shuffled the external drives
    // while the dialog was open.
    appconfig.update_last_output_dir(output_path.parent_path().string(), path_on_removable_media);
}

struct PrintToExport
{
    std::reference_wrapper<Luminary::Print> print;
    std::reference_wrapper<Luminary::GCodeProcessorResult> processor_result;
    int bed{};
};

void Plater::with_mocked_fff_background_process(Print &print, GCodeProcessorResult &result, const int bed_index,
                                                const std::function<void()> &callable)
{
    Print *original_print{&active_fff_print()};
    GCodeProcessorResult *original_result{this->p->background_process.get_gcode_result()};
    const int original_bed{s_multiple_beds.get_active_bed()};
    PrinterTechnology original_technology{this->printer_technology()};
    ScopeGuard guard{[&]()
                     {
                         this->p->background_process.set_fff_print(original_print);
                         this->p->background_process.set_gcode_result(original_result);
                         this->p->background_process.select_technology(original_technology);
                         s_multiple_beds.set_active_bed(original_bed);
                     }};

    this->p->background_process.set_fff_print(&print);
    this->p->background_process.set_gcode_result(&result);
    this->p->background_process.select_technology(this->p->printer_technology);
    s_multiple_beds.set_active_bed(bed_index);

    callable();
}

void Plater::export_all_gcodes(bool prefer_removable)
{
    // A calibration uses the first bed only
    if (calibration_refuses("export_all"))
        return;
    const auto optional_default_output_file{this->get_default_output_file()};
    if (!optional_default_output_file)
    {
        return;
    }

    // The beds are tested before the folder is asked for: with no sliceable bed nothing is exported
    bool any_sliceable = false;
    for (int print_index{0}; print_index < s_multiple_beds.get_number_of_beds(); ++print_index)
        any_sliceable = any_sliceable ||
                        (this->get_fff_prints()[print_index] && is_sliceable(s_print_statuses[print_index]));
    if (!any_sliceable)
    {
        DBG_COUNT_LOAD("EXPORT_ALL_NO_SLICEABLE_BED");
        return;
    }

    const fs::path &default_output_file{*optional_default_output_file};
    const std::string start_dir{get_output_start_dir(prefer_removable, default_output_file)};
    const auto optional_output_dir{get_multiple_output_dir(start_dir)};
    if (!optional_output_dir)
    {
        return;
    }
    const fs_path &output_dir{*optional_output_dir};

    std::map<int, PrintToExport> prints_to_export;
    std::vector<std::pair<int, std::optional<fs::path>>> paths;

    for (int print_index{0}; print_index < s_multiple_beds.get_number_of_beds(); ++print_index)
    {
        const std::unique_ptr<Print> &print{this->get_fff_prints()[print_index]};
        if (!print || !is_sliceable(s_print_statuses[print_index]))
        {
            paths.emplace_back(print_index, std::nullopt);
            continue;
        }

        fs::path default_filename{default_output_file.filename()};
        this->with_mocked_fff_background_process(*print, this->p->gcode_results[print_index], print_index,
                                                 [&]()
                                                 {
                                                     const auto optional_file{this->get_default_output_file()};
                                                     if (!optional_file)
                                                     {
                                                         return;
                                                     }
                                                     const fs::path &default_file{*optional_file};
                                                     default_filename = default_file.filename();
                                                 });

        const fs::path filename{default_filename.stem().string() + "_bed" + std::to_string(print_index + 1) +
                                default_filename.extension().string()};
        const fs::path output_file{output_dir / filename};
        prints_to_export.insert({print_index, {*print, this->p->gcode_results[print_index], print_index}});
        paths.emplace_back(print_index, output_file);
    }

    BulkExportDialog dialog{paths, _L("Export plates"), "<>[]:/\\|?*\""};
    if (dialog.ShowModal() != wxID_OK)
    {
        return;
    }
    const std::vector<std::pair<int, std::optional<fs::path>>> output_paths{dialog.get_paths()};

    bool path_on_removable_media{false};
    for (auto &[bed_index, optional_path] : output_paths)
    {
        if (!optional_path)
        {
            continue;
        }

        const PrintToExport &print_to_export{prints_to_export.at(bed_index)};
        const fs::path &path{*optional_path};
        // A calibration file is never overwritten: that bed is not exported
        if (refuses_calibration_target(path))
            continue;
        with_mocked_fff_background_process(
            print_to_export.print, print_to_export.processor_result, print_to_export.bed,
            [&]()
            {
                this->p->background_process.set_temp_output_path(print_to_export.bed);
                export_gcode_to_path(path,
                                     [&](const bool on_removable)
                                     {
                                         this->p->background_process.finalize_gcode(path.string(),
                                                                                    path_on_removable_media);
                                         path_on_removable_media = on_removable || path_on_removable_media;
                                     });
            });
    }

    p->notification_manager->push_bulk_exporting_finished_notification(output_dir.string(), path_on_removable_media);
}

void Plater::export_stl_obj(bool extended, bool selection_only)
{
    if (p->model.objects.empty())
    {
        return;
    }

    wxString path = p->get_export_file(FT_OBJECT);
    if (path.empty())
    {
        return;
    }
    const std::string path_u8 = into_u8(path);

    wxBusyCursor wait;

    const auto &selection = p->get_selection();
    const auto obj_idx = selection.get_object_idx();
    if (selection_only && (obj_idx == -1 || selection.is_wipe_tower()))
        return;

    // Following lambda generates a combined mesh for export with normals pointing outwards.
    auto mesh_to_export_fff = [this](const ModelObject &mo, int instance_id)
    {
        TriangleMesh mesh;

        std::vector<csg::CSGPart> csgmesh;
        csgmesh.reserve(2 * mo.volumes.size());
        csg::model_to_csgmesh(mo, Transform3d::Identity(), std::back_inserter(csgmesh),
                              csg::mpartsPositive | csg::mpartsNegative | csg::mpartsDoSplits);

        auto csgrange = range(csgmesh);
        if (csg::is_all_positive(csgrange))
        {
            mesh = TriangleMesh{csg::csgmesh_merge_positive_parts(csgrange)};
        }
        else if (csg::check_csgmesh_booleans(csgrange) == csgrange.end())
        {
            try
            {
                auto cgalm = csg::perform_csgmesh_booleans(csgrange);
                mesh = MeshBoolean::cgal::cgal_to_triangle_mesh(*cgalm);
            }
            catch (...)
            {
            }
        }

        if (mesh.empty())
        {
            get_notification_manager()->push_plater_error_notification(
                _u8L("Unable to perform boolean operation on model meshes. "
                     "Only positive parts will be exported."));

            for (const ModelVolume *v : mo.volumes)
                if (v->is_model_part())
                {
                    TriangleMesh vol_mesh(v->mesh());
                    vol_mesh.transform(v->get_matrix(), true);
                    mesh.merge(vol_mesh);
                }
        }

        if (instance_id == -1)
        {
            TriangleMesh vols_mesh(mesh);
            mesh = TriangleMesh();
            for (const ModelInstance *i : mo.instances)
            {
                if (!i->is_printable())
                    continue;
                TriangleMesh m = vols_mesh;
                m.transform(i->get_matrix(), true);
                mesh.merge(m);
            }
        }
        else if (0 <= instance_id && instance_id < int(mo.instances.size()))
            mesh.transform(mo.instances[instance_id]->get_matrix(), true);
        return mesh;
    };

    std::function<TriangleMesh(const ModelObject &mo, int instance_id)> mesh_to_export = mesh_to_export_fff;

    TriangleMesh mesh;
    if (selection_only)
    {
        const ModelObject *model_object = p->model.objects[obj_idx];
        if (selection.get_mode() == Selection::Instance)
            mesh = mesh_to_export(*model_object,
                                  (selection.is_single_full_object() && model_object->instances.size() > 1)
                                      ? -1
                                      : selection.get_instance_idx());
        else
        {
            const GLVolume *volume = selection.get_first_volume();
            mesh = model_object->volumes[volume->volume_idx()]->mesh();
            mesh.transform(volume->get_volume_transformation().get_matrix(), true);
        }

        if (!selection.is_single_full_object() || model_object->instances.size() == 1)
            mesh.translate(-model_object->origin_translation.cast<float>());
    }
    else
    {
        for (const ModelObject *o : p->model.objects)
        {
            mesh.merge(mesh_to_export(*o, -1));
        }
    }

    bool stored = true;
    if (path.Lower().EndsWith(".stl"))
        stored = Luminary::store_stl(path_u8.c_str(), &mesh, true);
    else if (path.Lower().EndsWith(".obj"))
        stored = Luminary::store_obj(path_u8.c_str(), &mesh);
    if (!stored)
        show_error(this, DSKY::format_wxstr("%1%: %2%", _L("Unable to save file"), path));
}

namespace
{
std::string get_file_name(const std::string &file_path)
{
    size_t pos_last_delimiter = file_path.find_last_of("/\\");
    size_t pos_point = file_path.find_last_of('.');
    size_t offset = pos_last_delimiter + 1;
    size_t count = pos_point - pos_last_delimiter - 1;
    return file_path.substr(offset, count);
}
using SvgFile = EmbossShape::SvgFile;
using SvgFiles = std::vector<SvgFile *>;
std::string create_unique_3mf_filepath(const std::string &file, const SvgFiles svgs)
{
    // const std::string MODEL_FOLDER = "3D/"; // copy from file 3mf.cpp
    std::string path_in_3mf = "3D/" + file + ".svg";
    size_t suffix_number = 0;
    bool is_unique = false;
    do
    {
        is_unique = true;
        path_in_3mf = "3D/" + file + ((suffix_number++) ? ("_" + std::to_string(suffix_number)) : "") + ".svg";
        for (SvgFile *svgfile : svgs)
        {
            if (svgfile->path_in_3mf.empty())
                continue;
            if (svgfile->path_in_3mf.compare(path_in_3mf) == 0)
            {
                is_unique = false;
                break;
            }
        }
    } while (!is_unique);
    return path_in_3mf;
}

bool set_by_local_path(SvgFile &svg, const SvgFiles &svgs)
{
    // Try to find already used svg file
    for (SvgFile *svg_ : svgs)
    {
        if (svg_->path_in_3mf.empty())
            continue;
        if (svg.path.compare(svg_->path) == 0)
        {
            svg.path_in_3mf = svg_->path_in_3mf;
            return true;
        }
    }
    return false;
}

/// <summary>
/// Function to secure private data before store to 3mf
/// </summary>
/// <param name="model">Data(also private) to clean before publishing</param>
void publish(Model &model)
{
    // SVG file publishing
    bool exist_new = false;
    SvgFiles svgfiles;
    for (ModelObject *object : model.objects)
    {
        for (ModelVolume *volume : object->volumes)
        {
            if (!volume->emboss_shape.has_value())
                continue;
            if (volume->text_configuration.has_value())
                continue; // text dosen't have svg path

            assert(volume->emboss_shape->svg_file.has_value());
            if (!volume->emboss_shape->svg_file.has_value())
                continue;

            SvgFile *svg = &(*volume->emboss_shape->svg_file);
            if (svg->path_in_3mf.empty())
                exist_new = true;
            svgfiles.push_back(svg);
        }
    }

    if (exist_new)
    {
        MessageDialog dialog(
            nullptr,
            _L("Are you sure you want to store original SVGs with their local paths into the 3MF file?\n"
               "If you hit 'NO', all SVGs in the project will not be editable any more."),
            _L("Private protection"), wxYES_NO | wxICON_QUESTION);
        if (dialog.ShowModal() == wxID_NO)
        {
            for (ModelObject *object : model.objects)
                for (ModelVolume *volume : object->volumes)
                    if (volume->emboss_shape.has_value())
                        volume->emboss_shape.reset();
        }
    }

    for (SvgFile *svgfile : svgfiles)
    {
        if (!svgfile->path_in_3mf.empty())
            continue; // already suggested path (previous save)

        // create unique name for svgs, when local path differ
        std::string filename = "unknown";
        if (!svgfile->path.empty())
        {
            if (set_by_local_path(*svgfile, svgfiles))
                continue;
            // check whether original filename is already in:
            filename = get_file_name(svgfile->path);
        }
        svgfile->path_in_3mf = create_unique_3mf_filepath(filename, svgfiles);
    }
}
} // namespace

bool Plater::export_3mf(const boost::filesystem::path &output_path)
{
    // A process a fault has damaged never writes the user's project; checked again after every dialog below, since
    // the fault can come while one is open
    if (crash::tainted())
        return false;
    // A calibration is never saved as a project
    if (calibration_refuses("export_3mf"))
        return false;
    if (p->model.objects.empty())
    {
        MessageDialog dialog(nullptr, _L("The plater is empty.\nDo you want to save the project?"), _L("Save project"),
                             wxYES_NO);
        if (dialog.ShowModal() != wxID_YES)
            return false;
    }

    wxString path;
    bool export_config = true;
    if (output_path.empty())
    {
        path = p->get_export_file(FT_3MF);
        if (path.empty())
        {
            return false;
        }
    }
    else
    {
        path = from_path(output_path);
        // Save writes the project's name with .3mf and asks nobody: a calibration file of that name is never
        // overwritten. A path from the dialog was tested there.
        if (refuses_calibration_target(output_path))
            return false;
    }

    if (!path.Lower().EndsWith(".3mf") || crash::tainted())
        return false;

    // take care about private data stored into .3mf
    // modify model
    publish(p->model);

    DynamicPrintConfig cfg = wxGetApp().preset_bundle->full_config_secure();
    const std::string path_u8 = into_u8(path);
    wxBusyCursor wait;
    bool full_pathnames = wxGetApp().app_config->get_bool("export_sources_full_pathnames");
    ThumbnailData thumbnail_data;
    ThumbnailsParams thumbnail_params = {{}, false, true, true, true};
    p->generate_thumbnail(thumbnail_data, THUMBNAIL_SIZE_3MF.first, THUMBNAIL_SIZE_3MF.second, thumbnail_params,
                          Camera::EType::Ortho);
    if (crash::tainted())
        return false;
    bool ret = false;
    try
    {
        ret = Luminary::store_3mf(path_u8.c_str(), &p->model, export_config ? &cfg : nullptr, full_pathnames,
                                  &thumbnail_data);
    }
    catch (boost::filesystem::filesystem_error &e)
    {
        const wxString what = _("Unable to save file") + ": " + path_u8 + "\n" + e.code().message();
        MessageDialog dlg(this, what, _("Error saving 3mf file"), wxOK | wxICON_ERROR);
        dlg.ShowModal();
    }
    if (ret)
    {
        // Success
        BOOST_LOG_TRIVIAL(info) << "3MF file exported to " << path;
        // A recovery copy saved under a name the user chose is an ordinary project from here on
        p->recovery_copy_open = false;
        p->recovery_original.clear();
        p->set_project_filename(path);
    }
    else
    {
        // Failure
        const wxString what = DSKY::format_wxstr("%1%: %2%", _L("Unable to save file"), path_u8);
        show_error(this, what);
    }
    return ret;
}

// The counts the crash recovery writes into its restart notice and the restarted instance compares
static Plater::RecoveryCounts count_model(const Model &model)
{
    Plater::RecoveryCounts counts;
    counts.objects = model.objects.size();
    for (const ModelObject *object : model.objects)
    {
        counts.instances += object->instances.size();
        counts.volumes += object->volumes.size();
        for (const ModelVolume *volume : object->volumes)
            counts.triangles += volume->mesh().its.indices.size();
    }
    return counts;
}

void Plater::cancel_slicing_without_waiting()
{
    p->background_process.cancel_without_waiting();
}

bool Plater::write_recovery_copy(const std::string &path, std::string &reason, RecoveryCounts &counts)
{
    // A calibration is never written to a project file, the recovery copy included
    if (p->model.calibration() != nullptr)
    {
        reason = "a calibration is open";
        return false;
    }
    counts = count_model(p->model);
    if (p->model.objects.empty())
    {
        reason = "the project holds no object";
        return false;
    }
    try
    {
        // The copy is the user's own file: SVG sources are stored as they are, and nothing renders a thumbnail
        DynamicPrintConfig cfg = wxGetApp().preset_bundle->full_config_secure();
        const bool full_pathnames = wxGetApp().app_config->get_bool("export_sources_full_pathnames");
        if (!Luminary::store_3mf(path.c_str(), &p->model, &cfg, full_pathnames, nullptr))
        {
            reason = "store_3mf failed";
            return false;
        }
    }
    catch (const boost::filesystem::filesystem_error &e)
    {
        // The message of a file system error names the path; its code does not
        reason = "file system error " + std::to_string(e.code().value());
        return false;
    }
    catch (const std::bad_alloc &)
    {
        reason = "out of memory";
        return false;
    }
    catch (...)
    {
        reason = "exception";
        return false;
    }
    return true;
}

bool Plater::load_recovery_copy(const wxString &copy, const wxString &original, RecoveryCounts &counts)
{
    counts = RecoveryCounts();
    CrashActionNote crash_note(crash::Action::LoadProject);
    Plater::TakeSnapshot snapshot(this,
                                  _L("Load Project") + ": " +
                                      wxString::FromUTF8(into_path(copy).stem().string().c_str()),
                                  UndoRedo::SnapshotType::ProjectSeparator);
    p->reset();

    s_multiple_beds.set_loading_project_flag(true);
    ScopeGuard guard([]() { s_multiple_beds.set_loading_project_flag(false); });

    const std::vector<fs::path> input_paths = {into_path(copy)};
    if (load_files(input_paths).empty())
        return false;
    // The copy's own name, never the original's, so no plain Save replaces the user's project
    p->set_project_filename(copy, false);
    reset_project_dirty_initial_presets();
    wxGetApp().update_saved_preset_from_current_preset();
    update_project_dirty_from_presets();
    p->recovery_copy_open = true;
    p->recovery_original = original;
    // Unsaved, so closing still asks
    set_project_dirty();
    counts = count_model(p->model);
    return true;
}

bool Plater::is_recovery_copy_open() const
{
    return p->recovery_copy_open;
}

void Plater::reload_from_disk()
{
    p->reload_from_disk();
}

void Plater::replace_with_stl()
{
    p->replace_with_stl();
}

void Plater::reload_all_from_disk()
{
    p->reload_all_from_disk();
}

bool Plater::has_toolpaths_to_export() const
{
    return p->preview->get_canvas3d()->has_toolpaths_to_export();
}

void Plater::export_toolpaths_to_obj() const
{
    if (!is_preview_loaded())
        return;

    wxString path = p->get_export_file(FT_OBJ);
    if (path.empty())
        return;

    wxBusyCursor wait;
    p->preview->get_canvas3d()->export_toolpaths_to_obj(into_u8(path).c_str());
}

void Plater::regenerate_active_preview_data()
{
    if (p->background_process.in_flight())
        return;
    if (active_fff_print().invalidate_gcode_export())
        reslice();
}

void Plater::preview_detail_changed()
{
    if (!wxGetApp().is_editor())
    {
        reload_gcode_from_disk();
        return;
    }
    // A slice in flight took the old value when it started: stopped here and started again below. Its
    // cancel event arrives while the new slice runs, so it is dropped.
    const bool was_in_flight = p->background_process.in_flight();
    if (was_in_flight)
        p->background_process.stop();
    bool invalidated = false;
    for (const std::unique_ptr<Print> &print : p->fff_prints)
        invalidated |= print->invalidate_gcode_export();
    if (was_in_flight || (invalidated && p->sidebar_processing_active()))
        reslice();
}

void Plater::reslice()
{
    // With a calibration open nothing is sliced while the plate cannot be rebuilt, and the window's pending edit is
    // committed first, so the values shown are the values sliced
    if (is_calibration_open())
    {
        if (const char *clause = p->calibration_hold_clause())
        {
            p->note_calibration_action_held("reslice", clause);
            return;
        }
        p->take_calibration_pending_edit();
    }

    // There is "invalid data" button instead "slice now"
    if (!is_sliceable(s_print_statuses[s_multiple_beds.get_active_bed()]))
        return;

    // The selection is kept: the Preview draws its bounding box. An open gizmo edits in Prepare, so it is closed.
    p->reset_all_gizmos();

    // Reset preview clipping plane so the slicing shell animation shows full objects
    GCodeViewer &gcode_viewer = p->preview->get_canvas3d()->get_gcode_viewer();
    if (gcode_viewer.get_preview_clip_controller().is_active())
        gcode_viewer.get_preview_clip_controller().deactivate();
    gcode_viewer.reset_preview_clipping_plane();

    // In case a gizmo is in editing mode, refuse to continue
    // and notify user that he should leave it first.
    if (canvas3D()->get_gizmos_manager().is_in_editing_mode(true))
        return;

    // Stop the running (and queued) UI jobs and only proceed if they actually
    // get stopped.
    unsigned timeout_ms = 10000;
    if (!stop_queue(this->get_ui_job_worker(), timeout_ms))
    {
        BOOST_LOG_TRIVIAL(error) << "Could not stop UI job within " << timeout_ms << " milliseconds timeout!";
        return;
    }

    // A reslice is not held back while a G-code export or a host upload is running.
    // bitmask of UpdateBackgroundProcessReturnState
    unsigned int state = this->p->update_background_process(true);
    if (state & priv::UPDATE_BACKGROUND_PROCESS_REFRESH_SCENE)
        this->p->view3D->reload_scene(false);
    // Clear any single-object task so the whole print is sliced.
    this->p->background_process.set_task(PrintBase::TaskParams());
    // Only restarts if the state is valid.
    this->p->restart_background_process(state | priv::UPDATE_BACKGROUND_PROCESS_FORCE_RESTART);

    if ((state & priv::UPDATE_BACKGROUND_PROCESS_INVALID) != 0)
        return;

    bool clean_gcode_toolpaths = true;
    if (p->background_process.running())
    {
        if (wxGetApp().get_mode() == comSimple)
            p->set_action_label(ActionButtonType::Reslice, _L("Slicing") + dots);
        else
        {
            p->set_action_label(ActionButtonType::Reslice, _L("Slice now"));
            p->show_action_buttons(false);
        }
    }
    else if (!p->background_process.empty() && !p->background_process.idle())
        p->show_action_buttons(true);
    else
        clean_gcode_toolpaths = false;

    if (clean_gcode_toolpaths)
        reset_gcode_toolpaths();

    p->preview->reload_print();
}

void Plater::reslice_until_step_inner(int step, const ModelObject &object, bool postpone_error_messages)
{
    // With a calibration open nothing is sliced while the plate cannot be rebuilt
    if (is_calibration_open())
        if (const char *clause = p->calibration_hold_clause())
        {
            p->note_calibration_action_held("reslice_step", clause);
            return;
        }
    // A reslice is not held back while a G-code export or a host upload is running.
    // bitmask of UpdateBackgroundProcessReturnState
    unsigned int state = this->p->update_background_process(true, postpone_error_messages);
    if (state & priv::UPDATE_BACKGROUND_PROCESS_REFRESH_SCENE)
        this->p->view3D->reload_scene(false);

    if (this->p->background_process.empty() || (state & priv::UPDATE_BACKGROUND_PROCESS_INVALID))
        // Nothing to do on empty input or invalid configuration.
        return;

    // Limit calculation to the single object only.
    PrintBase::TaskParams task;
    task.single_model_object = object.id();
    // If the background processing is not enabled, calculate supports just for the single instance.
    // Otherwise calculate everything, but start with the provided object.
    if (!this->p->background_processing_enabled())
    {
        task.single_model_instance_only = true;
        task.to_object_step = step;
    }
    this->p->background_process.set_task(task);
    // and let the background processing start.
    this->p->restart_background_process(state | priv::UPDATE_BACKGROUND_PROCESS_FORCE_RESTART);
}

void Plater::reslice_FFF_until_step(PrintObjectStep step, const ModelObject &object, bool postpone_error_messages)
{
    this->reslice_until_step_inner(PrintObjectStep(step), object, postpone_error_messages);
}

void Plater::printables_to_connect_gcode(const std::string & /*url*/) {}

std::optional<PrintHostJob> Plater::get_connect_print_host_job(bool /*multiple_beds*/)
{
    return std::nullopt;
}

void Plater::connect_gcode() {}

void Plater::connect_gcode_all() {}

// Runs one Export to Script call on the GUI job worker, so a slow or hung export script never blocks the
// UI: the job's cancel button interrupts the script and the preprocessing time limit applies. The job
// owns a copy of the G-code text, so a re-slice started meanwhile cannot pull the buffer from under it.
class ExportScriptJob : public Job
{
public:
    // on_success runs on the UI thread at the job's end where the script succeeded
    ExportScriptJob(std::string script_path, std::string gcode_text, std::string output_filename,
                    double timeout_seconds, std::function<void()> on_success)
        : m_script_path(std::move(script_path))
        , m_gcode_text(std::move(gcode_text))
        , m_output_filename(std::move(output_filename))
        , m_timeout_s(timeout_seconds)
        , m_on_success(std::move(on_success))
    {
    }

    void process(Ctl &ctl) override
    {
        ctl.update_status(0, _u8L("Exporting G-code via script"));
        ExportScriptResult result = run_export_script(
            m_script_path, m_gcode_text, m_output_filename, [&ctl]() { return ctl.was_canceled(); }, m_timeout_s);
        if (!result.success && !ctl.was_canceled())
            throw Luminary::ExportError(result.error_message);
        ctl.update_status(100, _u8L("G-code exported via script"));
    }

    void finalize(bool canceled, std::exception_ptr &eptr) override
    {
        if (eptr)
        {
            try
            {
                std::rethrow_exception(eptr);
            }
            catch (const std::exception &e)
            {
                show_error(nullptr, e.what());
            }
            eptr = nullptr;
        }
        else if (!canceled)
        {
            if (m_on_success)
                m_on_success();
            wxGetApp().plater()->get_notification_manager()->push_notification(
                NotificationType::CustomNotification, NotificationManager::NotificationLevel::RegularNotificationLevel,
                _u8L("G-code exported via script successfully"));
        }
    }

private:
    std::string m_script_path;
    std::string m_gcode_text;
    std::string m_output_filename;
    double m_timeout_s;
    std::function<void()> m_on_success;
};

void Plater::export_to_script()
{
    // With a calibration open only a finished slice of the test as it now stands is exported
    if (!calibration_output_gate())
        return;
    if (p->model.objects.empty())
        return;

    const DynamicPrintConfig &config = wxGetApp().preset_bundle->prints.get_edited_preset().config;
    if (!config.has("export_script_enabled") || !config.opt_bool("export_script_enabled"))
        return;

    auto script_opt = config.option<ConfigOptionString>("export_script");
    if (!script_opt || script_opt->value.empty())
    {
        show_error(this, _L("No export script configured. Set a script path in Print Settings > Output options."));
        return;
    }

    std::string script_path = script_opt->value;
    if (!boost::filesystem::exists(script_path))
    {
        show_error(this, DSKY::format(_L("Export script not found: %1%"), script_path));
        return;
    }

    // Generate the output filename from the configured output_filename_format
    std::string output_filename;
    try
    {
        const auto default_output = get_default_output_file();
        if (default_output)
            output_filename = default_output->filename().string();
    }
    catch (...)
    {
    }
    if (output_filename.empty())
        output_filename = "output.gcode";

    if (!get_ui_job_worker().is_idle())
    {
        show_error(this, _L("Another export job is currently running."));
        return;
    }
    std::string gcode_text;
    try
    {
        gcode_text = p->background_process.copy_gcode_text();
    }
    catch (const std::exception &e)
    {
        show_error(this, e.what());
        return;
    }
    // A test's run is made now from the print that made the text and added to its list where the script succeeds: a
    // commit, a slice or a new project may come while the script runs
    std::function<void()> on_success;
    if (std::optional<Luminary::CalibrationRun> run = p->make_calibration_run(gcode_text, output_filename))
        on_success = [this, run = std::move(*run)]()
        {
            p->append_calibration_run(run);
        };
    replace_job(get_ui_job_worker(),
                std::make_unique<ExportScriptJob>(script_path, std::move(gcode_text), output_filename,
                                                  p->background_process.preprocessing_timeout_seconds(),
                                                  std::move(on_success)));
}

void Plater::send_gcode()
{
    // With a calibration open only a finished slice of the test as it now stands is sent, and nothing is asked of the
    // host or of the password store before
    if (!calibration_output_gate())
        return;
    // if physical_printer is selected, send gcode for this printer
    DynamicPrintConfig *physical_printer_config =
        wxGetApp().preset_bundle->physical_printers.get_selected_printer_config();
    if (!physical_printer_config || p->model.objects.empty())
        return;

    // An invalid print ends Send before the stored password is read or the host is asked anything. The update applies a
    // setting changed in the last 100 ms first; an unchanged, invalid print returns from it before it says so, so the
    // print is asked itself.
    p->update_restart_background_process(false, false);
    if (!p->background_process.empty())
        if (const std::string error = p->background_process.validate(); !error.empty())
        {
            DBG_COUNT_LOAD("SEND_REFUSED_INVALID");
            // With a calibration open the test's notice is the one voice
            if (!is_calibration_open())
                p->notification_manager->push_validate_error_notification(error);
            return;
        }

    // The upload carries the password the system store holds; the selected printer's own config keeps
    // "stored", so a later save or config bundle export never writes the password
    const std::string printer_name = wxGetApp().preset_bundle->physical_printers.get_selected_printer().name;
    DynamicPrintConfig request_config = PhysicalPrinter::with_stored_credentials(
        *physical_printer_config,
        [&printer_name](std::string &user, std::string &password)
        {
            // The stored password is read: counted whoever answers, the test hooks' stand-in too
            DBG_COUNT_LOAD("PRINTHOST_PASSWORD_READ");
#ifdef PREFLIGHT_TEST_HOOKS
            // The stand-in asks the system's store nothing: the request goes without credentials
            if (calibration_test_no_password_store())
                return false;
#endif
            return load_secret(printer_name, "printhost_password", user, password);
        });
    send_gcode_inner(&request_config);
}

std::string Plater::get_upload_filename()
{
    // With a calibration open only a finished slice of the test as it now stands is named for an upload
    if (!calibration_output_gate())
        return {};
    // Obtain default output path
    fs::path default_output_file;
    try
    {
        // Update the background processing, so that the placeholder parser will get the correct values for the ouput file template.
        // Also if there is something wrong with the current configuration, a pop-up dialog will be shown and the export will not be performed.
        unsigned int state = this->p->update_restart_background_process(false, false);
        if (state & priv::UPDATE_BACKGROUND_PROCESS_INVALID)
            return {};
        default_output_file = this->p->background_process.output_filepath_for_project(
            into_path(get_project_filename(".3mf")));
    }
    catch (const Luminary::PlaceholderParserError &ex)
    {
        // Show the error with monospaced font.
        show_error(this, ex.what(), true);
        return {};
    }
    catch (const std::exception &ex)
    {
        show_error(this, ex.what(), false);
        return {};
    }
    default_output_file = p->calibration_default_output(
        fs::path(Luminary::fold_utf8_to_ascii(default_output_file.string())));

    return default_output_file.filename().string();
}

// ---- the plate of a calibration test

const char *Plater::priv::calibration_hold_clause() const
{
    bool dragging = view3D->is_dragging();
#ifdef PREFLIGHT_TEST_HOOKS
    dragging = dragging || calibration_test_drag;
#endif
    if (dragging)
        return "drag";
    // A drag is reported only once the pointer has moved, so a button held on the 3D view may be the start of one
    const wxMouseState mouse = wxGetMouseState();
    if (mouse.LeftIsDown() || mouse.MiddleIsDown() || mouse.RightIsDown())
    {
        const wxWindow *canvas = view3D->get_wxglcanvas();
        if (canvas != nullptr &&
            (wxWindow::GetCapture() == canvas || wxFindWindowAtPoint(wxGetMousePosition()) == canvas))
            return "button";
    }
    // The mark of an arrange drops when the worker is next found idle: a cancelled job may run neither of its
    // callbacks. The worker is idle while a job's end runs, so the update of an arrange's end is not held.
    if (calibration_arrange_running)
    {
        if (m_worker.is_idle())
            calibration_arrange_running = false;
        else
            return "job";
    }
    if (m_prevent_snapshots > 0)
        return "snapshot";
    return nullptr;
}

void Plater::priv::note_calibration_held_update(const char *clause)
{
    // A stretch of held updates is counted once, not every tick of it. The one held update of every undo and redo,
    // which the clause snapshot holds, is not counted; a stretch it began is counted where another clause holds it.
    if (!calibration_held_stretch)
    {
        calibration_held_stretch = true;
        calibration_held_stretch_counted = false;
    }
    if (calibration_held_stretch_counted || std::string(clause) == "snapshot")
        return;
    calibration_held_stretch_counted = true;
    DBG_COUNT_LOAD("CAL_UPDATE_HELD");
    calibration_held_reason = clause;
    dbg_log(DBG_ALL, 0., "CALLOCK", "UPDATE_HELD clause=%s", clause);
}

void Plater::priv::update_calibration_plate(const DynamicPrintConfig &full_config)
{
    const Luminary::CalibrationPtr before = model.calibration();
    const std::set<unsigned int> selected = get_selection().get_object_idxs();

    // A held commit is taken
    Luminary::CalibrationCommitted committed = before->committed();
    bool committed_changed = false;
    if (calibration_held_commit)
    {
        committed_changed = *calibration_held_commit != committed;
        committed = std::move(*calibration_held_commit);
        calibration_held_commit.reset();
        // The window's rows show the member's values again, not the held ones
        raise_calibration_rows();
    }

    // A plate that holds a test holds nothing else: an object the test does not own came round the lock and is
    // removed, and the first of them in the model's order names the breach
    std::string breach;
    for (size_t idx = model.objects.size(); idx-- > 0;)
        if (!before->owns(model.objects[idx]->id()))
        {
            breach = std::string(Luminary::CalibrationCode::foreign_object) + " " +
                     Luminary::calibration_token(model.objects[idx]->name);
            model.delete_object(idx);
        }

    // A change the lock forbids, made round it, is the first fact in which the plate differs from its seal
    if (breach.empty())
        breach = Luminary::calibration_seal_difference(calibration_seal,
                                                       Luminary::calibration_plate_seal(model, *before));
    if (!breach.empty())
    {
        // The plate is built again from the member, which puts every object back as built and keeps its place
        DBG_COUNT_LOAD("CAL_LOCK_BROKEN");
        calibration_breach_reason = breach;
        dbg_log(DBG_ALL, 0., "CALLOCK", "LOCK_BROKEN reason=%s", breach.c_str());
        for (CustomGCode::Info &info : model.get_custom_gcode_per_print_z_vector())
            info.gcodes.clear();
        model.set_calibration(Luminary::calibration_marked_for_rebuild(*before));
    }

    // The test resolved again against the presets, and built where its build part changed. Where a guard of the
    // resolver or of the builder rose, the member stored is a guard's, and the notice gives it the guard's sentence.
    const uint64_t resolver_guard = registered_counter("CAL_RESOLVER_GUARD");
    const uint64_t builder_guard = registered_counter("CAL_BUILDER_GUARD");
    // The test's file, from which the update takes the copy in force for these presets and this build
    const bool built = Luminary::update_calibration(model, model.calibration()->file_ptr(), committed, full_config);
    calibration_guard_rose = registered_counter("CAL_RESOLVER_GUARD") != resolver_guard ||
                             registered_counter("CAL_BUILDER_GUARD") != builder_guard;

    // A breach is shown and sealed in the update that found it, whether or not it built, so it is counted once; the
    // member stays marked, and the first update whose causes stop no build builds
    const bool shown = built || !breach.empty();
    if (shown)
        show_calibration_plate(selected);
    // No snapshot of a plate built from other values, or of the plate before a breach, can be reached by an undo
    if (shown || committed_changed)
        reset_calibration_undo();

    const Luminary::CalibrationPtr &after = model.calibration();
    if (after == nullptr)
        return;
    // The scene's keys follow the test's print overrides; the timer this arms is stopped by the update that called it
    if (after->resolved().print_overrides != before->resolved().print_overrides)
        q->on_config_change(wxGetApp().preset_bundle->full_config());
    // The six surfaces merge the new member once the update has applied it, at the update's end
    if (after != before)
        calibration_fields_owed = true;
}

void Plater::priv::show_calibration_plate(const std::set<unsigned int> &selected)
{
    // The list is filled by functions that write no model
    ObjectList *list = sidebar->obj_list();
    list->delete_all_objects_from_list();
    for (size_t idx = 0; idx < model.objects.size(); ++idx)
        list->add_object_to_list(idx, false);
    view3D->reload_scene(false);
    // The selection by each object's place in the list, so an open Move tool stays open
    Selection &selection = get_selection();
    selection.clear();
    for (const unsigned int idx : selected)
        if (idx < model.objects.size())
            selection.add_object(idx, false);
    list->update_selections();
    take_calibration_seal();
    keep_calibration_places();
}

void Plater::priv::take_calibration_seal()
{
    if (const Luminary::CalibrationPtr &calibration = model.calibration(); calibration != nullptr)
        calibration_seal = Luminary::calibration_plate_seal(model, *calibration);
}

bool Plater::priv::calibration_seal_whole() const
{
    const Luminary::CalibrationPtr &calibration = model.calibration();
    return calibration != nullptr && Luminary::calibration_plate_seal(model, *calibration) == calibration_seal;
}

void Plater::priv::reset_calibration_undo()
{
    // With snapshots suppressed the separator would not be taken, and a bare clear leaves the first move after it
    // with no undo: the stack is left as it is
    if (m_prevent_snapshots > 0)
    {
        DBG_COUNT_LOAD("CAL_UNDO_RESET_SUPPRESSED");
        dbg_log(DBG_ALL, 0., "CALLOCK", "UNDO_RESET_SUPPRESSED");
        return;
    }
    // The separator is no edit of the user's, and the crash report's actions do not note it
    Plater::CrashActionNote crash_note(crash::Action::EditOther, false);
    m_undo_redo_stack_main.clear();
    take_snapshot(q->calibration_title(), UndoRedo::SnapshotType::ProjectSeparator);
}

void Plater::priv::make_calibration_notice(const std::string &first_bed_error)
{
    calibration_notice_now.clear();
    const Luminary::CalibrationPtr &calibration = model.calibration();
    if (calibration == nullptr)
        return;
    // One voice: the notice says why the test cannot slice, so a validation notification left by an earlier
    // project is closed whatever the validation returned
    notification_manager->close_notification_of_type(NotificationType::ValidateError);
    std::vector<Luminary::CalibrationCause> causes = fff_prints.front()->calibration_causes();
    // A first bed that holds none of the test's objects carries no member, so its print names no cause: the
    // member's own causes make the notice, and the print's refusal follows as its last line
    const bool from_member = causes.empty() && !calibration->causes().empty();
    if (from_member)
        causes = calibration->causes();
    if (causes.empty())
    {
        // A refusal that is none of the test's causes, such as a tower wholly off every bed, is one line word for word
        if (!first_bed_error.empty())
            calibration_notice_now.push_back({Luminary::CalibrationCause{}, first_bed_error});
        return;
    }
    // A foreign object is named by its own name, which the check's causes carry only as a token
    std::vector<Luminary::CalibrationCheckObject> objects;
    for (const ModelObject *object : model.objects)
    {
        const size_t printable = size_t(std::count_if(object->instances.begin(), object->instances.end(),
                                                      [](const ModelInstance *instance)
                                                      { return instance->printable; }));
        objects.push_back({object->id(), object->name, printable, 0});
    }
    calibration_notice_now = Luminary::calibration_notice_lines(*calibration, causes, objects,
                                                                q->calibration_language(), calibration_guard_rose);
    if (from_member && !first_bed_error.empty())
        calibration_notice_now.push_back({Luminary::CalibrationCause{}, first_bed_error});
}

void Plater::priv::finish_calibration_update(const std::string &first_bed_error)
{
    const bool had_notice = !calibration_notice_now.empty();
    make_calibration_notice(first_bed_error);
    show_calibration_errors();
    if (calibration_fields_owed)
    {
        calibration_fields_owed = false;
        refresh_calibration_fields();
    }
    if (model.calibration() == nullptr)
        return;
    // The window's rows are built again from the notice and the presets as the update left them
    raise_calibration_rows();
    // A test that had no notice and now has one shows its window again, unfolded; hidden again, it stays hidden
    if (!had_notice && !calibration_notice_now.empty())
        send_calibration_window(Luminary::CalibrationWindowEventKind::TurnedInvalid);
}

namespace
{
// A link with nowhere to land, counted with why. Every such link is counted here, whether the window's or an error
// notification's
void note_calibration_link_no_target(const std::string &key_token, const char *reason)
{
    DBG_COUNT_LOAD("CAL_LINK_NO_TARGET");
    dbg_log(DBG_ALL, 0., "CALLOCK", "LINK_NO_TARGET key=%s reason=%s", key_token.c_str(), reason);
}
} // namespace

void Plater::priv::show_calibration_errors()
{
    const Luminary::CalibrationPtr &calibration = model.calibration();
    // The first bed's print is empty where none of the plate's objects stands on that bed
    const std::vector<Luminary::CalibrationErrorLine> lines =
        calibration != nullptr && !calibration_notice_now.empty()
            ? Luminary::calibration_error_lines(*calibration, background_full_config(), calibration_notice_now,
                                                fff_prints.front()->empty())
            : std::vector<Luminary::CalibrationErrorLine>();
    // Compared whole, the link among them: a line whose link changed is another line
    if (lines == calibration_errors_now)
        return;
    const auto holds =
        [](const std::vector<Luminary::CalibrationErrorLine> &list, const Luminary::CalibrationErrorLine &line)
    {
        return std::find(list.begin(), list.end(), line) != list.end();
    };
    for (const Luminary::CalibrationErrorLine &line : calibration_errors_now)
        if (!holds(lines, line))
            notification_manager->close_calibration_error_notification(line.text);
    // The later lines are raised first, so that the notice's first line stands on top. A line that stays is not raised
    // again, which would move it above the others.
    for (auto line = lines.rbegin(); line != lines.rend(); ++line)
    {
        if (holds(calibration_errors_now, *line))
            continue;
        // The click comes while the notifications are drawn, where nothing may be committed, so the call is queued on
        // the plater; a plater deleted first takes it with it
        const auto clicked = [this, text = line->text](wxEvtHandler *)
        {
            q->CallAfter([this, text]() { open_calibration_error_link(text); });
            return false;
        };
        notification_manager->push_calibration_error_notification(line->text, line->link_text, clicked);
        DBG_COUNT_LOAD("CAL_ERROR_RAISED");
        dbg_log(DBG_ALL, 0., "CALLOCK", "ERROR_RAISED link=%s",
                line->link ? Luminary::calibration_token(line->link->key).c_str() : "none");
    }
    calibration_errors_now = lines;
}

void Plater::priv::open_calibration_error_link(const std::string &text)
{
    if (model.calibration() == nullptr)
    {
        note_calibration_link_no_target("none", "closed");
        return;
    }
    // The link is the one the kept line of that text has now, which the click carries no copy of
    const auto line = std::find_if(calibration_errors_now.begin(), calibration_errors_now.end(),
                                   [&text](const Luminary::CalibrationErrorLine &kept) { return kept.text == text; });
    if (line == calibration_errors_now.end() || !line->link)
    {
        note_calibration_link_no_target("none", "no_line");
        return;
    }
    // Copied before the commit, whose update can change the kept lines
    const Luminary::CalibrationRowLink link = *line->link;
    // The pending edit is committed before the jump where the plate can be rebuilt, as a change of view commits it
    if (q->calibration_can_rebuild())
        take_calibration_pending_edit();
    q->jump_to_calibration_link(link);
}

void Plater::priv::note_calibration_action_held(const char *action, const char *clause)
{
    DBG_COUNT_LOAD("CAL_ACTION_HELD");
    calibration_held_reason = clause;
    dbg_log(DBG_ALL, 0., "CALLOCK", "ACTION_HELD action=%s clause=%s", action, clause);
}

void Plater::priv::keep_calibration_places()
{
    calibration_kept_places.clear();
    const Luminary::CalibrationPtr &calibration = model.calibration();
    if (calibration == nullptr)
        return;
    for (const ModelObject *object : model.objects)
        if (calibration->owns(object->id()))
            for (const ModelInstance *instance : object->instances)
                calibration_kept_places[instance->id()] = Vec2d(instance->get_offset().x(), instance->get_offset().y());
}

bool Plater::priv::calibration_off_first_bed()
{
    const Luminary::CalibrationPtr &calibration = model.calibration();
    if (calibration == nullptr)
        return false;
    // Each instance's bed as the print volume state gives it; one that stands on no bed is no other bed's
    update_print_volume_state();
    const std::map<ObjectID, int> &beds = s_multiple_beds.get_inst_map();
    bool off = false;
    // Only an instance that moved is judged: one that stands where it was kept refuses nothing, whatever bed it is on
    for (const ModelObject *object : model.objects)
        if (calibration->owns(object->id()))
            for (const ModelInstance *instance : object->instances)
            {
                const Vec3d offset = instance->get_offset();
                const auto kept = calibration_kept_places.find(instance->id());
                const bool moved = kept == calibration_kept_places.end() || offset.x() != kept->second.x() ||
                                   offset.y() != kept->second.y();
                if (const auto bed = beds.find(instance->id()); moved && bed != beds.end() && bed->second != 0)
                    off = true;
            }
    if (!off)
    {
        keep_calibration_places();
        // An update of the print volume state that changed the count of beds made the last bed active
        s_multiple_beds.set_active_bed(0);
        return false;
    }
    // Every instance of the test back where it last stood, its Z as it is
    for (ModelObject *object : model.objects)
        if (calibration->owns(object->id()))
            for (ModelInstance *instance : object->instances)
                if (const auto kept = calibration_kept_places.find(instance->id());
                    kept != calibration_kept_places.end())
                    instance->set_offset(Vec3d(kept->second.x(), kept->second.y(), instance->get_offset().z()));
    update_print_volume_state();
    s_multiple_beds.set_active_bed(0);
    return true;
}

void Plater::priv::arrange_calibration()
{
    const Luminary::CalibrationPtr calibration = model.calibration();
    if (calibration == nullptr)
        return;
    // Both ways a press can move nothing are counted at this one site
    const auto not_laid = [](const char *reason)
    {
        DBG_COUNT_LOAD("CAL_ARRANGE_NOT_LAID");
        dbg_log(DBG_ALL, 0., "CALLOCK", "ARRANGE_NOT_LAID reason=%s", reason);
    };
    // A test with no bands cannot be built and has no places. This is asked before can_arrange(), which greys the
    // button for such a test, so the A key and the test hook's press are counted.
    if (calibration->resolved().bands.empty())
    {
        not_laid("no_bands");
        return;
    }
    // A job runs or a tool is open, the Move tool among them: nothing happens, as in any project
    if (!can_arrange())
        return;
    // The places the builder gives the objects, in the order of the test's object ids. Where the plate does not hold
    // one object with an instance for each id, nothing is written: the next update's seal check repairs the plate.
    const std::vector<Vec2d> places = Luminary::calibration_places(calibration->resolved());
    const std::vector<ObjectID> &ids = calibration->object_ids();
    std::vector<ModelInstance *> instances;
    if (places.size() == ids.size())
        for (const ObjectID &id : ids)
        {
            const auto found = std::find_if(model.objects.begin(), model.objects.end(),
                                            [&id](const ModelObject *object) { return object->id() == id; });
            if (found == model.objects.end() || (*found)->instances.empty())
                break;
            instances.push_back((*found)->instances.front());
        }
    if (places.size() != ids.size() || instances.size() != ids.size())
    {
        not_laid("plate");
        return;
    }
    // A press with every object at its place changes nothing and takes no step of undo
    size_t moved = 0;
    for (size_t k = 0; k < instances.size(); ++k)
    {
        const Vec3d offset = instances[k]->get_offset();
        if (offset.x() != places[k].x() || offset.y() != places[k].y())
            ++moved;
    }
    dbg_log(DBG_ALL, 0., "CALLOCK", "ARRANGE_LAID moved=%zu", moved);
    if (moved == 0)
        return;
    // One step of undo under the arrange job's own name, taken before anything is written
    take_snapshot(_L("Arrange"));
    for (size_t k = 0; k < instances.size(); ++k)
    {
        instances[k]->set_offset(Vec3d(places[k].x(), places[k].y(), instances[k]->get_offset().z()));
        instances[k]->get_object()->invalidate_bounding_box();
    }
    keep_calibration_places();
    // The plate shown as at the end of an arrange job
    s_multiple_beds.update_shown_beds(model, q->build_volume());
    q->canvas3D()->check_volumes_outside_state();
    update(static_cast<unsigned int>(UpdateParams::FORCE_FULL_SCREEN_REFRESH));
    wxGetApp().obj_manipul()->set_dirty();
}

bool Plater::priv::end_calibration()
{
    const bool was_open = model.calibration() != nullptr;
    model.set_calibration(nullptr);
    calibration_held_commit.reset();
    calibration_pending_edit.reset();
    calibration_seal.clear();
    calibration_notice_now.clear();
    // The test's error notifications close with it
    show_calibration_errors();
    calibration_guard_rose = false;
    calibration_arrange_running = false;
    calibration_held_stretch = false;
    calibration_held_stretch_counted = false;
    calibration_fields_owed = false;
    calibration_kept_places.clear();
    // What the window showed of the test: another test's open is no commit, so none of it carries over
    calibration_not_restored.clear();
    calibration_restored_run = 0;
    calibration_measured.clear();
    calibration_runs_read.reset();
    // A wait for the list's lock ends with the test, and the next test's list starts with no run shown
    end_calibration_runs_wait();
    calibration_runs_last.clear();
    calibration_run_taken = 0;
    calibration_default_name.clear();
    if (was_open)
    {
        raise_calibration_rows();
        // The pending edit ends with the test, and so does the window's field in edit
        send_calibration_window(Luminary::CalibrationWindowEventKind::PendingTaken);
    }
    return was_open;
}

void Plater::priv::redraw_calibration_window()
{
    if (GLCanvas3D *canvas = get_current_canvas3D(); canvas != nullptr)
    {
        canvas->set_as_dirty();
        canvas->request_extra_frame();
    }
}

void Plater::priv::on_canvas_kill_focus(wxFocusEvent &evt)
{
    evt.Skip();
    // Queued on the plater, never on the application: a plater deleted first takes its pending calls with it
    const wxWindow *canvas = dynamic_cast<const wxWindow *>(evt.GetEventObject());
    q->CallAfter([this, canvas]() { take_calibration_edit_after_focus_loss(canvas); });
}

void Plater::priv::take_calibration_edit_after_focus_loss(const wxWindow *canvas)
{
    const bool pending = calibration_pending_edit.has_value();
    const auto kept = [pending](const char *reason)
    {
        if (!pending)
            return;
        DBG_COUNT_LOAD("CAL_KEYBOARD_KEPT");
        dbg_log(DBG_ALL, 0., "CALLOCK", "KEYBOARD_KEPT reason=%s", reason);
    };
    // The frame's teardown has run: no update of this plater runs any more
    if (wxGetApp().plater() != q)
    {
        kept("closing");
        return;
    }
    if (model.calibration() == nullptr)
        return;
    // A modal dialog's opening commits nothing; a modal that ends away from the canvas leaves the edit pending
    if (calibration_modal_shown(main_frame))
    {
        kept("modal");
        return;
    }
    // Leaving for another application ends no edit: the field takes the keys again with the frame
    if (!wxGetApp().IsActive())
    {
        kept("inactive");
        return;
    }
    // The keyboard came back to the canvas before the call ran
    if (wxWindow::FindFocus() == canvas)
    {
        kept("returned");
        return;
    }
    // Committed as Slice commits it; between frames ImGui reports the field no ending, so it is ended here
    take_calibration_pending_edit();
    // A run's field keeps its text in the window, not as a pending edit, so the window ends it as a field left
    if (!calibration_window_quiet)
        calibration_window.leave_run_field(*q);
    ImGuiPureWrap::left_inputs();
    redraw_calibration_window();
    // Counted by the edit that was pending, not by whether a value changed
    if (pending)
    {
        DBG_COUNT_LOAD("CAL_KEYBOARD_LEFT");
        dbg_log(DBG_ALL, 0., "CALLOCK", "KEYBOARD_LEFT");
    }
}

void Plater::priv::show_calibration_plater_tab()
{
    MainFrame *frame = wxGetApp().mainframe;
    const ModernTabBar *tab_bar = frame != nullptr ? frame->m_modern_tabbar : nullptr;
    if (tab_bar == nullptr || tab_bar->IsSelected(ModernTabBar::TAB_PREPARE) ||
        tab_bar->IsSelected(ModernTabBar::TAB_PREVIEW))
        return;
    // The 3D or Preview view is left as it is
    frame->select_tab(size_t(0));
}

void Plater::priv::send_calibration_window(Luminary::CalibrationWindowEventKind kind)
{
    if (calibration_window_quiet)
        return;
    Luminary::CalibrationWindowEvent event;
    event.kind = kind;
    calibration_window.handle(*q, event);
    redraw_calibration_window();
}

void Plater::priv::raise_calibration_rows()
{
    ++calibration_rows_changes;
    if (GLCanvas3D *canvas = get_current_canvas3D(); canvas != nullptr)
        canvas->set_as_dirty();
}

bool Plater::priv::take_calibration_pending_edit()
{
    const bool pending = calibration_pending_edit.has_value();
    const bool committed = q->commit_calibration_edit();
    // After the commit the field is no longer in edit, whoever committed
    if (pending)
        send_calibration_window(Luminary::CalibrationWindowEventKind::PendingTaken);
    return committed;
}

void Plater::priv::push_calibration_note(const std::string &text)
{
    calibration_note_text = text;
    notification_manager->push_notification(NotificationType::CalibrationNote,
                                            NotificationManager::NotificationLevel::WarningNotificationLevel, text);
}

const std::vector<Luminary::CalibrationRun> &Plater::priv::calibration_test_runs()
{
    static const std::vector<Luminary::CalibrationRun> none;
    const Luminary::CalibrationPtr &calibration = model.calibration();
    if (calibration == nullptr)
        return none;
    if (calibration_runs_read)
        return *calibration_runs_read;
    // While another preFlight holds the list, the timer makes the attempts and the list keeps what it last showed
    if (!calibration_runs_timer.IsRunning())
        read_calibration_runs();
    return calibration_runs_read ? *calibration_runs_read : calibration_runs_last;
}

// The note of a Runs list that could not be read, with the sentence of its word
static std::string calibration_runs_unread_text(const std::string &why)
{
    // TRN: A notification of the calibration window. %1% is a sentence that gives the cause.
    return format(_u8L("The Runs list could not be read. %1%"), Luminary::calibration_run_cause_text(why));
}

bool Plater::priv::read_calibration_runs()
{
    const Luminary::CalibrationPtr &calibration = model.calibration();
    if (calibration == nullptr)
        return false;
    // Read once for the test, and again after each append and delete: the window takes its rows many times, and a list
    // that cannot be read is counted where it is read. Each object of a test has its own list, under the id of the
    // test with that object.
    const std::string test = Luminary::calibration_offering_id(calibration->recipe());
    std::string why;
    std::vector<Luminary::CalibrationRun> runs = Luminary::calibration_runs_load(calibration_runs_folder().string(),
                                                                                 test, &why, false);
    if (why == "lock")
    {
        const auto now = std::chrono::steady_clock::now();
        if (!calibration_runs_wait_began)
        {
            // The frame never waits for another preFlight's lock: the timer tries again at each tick
            calibration_runs_wait_test = test;
            calibration_runs_wait_began = now;
            calibration_runs_wait_noted = false;
            DBG_COUNT_LOAD("CAL_RUN_LIST_WAITED");
            dbg_log(DBG_ALL, 0., "CALLOCK", "RUN_LIST_WAITED");
            calibration_runs_timer.Start(100, wxTIMER_CONTINUOUS);
        }
        else if (!calibration_runs_wait_noted && now - *calibration_runs_wait_began >= std::chrono::seconds(2))
        {
            // Held as long as a read that waits would have waited: counted and said as that read's failure is, once
            // for the wait, while the timer goes on trying
            calibration_runs_wait_noted = true;
            Luminary::calibration_runs_list_unread("lock");
            note_calibration_runs_unread(test, why);
        }
        return false;
    }
    const bool lock_noted = calibration_runs_wait_noted;
    end_calibration_runs_wait();
    calibration_runs_read = std::move(runs);
    calibration_runs_last = *calibration_runs_read;
    if (why.empty())
    {
        if (calibration_unread_noted_test == test)
        {
            // The note of the lock is closed once the list is read, where it is still the one shown
            if (lock_noted && calibration_note_text == calibration_runs_unread_text("lock") &&
                notification_manager->is_notification_shown(NotificationType::CalibrationNote))
                notification_manager->close_notification_of_type(NotificationType::CalibrationNote);
            calibration_unread_noted_test.clear();
            calibration_unread_noted_word.clear();
        }
    }
    else
    {
        // The Runs section then reads as for a test with no run, until the next export or delete
        note_calibration_runs_unread(test, why);
    }
    return true;
}

void Plater::priv::retry_calibration_runs()
{
    const Luminary::CalibrationPtr &calibration = model.calibration();
    if (calibration == nullptr)
    {
        end_calibration_runs_wait();
        return;
    }
    // Another test opened since the wait began: the runs shown were not its own, and its own list is read when the
    // window next takes its rows
    if (Luminary::calibration_offering_id(calibration->recipe()) != calibration_runs_wait_test)
    {
        end_calibration_runs_wait();
        calibration_runs_last.clear();
        raise_calibration_rows();
        return;
    }
    if (!read_calibration_runs())
        return;
    raise_calibration_rows();
    redraw_calibration_window();
}

void Plater::priv::end_calibration_runs_wait()
{
    calibration_runs_timer.Stop();
    calibration_runs_wait_test.clear();
    calibration_runs_wait_began.reset();
    calibration_runs_wait_noted = false;
}

void Plater::priv::note_calibration_runs_unread(const std::string &test, const std::string &why)
{
    if (calibration_unread_noted_test == test && calibration_unread_noted_word == why)
        return;
    calibration_unread_noted_test = test;
    calibration_unread_noted_word = why;
    push_calibration_note(calibration_runs_unread_text(why));
}

GCodeObject *Plater::priv::finished_gcode_text()
{
    GCodeProcessorResult *result = background_process.get_gcode_result();
    return result != nullptr ? result->gcode_object : nullptr;
}

void Plater::priv::stamp_calibration_run()
{
    const Luminary::CalibrationPtr &calibration = model.calibration();
    if (calibration == nullptr)
        return;
    // A preprocessing script writes the finished text and may have dropped the run's line: no number is taken
    GCodeObject *text = finished_gcode_text();
    const std::optional<size_t> field = text != nullptr ? Luminary::calibration_run_field(text->text_buffer())
                                                        : std::nullopt;
    if (!field)
    {
        note_calibration_stamp_missed("line");
        return;
    }
    // A text that holds a number keeps it: a second exit of the same slice is the same run
    if (Luminary::calibration_run_in(text->text_buffer()) != 0)
        return;
    std::string why;
    const std::string test = Luminary::calibration_offering_id(calibration->recipe());
    const std::optional<uint64_t> number = Luminary::calibration_runs_take_number(calibration_runs_folder().string(),
                                                                                  test, &why);
    if (!number)
    {
        note_calibration_run_not_recorded(why);
        return;
    }
    calibration_run_taken = *number;
    // The ten digits in the place of the zeros, the text's size unchanged, so nothing that counts lines or bytes moves
    const std::string digits = Luminary::calibration_run_digits(*number);
    if (digits.empty() || !text->overwrite(*field, digits))
        note_calibration_stamp_missed("digits");
}

// The text of the one note of a run that the list does not hold, with the sentence of its cause
static std::string calibration_run_not_added_text(const std::string &word)
{
    // TRN: A notification of the calibration window. %1% is a sentence that gives the cause.
    const std::string text = format(_u8L("This run could not be added to the Runs list. %1%"),
                                    Luminary::calibration_run_cause_text(word));
    return text;
}

void Plater::priv::note_calibration_stamp_missed(const char *reason)
{
    DBG_COUNT_LOAD("CAL_RUN_STAMP_MISSED");
    calibration_stamp_reason = reason;
    dbg_log(DBG_ALL, 0., "CALLOCK", "RUN_STAMP_MISSED reason=%s", calibration_stamp_reason.c_str());
    push_calibration_note(calibration_run_not_added_text(calibration_stamp_reason));
}

void Plater::priv::note_calibration_run_not_recorded(const std::string &why)
{
    DBG_COUNT_LOAD("CAL_RUN_NOT_RECORDED");
    dbg_log(DBG_ALL, 0., "CALLOCK", "RUN_NOT_RECORDED reason=%s", why.c_str());
    push_calibration_note(calibration_run_not_added_text(why));
}

fs::path Plater::priv::calibration_default_output(const fs::path &path)
{
    if (model.calibration() == nullptr)
        return path;
    // The suffix goes on the name the format makes; a name the user types is the user's
    fs::path named = path;
    if (const GCodeObject *text = finished_gcode_text(); text != nullptr)
        if (const uint64_t number = Luminary::calibration_run_in(text->text_buffer()); number != 0)
            named = path.parent_path() / Luminary::calibration_run_file_name(path.filename().string(), number);
    if (!named.parent_path().empty())
        named = fs::path(calibration_offered_folder(named.parent_path().string())) / named.filename();
    calibration_default_name = named.filename().string();
    return named;
}

std::string Plater::priv::calibration_offered_folder(const std::string &folder) const
{
    // The folder the menu lists holds the release's own files
    boost::system::error_code error;
    if (model.calibration() == nullptr || folder.empty() ||
        !fs::equivalent(fs::path(folder), q->calibration_menu_folder(), error))
        return folder;
    return into_u8(wxStandardPaths::Get().GetDocumentsDir());
}

std::optional<Luminary::CalibrationRun> Plater::priv::make_calibration_run(std::string_view text,
                                                                           const std::string &file_name)
{
    // The number of a record is the one the text holds; a text of ten zeros is recorded nowhere
    const uint64_t number = model.calibration() != nullptr ? Luminary::calibration_run_in(text) : 0;
    if (number == 0)
        return std::nullopt;
    // The printer and the filament at the test's tool by the names the window's list is filtered by
    const PresetBundle &bundle = *wxGetApp().preset_bundle;
    // The record is made from the print whose text the exits write
    const Print *made = background_process.fff_print();
    if (made == nullptr)
    {
        note_calibration_run_not_recorded("record");
        return std::nullopt;
    }
    const Print &print = *made;
    const Luminary::CalibrationPtr &carried = print.model().calibration();
    const int tool = carried != nullptr ? carried->resolved().extruder : 0;
    std::string filament;
    if (tool >= 0 && size_t(tool) < bundle.extruders_filaments.size())
        filament = bundle.extruders_filaments[size_t(tool)].get_selected_preset_name();
    const std::string time_utc = into_u8(wxDateTime::Now().Format("%Y-%m-%dT%H:%M:%SZ", wxDateTime::UTC));
    std::optional<Luminary::CalibrationRun> run =
        Luminary::calibration_run_record(print, number, time_utc, file_name, bundle.printers.get_selected_preset_name(),
                                         filament, bundle.prints.get_selected_preset_name());
    // A text that holds a number comes from a print of the test, which then holds its objects
    if (!run)
        note_calibration_run_not_recorded("record");
    return run;
}

void Plater::priv::append_calibration_run(const Luminary::CalibrationRun &run)
{
    std::string why;
    if (!Luminary::calibration_runs_append(calibration_runs_folder().string(), run, &why))
        note_calibration_run_not_recorded(why);
    // Done or failed, the list is read again when the rows are next taken: another process's runs show then too
    calibration_runs_read.reset();
    raise_calibration_rows();
}

std::vector<ObjectID> Plater::priv::calibration_plate_objects() const
{
    std::vector<ObjectID> ids;
    for (const ModelObject *object : model.objects)
        ids.push_back(object->id());
    return ids;
}

void Plater::priv::wait_calibration_open(const std::string &id, int object, bool asked, const char *clause)
{
    DBG_COUNT_LOAD("CAL_OPEN_WAITED");
    dbg_log(DBG_ALL, 0., "CALLOCK", "OPEN_WAITED clause=%s", clause);
    calibration_waiting_id = id;
    calibration_waiting_object = object;
    calibration_waiting_asked = asked;
    calibration_waiting_dirty = is_project_dirty();
    calibration_waiting_objects = calibration_plate_objects();
    calibration_open_timer.Start(100, wxTIMER_CONTINUOUS);
}

void Plater::priv::drop_calibration_open(const char *reason)
{
    if (!calibration_waiting_id)
        return;
    calibration_waiting_id.reset();
    calibration_waiting_objects.clear();
    calibration_open_timer.Stop();
    DBG_COUNT_LOAD("CAL_OPEN_WAIT_DROPPED");
    dbg_log(DBG_ALL, 0., "CALLOCK", "OPEN_WAIT_DROPPED reason=%s", reason);
}

void Plater::priv::run_waiting_calibration_open()
{
    if (!calibration_waiting_id)
    {
        calibration_open_timer.Stop();
        return;
    }
    // Only with no modal dialog shown and no fault being recovered, once the plate can be rebuilt
    if (crash::tainted() || calibration_modal_shown(main_frame) || calibration_hold_clause() != nullptr)
        return;
    calibration_open_timer.Stop();
    const std::string id = *calibration_waiting_id;
    const int object = calibration_waiting_object;
    // The questions asked before the wait answer for the project as it was then, and are asked again otherwise
    const bool asked = calibration_waiting_asked && is_project_dirty() == calibration_waiting_dirty &&
                       calibration_plate_objects() == calibration_waiting_objects;
    // Taken before the open runs, whose own reset then drops nothing
    calibration_waiting_id.reset();
    calibration_waiting_objects.clear();
    q->open_calibration_row(id, object, asked);
}

bool Plater::is_calibration_open() const
{
    return p->model.calibration() != nullptr;
}

// Counts a test of the release's table whose own file is missing (refused is null) or refused by the reader, and says
// so in one box that shows the file's name and asks for preFlight to be installed again. The box of a refused file
// contains the reader's sentence in the interface language.
static void show_calibration_test_failed(wxWindow *parent, const std::string &file_name,
                                         const Luminary::CalibrationCause *refused)
{
    const std::string reason = refused == nullptr ? std::string("absent") : Luminary::calibration_token(refused->code);
    DBG_COUNT_LOAD("CAL_OPEN_TEST_FAILED");
    dbg_log(DBG_ALL, 0., "CALLOCK", "OPEN_TEST_FAILED file=%s reason=%s",
            Luminary::calibration_token(file_name).c_str(), reason.c_str());
    const std::string name = calibration_box_name(file_name);
    if (refused == nullptr)
    {
        // TRN: %1% is the name of a file.
        show_error(parent, format(_u8L("\"%1%\" is missing. Please reinstall preFlight."), name));
        return;
    }
    // TRN: %1% is the name of a file. %2% is a sentence that says what is wrong with the file.
    show_error(parent, format(_u8L("\"%1%\" cannot be opened because the file has a problem:\n\n"
                                   "%2%\n\n"
                                   "Please reinstall preFlight."),
                              name, Luminary::calibration_reason_text(*refused)));
}

#ifdef PREFLIGHT_TEST_HOOKS
// A reading of a calibration file by its path against the release's table, for the test hook's open. The result is
// never absent: when there is no file at the path, the reader refuses it.
static std::function<Luminary::CalibrationTestRead()> calibration_path_reading(const fs::path &path)
{
    return [path]()
    {
        Luminary::CalibrationTestRead taken;
        taken.read = Luminary::load_calibration_file(path.string(), Luminary::calibration_supported_tests());
        return taken;
    };
}

Plater::CalibrationOpen Plater::open_calibration(const boost::filesystem::path &path,
                                                 Luminary::CalibrationCause *refused)
{
    Luminary::CalibrationTestRead failed;
    const CalibrationOpen opened = run_calibration_open(calibration_path_reading(path), &failed, false, nullptr);
    if (refused != nullptr)
        *refused = failed.read.refused ? *failed.read.refused : Luminary::CalibrationCause{};
    return opened;
}
#endif

Plater::CalibrationOpen Plater::run_calibration_open(const CalibrationReading &reading,
                                                     Luminary::CalibrationTestRead *failed, bool project_end_asked,
                                                     CalibrationOpenHold *hold)
{
    if (failed != nullptr)
        *failed = Luminary::CalibrationTestRead{};
    // Not now: while the plate cannot be rebuilt or a fault is being recovered, nothing is read, asked or changed. A
    // caller that waits is told where it was held and counts its own wait.
    bool questions_asked = false;
    const auto held = [this, hold, &questions_asked]() -> bool
    {
        const bool fault = crash::tainted();
        const char *reason = fault ? "fault" : p->calibration_hold_clause();
        if (reason == nullptr)
            return false;
        if (hold != nullptr && !fault)
        {
            hold->clause = reason;
            hold->after_questions = questions_asked;
            return true;
        }
        DBG_COUNT_LOAD("CAL_OPEN_HELD");
        p->calibration_held_reason = reason;
        dbg_log(DBG_ALL, 0., "CALLOCK", "OPEN_HELD reason=%s", reason);
        return true;
    };
    if (held())
        return CalibrationOpen::Refused;

    // The file is read first: a file that is absent or that the reader refuses changes nothing
    Luminary::CalibrationTestRead taken = reading();
    if (taken.absent || taken.read.refused || !taken.read.file || taken.read.file->recipe == nullptr)
    {
        if (failed != nullptr)
            *failed = std::move(taken);
        return CalibrationOpen::Refused;
    }

    // The open project ends as File > Open ends it, through its own prompts, unless the caller asked them: asked twice,
    // a project discarded at the first is still modified at the second. Their answers dispatch events, so the plate is
    // tested again when they have returned.
    if (!project_end_asked)
    {
        if (!wxGetApp().can_load_project())
            return CalibrationOpen::Cancelled;
        questions_asked = true;
    }
    if (held())
        return CalibrationOpen::Refused;
    clear_calibration_pending_edit();
    p->reset();
    p->notification_manager->close_notification_of_type(NotificationType::ValidateError);

    // The test built from the file's recipe with nothing committed, against the configuration an update applies
    const uint64_t resolver_guard = registered_counter("CAL_RESOLVER_GUARD");
    const uint64_t builder_guard = registered_counter("CAL_BUILDER_GUARD");
    Luminary::update_calibration(p->model, taken.read.file->recipe, Luminary::CalibrationCommitted{},
                                 p->background_full_config());
    p->calibration_guard_rose = registered_counter("CAL_RESOLVER_GUARD") != resolver_guard ||
                                registered_counter("CAL_BUILDER_GUARD") != builder_guard;

    // The plate shown, sealed and made the one base of undo; a test that built nothing shows an empty plate
    p->show_calibration_plate({});
    p->reset_calibration_undo();
    on_config_change(wxGetApp().preset_bundle->full_config());
    refresh_calibration_fields();

    // The print applied and validated before the call returns; the plate is in Prepare after the reset, so no slice
    // starts
    p->update_restart_background_process(false, false);
    return CalibrationOpen::Opened;
}

bool Plater::commit_calibration(const Luminary::CalibrationCommitted &committed)
{
    const Luminary::CalibrationPtr &calibration = p->model.calibration();
    if (calibration == nullptr)
        return false;
    // Compared with the latest commit: one that is held, else the member's
    if (committed == (p->calibration_held_commit ? *p->calibration_held_commit : calibration->committed()))
        return false;
    // What the last Restore left out stands until a commit that is no Restore
    if (!p->calibration_restoring && (!p->calibration_not_restored.empty() || p->calibration_restored_run != 0))
    {
        p->calibration_not_restored.clear();
        p->calibration_restored_run = 0;
        p->raise_calibration_rows();
    }
    // The values have one home, the member: the plater keeps them only until the update's head takes them
    p->calibration_held_commit = committed;
#ifdef PREFLIGHT_TEST_HOOKS
    ++p->calibration_test_commits;
#endif
    if (const char *clause = p->calibration_hold_clause())
    {
        DBG_COUNT_LOAD("CAL_COMMIT_HELD");
        p->calibration_held_reason = clause;
        dbg_log(DBG_ALL, 0., "CALLOCK", "COMMIT_HELD clause=%s", clause);
        // The window's rows show the held values until the plate takes them
        p->raise_calibration_rows();
    }
    // The commit is that update, run at once with the restart a re-slice in the Preview needs; while the plate cannot
    // be rebuilt the update is held and comes again until it can
    p->update_restart_background_process(false, false);
    return true;
}

void Plater::set_calibration_pending_edit(const std::string &id, const std::string &text)
{
    p->calibration_pending_edit = std::make_pair(id, text);
}

void Plater::clear_calibration_pending_edit()
{
    p->calibration_pending_edit.reset();
}

bool Plater::commit_calibration_edit()
{
    if (!p->calibration_pending_edit)
        return false;
    const std::pair<std::string, std::string> edit = std::move(*p->calibration_pending_edit);
    p->calibration_pending_edit.reset();
    const Luminary::CalibrationPtr &calibration = p->model.calibration();
    if (calibration == nullptr)
        return false;
    const Luminary::CalibrationCommitted &latest = p->calibration_held_commit ? *p->calibration_held_commit
                                                                              : calibration->committed();
    // A field emptied of all but blanks goes back to its default, whoever commits it: the window, Slice, a change of
    // view or the gate of the exits
    if (edit.second.find_first_not_of(" \t") == std::string::npos)
        return commit_calibration(Luminary::calibration_without(latest, edit.first));
    return commit_calibration(Luminary::calibration_with_typed(latest, edit.first, edit.second));
}

bool Plater::calibration_can_rebuild() const
{
    return p->calibration_hold_clause() == nullptr;
}

bool Plater::calibration_output_gate()
{
    // Every exit goes on while no test is open
    if (!is_calibration_open())
        return true;
    const char *reason = nullptr;
    if (!calibration_can_rebuild())
        reason = "held";
    else
    {
        p->take_calibration_pending_edit();
        if (p->calibration_held_commit)
            reason = "held";
        else
        {
            // A preset changed in the last 100 ms is applied, and a re-slice it needs is started
            const unsigned int state = p->update_restart_background_process(false, false);
            if ((state & priv::UPDATE_BACKGROUND_PROCESS_HELD) != 0)
                reason = "held";
            else if ((state & priv::UPDATE_BACKGROUND_PROCESS_INVALID) != 0)
                reason = "invalid";
            else if (p->background_process.in_flight())
                reason = "in_flight";
            else if (!p->background_process.finished())
                reason = "not_sliced";
        }
    }
    if (reason == nullptr)
    {
        // The run's number is written into the finished text the exits write: kept with the slice's result, a second
        // exit of it finds the number, and a new slice holds ten zeros again
        p->stamp_calibration_run();
        return true;
    }
    DBG_COUNT_LOAD("CAL_OUTPUT_GATE_REFUSED");
    p->calibration_gate_reason = reason;
    dbg_log(DBG_ALL, 0., "CALLOCK", "GATE_REFUSED reason=%s", reason);
    return false;
}

bool Plater::calibration_refuses(const char *site)
{
    if (!is_calibration_open())
        return false;
    DBG_COUNT_LOAD("CAL_LOCK_REFUSED");
    p->calibration_lock_site = site;
    dbg_log(DBG_ALL, 0., "CALLOCK", "LOCK_REFUSED site=%s", site);
    // One line that names the way out; a refusal while it shows brings the same notification forward
    p->notification_manager->push_notification(
        NotificationType::CalibrationLock, NotificationManager::NotificationLevel::RegularNotificationLevel,
        _u8L("A calibration test is open. Start a new project to change the plate."));
    return true;
}

bool Plater::refuses_calibration_target(const boost::filesystem::path &target)
{
    // A calibration file is never overwritten, from any plate: the test is of the file's content, not of its name
    const std::string path = target.string();
    if (path.empty() || !Luminary::is_calibration_3mf(path))
        return false;
    DBG_COUNT_LOAD("CAL_TARGET_REFUSED");
    p->calibration_target_path = path;
    dbg_log(DBG_ALL, 0., "CALLOCK", "TARGET_REFUSED path=%s", path.c_str());
    show_error(this, Luminary::calibration_reason_text(
                         Luminary::CalibrationCause{Luminary::CalibrationCode::target_is_calibration_file, {path}}));
    return true;
}

std::vector<Luminary::CalibrationFieldState> Plater::calibration_field_states() const
{
    const Luminary::CalibrationPtr &calibration = p->model.calibration();
    return calibration != nullptr ? Luminary::calibration_field_states(*calibration)
                                  : std::vector<Luminary::CalibrationFieldState>();
}

std::vector<Luminary::CalibrationNoticeLine> Plater::calibration_notice() const
{
    return p->calibration_notice_now;
}

std::string Plater::calibration_title() const
{
    const Luminary::CalibrationPtr &calibration = p->model.calibration();
    if (calibration == nullptr)
        return {};
    // The display title: a title empty once cleaned gives the test's id
    return Luminary::calibration_display_title(calibration->recipe(), calibration_language());
}

bool Plater::scene_complete_objects() const
{
    // With a test open the scene shows the test's print, which the plater's copy holds; otherwise the print preset's
    if (is_calibration_open())
        return p->config->opt_bool("complete_objects");
    return wxGetApp().preset_bundle->prints.get_edited_preset().config.opt_bool("complete_objects");
}

#ifdef PREFLIGHT_TEST_HOOKS
namespace
{
// One field of the probe, written as the hook writes its own: a comma, the name in quotes, a colon and the value
std::string probe_field(const char *name, const std::string &value)
{
    return std::string(", \"") + name + "\": " + value;
}

std::string probe_text(const std::string &text)
{
    return "\"" + Luminary::escape_json_string(text) + "\"";
}

std::string probe_yes_no(bool value)
{
    return value ? "\"yes\"" : "\"no\"";
}

// A number bare, in the C locale whatever the process's; null for one that is not finite, which JSON cannot hold
std::string probe_number(double value)
{
    if (!std::isfinite(value))
        return "null";
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(10) << value;
    return out.str();
}

// A list of texts as a JSON list
std::string probe_texts(const std::vector<std::string> &texts)
{
    std::string list = "[";
    for (const std::string &text : texts)
        list += (list.size() > 1 ? ", " : "") + probe_text(text);
    return list + "]";
}

// A bed's print status by the name of its enumerator
const char *probe_status_name(PrintStatus status)
{
    switch (status)
    {
    case PrintStatus::idle:
        return "idle";
    case PrintStatus::running:
        return "running";
    case PrintStatus::finished:
        return "finished";
    case PrintStatus::outside:
        return "outside";
    case PrintStatus::invalid:
        return "invalid";
    case PrintStatus::empty:
        return "empty";
    case PrintStatus::toolpath_outside:
        return "toolpath_outside";
    }
    return "unknown";
}

// An instance's print volume state by a word of its own
const char *probe_volume_state_name(ModelInstanceEPrintVolumeState state)
{
    switch (state)
    {
    case ModelInstancePVS_Inside:
        return "inside";
    case ModelInstancePVS_Partly_Outside:
        return "partly_outside";
    case ModelInstancePVS_Fully_Outside:
        return "fully_outside";
    case ModelInstanceNum_BedStates:
        break;
    }
    return "unknown";
}

// A tab of the tab bar by a word of its own; null for the count, which is no tab
const char *probe_tab_name(ModernTabBar::TabType type)
{
    switch (type)
    {
    case ModernTabBar::TAB_PREPARE:
        return "prepare";
    case ModernTabBar::TAB_PREVIEW:
        return "preview";
    case ModernTabBar::TAB_PRINT_SETTINGS:
        return "print";
    case ModernTabBar::TAB_FILAMENTS:
        return "filament";
    case ModernTabBar::TAB_PRINTERS:
        return "printer";
    case ModernTabBar::TAB_PRINTER_WEBVIEW:
        return "webview";
    case ModernTabBar::TAB_COUNT:
        break;
    }
    return nullptr;
}

// The plate's index of the open test's first object, or of the plate's first object when no test is open; -1 when
// the plate holds no such object
int probe_body_index(const Model &plate)
{
    const Luminary::CalibrationPtr &calibration = plate.calibration();
    for (size_t i = 0; i < plate.objects.size(); ++i)
        if (calibration == nullptr || calibration->owns(plate.objects[i]->id()))
            return int(i);
    return -1;
}

// The volume a collection draws for an object's first volume in its first instance; none where it holds no such volume
const GLVolume *probe_volume(const GLVolumeCollection &volumes, int object_idx)
{
    if (object_idx < 0)
        return nullptr;
    for (const GLVolume *volume : volumes.volumes)
        if (volume != nullptr && !volume->is_wipe_tower() && volume->object_idx() == object_idx &&
            volume->volume_idx() == 0 && volume->instance_idx() == 0)
            return volume;
    return nullptr;
}

// The Preview's shell of an object's first volume in its first instance, while the Preview is the panel shown; none
// otherwise, so that the shells of an earlier visit are never read
const GLVolume *probe_shell(Preview *preview, bool preview_shown, int object_idx)
{
    if (!preview_shown || preview == nullptr || preview->get_canvas3d() == nullptr)
        return nullptr;
    return probe_volume(preview->get_canvas3d()->get_gcode_viewer().get_shells_volumes(), object_idx);
}

// The number of triangles in a volume's model, read from the model as it is drawn
std::string probe_triangles(const GLVolume *volume)
{
    return volume != nullptr ? std::to_string(volume->model.indices_count() / 3) : std::string("null");
}

// The box of a volume's model through the volume's world matrix, as [[min x, min y, min z], [max x, max y, max z]]
std::string probe_box(const GLVolume *volume)
{
    if (volume == nullptr || !volume->transformed_bounding_box().defined)
        return "null";
    const BoundingBoxf3 &box = volume->transformed_bounding_box();
    return "[[" + probe_number(box.min.x()) + ", " + probe_number(box.min.y()) + ", " + probe_number(box.min.z()) +
           "], [" + probe_number(box.max.x()) + ", " + probe_number(box.max.y()) + ", " + probe_number(box.max.z()) +
           "]]";
}

// The box of a volume's convex hull through the volume's world matrix, written as probe_box writes a box. Unlike
// probe_box it stays the object's own box when the volume is turned about Z. Null where the volume has no hull
std::string probe_hull_box(const GLVolume *volume)
{
    if (volume == nullptr || volume->convex_hull() == nullptr || volume->convex_hull()->empty())
        return "null";
    const BoundingBoxf3 &box = volume->transformed_convex_hull_bounding_box();
    if (!box.defined)
        return "null";
    return "[[" + probe_number(box.min.x()) + ", " + probe_number(box.min.y()) + ", " + probe_number(box.min.z()) +
           "], [" + probe_number(box.max.x()) + ", " + probe_number(box.max.y()) + ", " + probe_number(box.max.z()) +
           "]]";
}

// The centre lines a volume's drawn model was loaded with, through the volume's world matrix: [x0, y0, x1, y1, z] per
// box, z the height of the box's top. Null where there is no volume or none were kept, and where the model no longer
// has the number of triangles they were kept with, because another mesh has been put in its place since
std::string probe_lines(const GLVolume *volume)
{
    if (volume == nullptr || volume->shown_lines_triangles == 0 ||
        volume->model.indices_count() / 3 != volume->shown_lines_triangles)
        return "null";
    const Transform3d world = volume->world_matrix();
    std::string list = "[";
    for (const GLVolume::ShownLine &line : volume->shown_lines)
    {
        const Vec3d start = world * line.start.cast<double>();
        const Vec3d end = world * line.end.cast<double>();
        list += (list.size() > 1 ? ", [" : "[") + probe_number(start.x()) + ", " + probe_number(start.y()) + ", " +
                probe_number(end.x()) + ", " + probe_number(end.y()) + ", " +
                probe_number(0.5 * (start.z() + end.z())) + "]";
    }
    return list + "]";
}
} // namespace

// The fields in a fixed order; null where there is nothing to read, such as a window not built yet.
std::string Plater::calibration_probe() const
{
    const Model &plate = p->model;
    const ModelObject *first_object = plate.objects.empty() ? nullptr : plate.objects.front();
    const ModelInstance *first_instance = first_object != nullptr && !first_object->instances.empty()
                                              ? first_object->instances.front()
                                              : nullptr;
    const MainFrame *frame = wxGetApp().mainframe;
    const ModernTabBar *tab_bar = frame != nullptr ? frame->m_modern_tabbar : nullptr;

    std::string selected = "[";
    for (const unsigned int object_idx : get_selection().get_object_idxs())
        selected += (selected.size() > 1 ? ", " : "") + std::to_string(object_idx);
    selected += "]";

    // The three action buttons by the label the plater last gave each
    const std::string labels = "{\"reslice\": " + probe_text(p->action_labels[size_t(ActionButtonType::Reslice)]) +
                               ", \"export\": " + probe_text(p->action_labels[size_t(ActionButtonType::Export)]) +
                               ", \"send\": " + probe_text(p->action_labels[size_t(ActionButtonType::SendGCode)]) + "}";

    bool wipe_tower_block = false;
    for (const GLVolume *volume : p->view3D->get_canvas3d()->get_volumes().volumes)
        wipe_tower_block = wipe_tower_block || volume->is_wipe_tower();

    const std::string panel = p->current_panel == p->view3D    ? "prepare"
                              : p->current_panel == p->preview ? "preview"
                                                               : "none";

    // The open test: its recipe's id, each committed value with its id, each band's value
    const Luminary::CalibrationPtr &calibration = plate.calibration();
    std::string committed = "[";
    std::string bands = "[";
    if (calibration != nullptr)
    {
        for (const Luminary::CalibrationParamValue &value : calibration->committed().params)
            committed += (committed.size() > 1 ? ", " : "") + std::string("{\"id\": ") + probe_text(value.id) +
                         ", \"value\": " + (value.text.empty() ? probe_number(value.value) : probe_text(value.text)) +
                         "}";
        for (const Luminary::CalibrationBand &band : calibration->resolved().bands)
            bands += (bands.size() > 1 ? ", " : "") + probe_number(band.value);
    }
    committed += "]";
    bands += "]";

    // The causes and the lines of the notice as the last update made it; a line of other text carries no code
    std::string causes = "[";
    std::vector<std::string> notice;
    for (const Luminary::CalibrationNoticeLine &line : p->calibration_notice_now)
    {
        notice.push_back(line.text);
        if (line.cause.code.empty())
            continue;
        causes += (causes.size() > 1 ? ", " : "") + std::string("{\"code\": ") + probe_text(line.cause.code) +
                  ", \"args\": " + probe_texts(line.cause.args) + "}";
    }
    causes += "]";

    std::string probe;
    probe += probe_field("open", probe_yes_no(is_calibration_open()));
    // The test with its object, by the id its runs carry
    probe += probe_field("test",
                         probe_text(calibration != nullptr ? Luminary::calibration_offering_id(calibration->recipe())
                                                           : std::string()));
    probe += probe_field("committed", committed);
    probe += probe_field("bands", bands);
    probe += probe_field("objects", std::to_string(plate.objects.size()));
    probe += probe_field("position", first_instance != nullptr ? Luminary::to_string(first_instance->get_offset())
                                                               : std::string("null"));
    probe += probe_field("causes", causes);
    probe += probe_field("notice", probe_texts(notice));
    probe += probe_field("guard", probe_yes_no(p->calibration_guard_rose));
    probe += probe_field("status", probe_text(probe_status_name(s_print_statuses[0])));
    probe += probe_field("finished", probe_yes_no(p->background_process.finished()));
    probe += probe_field("in_flight", probe_yes_no(p->background_process.in_flight()));
    probe += probe_field("slice_enabled", tab_bar != nullptr ? probe_yes_no(tab_bar->IsSliceButtonEnabled()) : "null");
    probe += probe_field("slice_tooltip",
                         tab_bar != nullptr ? probe_text(into_u8(tab_bar->SliceButtonToolTip())) : "null");
    probe += probe_field("labels", labels);
    probe += probe_field("validate_notice",
                         probe_yes_no(p->notification_manager->is_notification_shown(NotificationType::ValidateError)));
    probe += probe_field("can_undo", probe_yes_no(can_undo()));
    probe += probe_field("can_redo", probe_yes_no(can_redo()));
    probe += probe_field("can_save", frame != nullptr ? probe_yes_no(frame->can_save()) : "null");
    probe += probe_field("can_save_as", frame != nullptr ? probe_yes_no(frame->can_save_as()) : "null");
    probe += probe_field("can_new_project", frame != nullptr ? probe_yes_no(frame->can_start_new_project()) : "null");
    probe += probe_field("project_file", probe_text(into_u8(p->get_project_filename(".3mf"))));
    probe += probe_field("panel", probe_text(panel));
    probe += probe_field("wipe_tower_block", probe_yes_no(wipe_tower_block));
    probe += probe_field("held", probe_yes_no(p->calibration_held_commit.has_value()));
    probe += probe_field("lock_refusals", std::to_string(registered_counter("CAL_LOCK_REFUSED")));
    probe += probe_field("lock_site", probe_text(p->calibration_lock_site));
    probe += probe_field("target_refusals", std::to_string(registered_counter("CAL_TARGET_REFUSED")));
    probe += probe_field("gate_reason", probe_text(p->calibration_gate_reason));
    probe += probe_field("seal_difference", probe_text(p->calibration_breach_reason));
    probe += probe_field("held_reason", probe_text(p->calibration_held_reason));
    probe += probe_field("selected", selected);
    probe += probe_field("slicing_error",
                         probe_yes_no(p->notification_manager->is_notification_shown(NotificationType::SlicingError)));
    probe += probe_field("target_path", probe_text(p->calibration_target_path));
    probe += probe_field("object_extruder", first_object != nullptr ? std::to_string(first_object->config.extruder())
                                                                    : std::string("null"));
    probe += probe_field("kept_invalid_reason", probe_text(p->kept_invalid_reason));

    // The calibration window and the way in: the tab the bar has selected, the Filament tab's extruder counted from 1
    std::string shown_tab = "null";
    if (tab_bar != nullptr)
        for (int type = 0; type < int(ModernTabBar::TAB_COUNT); ++type)
            if (const char *name = probe_tab_name(ModernTabBar::TabType(type));
                name != nullptr && tab_bar->IsSelected(ModernTabBar::TabType(type)))
                shown_tab = probe_text(name);
    const auto *filaments = dynamic_cast<const TabFilament *>(wxGetApp().get_tab(Preset::TYPE_FILAMENT));
    // The window is drawn whenever a test is open
    probe += probe_field("window_shown", probe_yes_no(is_calibration_open()));
    // The runs: the number the finished text holds, read while no slice writes it; the test's whole list; the number
    // the plater last took for the test
    const GCodeObject *finished = p->background_process.in_flight() ? nullptr : p->finished_gcode_text();
    const uint64_t run_in_text = is_calibration_open() && finished != nullptr
                                     ? Luminary::calibration_run_in(finished->text_buffer())
                                     : 0;
    probe += probe_field("run_in_text", std::to_string(run_in_text));
    probe += probe_field("default_name", probe_text(p->calibration_default_name));
    probe += probe_field("runs", std::to_string(is_calibration_open() ? p->calibration_test_runs().size() : 0));
    probe += probe_field("run_mark", std::to_string(p->calibration_run_taken));
    probe += probe_field("commits", std::to_string(p->calibration_test_commits));
    probe += probe_field("jump_key", probe_text(p->calibration_jump_key));
    probe += probe_field("jump_tab", probe_text(p->calibration_jump_tab));
    probe += probe_field("jump_page", probe_text(p->calibration_jump_page));
    probe += probe_field("jump_field", probe_text(p->calibration_jump_field));
    probe += probe_field("filament_extruder", filaments != nullptr && filaments->get_active_extruder() >= 0
                                                  ? std::to_string(filaments->get_active_extruder() + 1)
                                                  : std::string("null"));
    const bool note_shown = p->notification_manager->is_notification_shown(NotificationType::CalibrationNote);
    probe += probe_field("waiting_open", probe_yes_no(p->calibration_waiting_id.has_value()));
    probe += probe_field("slice_tooltip_held",
                         tab_bar != nullptr ? probe_text(into_u8(tab_bar->SliceButtonHeldToolTip())) : "null");
    probe += probe_field("calibration_note", probe_yes_no(note_shown));
    probe += probe_field("calibration_note_text", probe_text(p->calibration_note_text));
    // The notices of a filament above its extruder's maximum, while one is shown
    const bool temperature_shown = p->notification_manager->is_notification_shown(
        NotificationType::NozzleTemperatureAboveMax);
    probe += probe_field("temperature_note",
                         probe_texts(temperature_shown ? p->temperature_note_texts : std::vector<std::string>()));
    probe += probe_field("run_stamp_reason", probe_text(p->calibration_stamp_reason));
    probe += probe_field("shown_tab", shown_tab);
    // What the 3D view draws for the test's first object, and the Preview's shell of it while the Preview is shown
    const int body = probe_body_index(plate);
    const GLVolume *shown = probe_volume(p->view3D->get_canvas3d()->get_volumes(), body);
    const GLVolume *shell = probe_shell(p->preview, p->current_panel == p->preview, body);
    probe += probe_field("shown_triangles", probe_triangles(shown));
    probe += probe_field("shown_box", probe_box(shown));
    probe += probe_field("shown_hull_box", probe_hull_box(shown));
    probe += probe_field("shells_triangles", probe_triangles(shell));
    probe += probe_field("shells_box", probe_box(shell));
    // The same object over every volume the 3D view draws of its first instance, as probe_box writes a box, and the
    // number of its parts in the model
    BoundingBoxf3 object_box;
    for (const GLVolume *volume : p->view3D->get_canvas3d()->get_volumes().volumes)
        if (body >= 0 && volume != nullptr && !volume->is_wipe_tower() && volume->object_idx() == body &&
            volume->instance_idx() == 0 && volume->volume_idx() >= 0 && volume->transformed_bounding_box().defined)
            object_box.merge(volume->transformed_bounding_box());
    std::string object_box_text = "null";
    if (object_box.defined)
        object_box_text = "[[" + probe_number(object_box.min.x()) + ", " + probe_number(object_box.min.y()) + ", " +
                          probe_number(object_box.min.z()) + "], [" + probe_number(object_box.max.x()) + ", " +
                          probe_number(object_box.max.y()) + ", " + probe_number(object_box.max.z()) + "]]";
    probe += probe_field("object_box", object_box_text);
    size_t parts = 0;
    if (body >= 0)
        for (const ModelVolume *volume : plate.objects[size_t(body)]->volumes)
            parts += volume->is_model_part() ? 1 : 0;
    probe += probe_field("parts", body >= 0 ? std::to_string(parts) : std::string("null"));
    // The object list as it shows the model: each object, then each of its parts, by the name the list shows, with its
    // depth, 0 for an object and 1 for a part
    std::string listed = "[";
    // The info lines the list shows under the test's first object, such as Paint-on seam, by name in the list's order;
    // null where no test is open or the list holds no row for that object. The list's rows follow the plate's objects.
    std::string info_lines = "null";
    if (const ObjectList *object_list = wxGetApp().obj_list(); object_list != nullptr && object_list->GetModel())
    {
        const ObjectDataViewModel &list_model = *object_list->GetModel();
        wxDataViewItemArray objects;
        list_model.GetChildren(wxDataViewItem(nullptr), objects);
        for (const wxDataViewItem &object : objects)
        {
            if (list_model.GetItemType(object) != itObject)
                continue;
            listed += (listed.size() > 1 ? ", " : "") + std::string("{\"depth\": 0, \"name\": ") +
                      probe_text(into_u8(list_model.GetName(object))) + "}";
            wxDataViewItemArray children;
            list_model.GetChildren(object, children);
            for (const wxDataViewItem &child : children)
                if (list_model.GetItemType(child) == itVolume)
                    listed += ", {\"depth\": 1, \"name\": " + probe_text(into_u8(list_model.GetName(child))) + "}";
        }
        if (calibration != nullptr && body >= 0 && size_t(body) < objects.size() &&
            list_model.GetItemType(objects[size_t(body)]) == itObject)
        {
            std::vector<std::string> names;
            wxDataViewItemArray children;
            list_model.GetChildren(objects[size_t(body)], children);
            for (const wxDataViewItem &child : children)
                if (list_model.GetItemType(child) == itInfo)
                    names.push_back(into_u8(list_model.GetName(child)));
            info_lines = probe_texts(names);
        }
    }
    probe += probe_field("object_list", listed + "]");
    probe += probe_field("info_lines", info_lines);
    // Each of the test's objects in the order of its ids: its first instance's offset, bed and print volume state, and
    // the object's index in the model. The beds are read as they stand; nothing here updates them.
    const std::map<ObjectID, int> &beds = s_multiple_beds.get_inst_map();
    std::string places = "[";
    if (calibration != nullptr)
        for (const ObjectID &id : calibration->object_ids())
        {
            int index = -1;
            for (size_t i = 0; i < plate.objects.size() && index < 0; ++i)
                if (plate.objects[i]->id() == id)
                    index = int(i);
            const ModelInstance *instance = index >= 0 && !plate.objects[size_t(index)]->instances.empty()
                                                ? plate.objects[size_t(index)]->instances.front()
                                                : nullptr;
            const auto bed = instance != nullptr ? beds.find(instance->id()) : beds.end();
            places += (places.size() > 1 ? ", " : "") + std::string("{\"at\": ") +
                      (instance != nullptr ? Luminary::to_string(instance->get_offset()) : std::string("null")) +
                      ", \"bed\": " + std::to_string(bed != beds.end() ? bed->second : -1) + ", \"state\": " +
                      (instance != nullptr ? probe_text(probe_volume_state_name(instance->print_volume_state))
                                           : std::string("null")) +
                      ", \"index\": " + std::to_string(index) + "}";
        }
    places += "]";
    probe += probe_field("places", places);
    probe += probe_field("beds_shown", std::to_string(s_multiple_beds.get_number_of_beds()));
    probe += probe_field("active_bed", std::to_string(s_multiple_beds.get_active_bed()));
    // The test's error notifications as the manager holds them, each with the link of the kept line of its text, or
    // unknown where no kept line has that text; then whether preFlight's own notification of an object outside the print
    // area is shown, as an error and as a warning
    const auto drawn = [](const std::optional<bool> &value)
    {
        return value.has_value() ? probe_yes_no(*value) : std::string("null");
    };
    std::string errors = "[";
    for (const NotificationManager::CalibrationErrorShown &shown : p->notification_manager->calibration_errors_shown())
    {
        const auto kept = std::find_if(p->calibration_errors_now.begin(), p->calibration_errors_now.end(),
                                       [&shown](const Luminary::CalibrationErrorLine &line)
                                       { return line.text == shown.text; });
        const bool known = kept != p->calibration_errors_now.end();
        const std::string link = !known ? std::string("unknown") : kept->link ? kept->link->key : std::string();
        const int extruder = known && kept->link ? kept->link->extruder : -1;
        errors += (errors.size() > 1 ? ", " : "") + std::string("{\"text\": ") + probe_text(shown.text) +
                  ", \"name\": " + probe_text(shown.link_text) + ", \"link\": " + probe_text(link) +
                  ", \"extruder\": " + std::to_string(extruder) + ", \"state\": " + probe_text(shown.state) +
                  ", \"close_drawn\": " + drawn(shown.close_drawn) +
                  ", \"minimise_drawn\": " + drawn(shown.minimise_drawn) + "}";
    }
    errors += "]";
    probe += probe_field("calibration_errors", errors);
    probe += probe_field("plater_error",
                         probe_yes_no(p->notification_manager->is_notification_shown(NotificationType::PlaterError)));
    probe += probe_field("plater_warning",
                         probe_yes_no(p->notification_manager->is_notification_shown(NotificationType::PlaterWarning)));
    return probe;
}

// Two fields: the centre lines the 3D view draws for the test's first object, and those of the Preview's shell of it
// while the Preview is shown
std::string Plater::calibration_shown_lines() const
{
    const int body = probe_body_index(p->model);
    const GLVolume *shown = probe_volume(p->view3D->get_canvas3d()->get_volumes(), body);
    const GLVolume *shell = probe_shell(p->preview, p->current_panel == p->preview, body);
    return probe_field("shown_lines", probe_lines(shown)) + probe_field("shells_lines", probe_lines(shell));
}

void Plater::set_calibration_test_drag(bool dragging)
{
    p->calibration_test_drag = dragging;
}

bool Plater::calibration_test_breach(const std::string &what)
{
    const Luminary::CalibrationPtr calibration = p->model.calibration();
    if (calibration == nullptr)
        return false;
    // The test's first object, as the builder made it
    ModelObject *object = nullptr;
    for (ModelObject *candidate : p->model.objects)
        if (calibration->owns(candidate->id()))
        {
            object = candidate;
            break;
        }

    if (what == "rotate")
    {
        if (object == nullptr || object->instances.empty())
            return false;
        ModelInstance *instance = object->instances.front();
        instance->set_rotation(Z, instance->get_rotation().z() + 10. * PI / 180.);
        return true;
    }
    if (what == "config" || what == "range")
    {
        // One key of the object's own configuration or of its first height range, set to a value it does not hold
        if (object == nullptr || (what == "range" && object->layer_config_ranges.empty()))
            return false;
        ModelConfig &config = what == "config" ? object->config : object->layer_config_ranges.begin()->second;
        config.set("perimeters", config.get().has("perimeters") ? config.get().opt_int("perimeters") + 1 : 7);
        return true;
    }
    if (what == "gcode_item")
    {
        std::vector<CustomGCode::Info> &beds = p->model.get_custom_gcode_per_print_z_vector();
        if (beds.empty())
            return false;
        beds.front().gcodes.push_back(CustomGCode::Item{1., CustomGCode::Custom, 0, "", "M117"});
        return true;
    }
    if (what == "foreign")
    {
        ModelObject *foreign = p->model.add_object("Foreign cube", "", Luminary::make_cube(10., 10., 10.));
        foreign->add_instance();
        return true;
    }
    if (what == "recipe")
    {
        // The member's recipe a copy with no display of its sweep, which the resolver's guard refuses; every other part
        // of the member is kept, its object ids among them
        auto recipe = std::make_shared<Luminary::CalibrationRecipe>(calibration->recipe());
        recipe->sweep.display.reset();
        // Stored with no file, the copy stands as the test's file, which the next update resolves
        recipe->in_force_copy = false;
        p->model.set_calibration(
            std::make_shared<const Luminary::Calibration>(recipe, calibration->committed(), calibration->resolved(),
                                                          calibration->causes(), calibration->object_ids()));
        return true;
    }
    return false;
}
#endif

Plater::CalibrationOpen Plater::open_calibration_test(const std::string &id, int object)
{
    return open_calibration_row(id, object, false);
}

Plater::CalibrationOpen Plater::open_calibration_row(const std::string &id, int object, bool project_end_asked)
{
    // Finds the row of the id and the number in the release's table, which has one row for each file of a test. The
    // menu passes only the ids and the numbers of its entries, so an id no row has, a number no row of that id has and
    // a row with no file name are guard cases: each is counted with its reason, and nothing changes.
    const Luminary::CalibrationSupported &supported = Luminary::calibration_supported_tests();
    const auto row = std::find_if(supported.begin(), supported.end(),
                                  [&id, object](const Luminary::CalibrationSupportedTest &test)
                                  { return test.id == id && test.object == object; });
    const char *not_listed = nullptr;
    if (std::none_of(supported.begin(), supported.end(),
                     [&id](const Luminary::CalibrationSupportedTest &test) { return test.id == id; }))
        not_listed = "id";
    else if (row == supported.end())
        not_listed = "object";
    else if (row->file.empty())
        not_listed = "file";
    if (not_listed != nullptr)
    {
        DBG_COUNT_LOAD("CAL_OPEN_NOT_LISTED");
        dbg_log(DBG_ALL, 0., "CALLOCK", "OPEN_NOT_LISTED id=%s object=%d reason=%s",
                Luminary::calibration_token(id).c_str(), object, not_listed);
        return CalibrationOpen::Refused;
    }

    // The latest test replaces an open that waits
    p->drop_calibration_open("replaced");

    // The reading opens the row's own file in the folder the menu reads and checks it against the row alone, so that a
    // file of another test, of another number or of a version the row does not list is refused
    const CalibrationReading reading = [this, test = *row]()
    {
        return Luminary::read_calibration_test(calibration_menu_folder().string(), test);
    };

    // While a fault is being recovered the open is refused and counted, and the recovery owns the screen
    if (crash::tainted())
        return run_calibration_open(reading, nullptr, false, nullptr);
    // While the plate cannot be rebuilt the open waits, with nothing read or asked
    if (const char *clause = p->calibration_hold_clause(); clause != nullptr)
    {
        p->wait_calibration_open(id, object, project_end_asked, clause);
        return CalibrationOpen::Refused;
    }

    Luminary::CalibrationTestRead failed;
    CalibrationOpenHold hold;
    CalibrationOpen opened = CalibrationOpen::Refused;
    {
        // The open's own update sends the window nothing: TestOpened follows once the rows are whole
        p->calibration_window_quiet = true;
        ScopeGuard quiet([this]() { p->calibration_window_quiet = false; });
        opened = run_calibration_open(reading, &failed, project_end_asked, &hold);
    }
    // An open held after the project's questions waits like one held at its start, with the questions already asked
    if (hold.clause != nullptr)
    {
        p->wait_calibration_open(id, object, project_end_asked || hold.after_questions, hold.clause);
        return CalibrationOpen::Refused;
    }
    if (opened != CalibrationOpen::Opened)
    {
        // One box says that the row's file is missing or that the reader refused it, before any question was asked. A
        // fault's refusal and a cancelled question show nothing.
        if (opened == CalibrationOpen::Refused && (failed.absent || failed.read.refused))
            show_calibration_test_failed(this, row->file, failed.absent ? nullptr : &*failed.read.refused);
        return opened;
    }

    p->raise_calibration_rows();
    p->send_calibration_window(Luminary::CalibrationWindowEventKind::TestOpened);
    p->show_calibration_plater_tab();
    if (wxGetApp().mainframe != nullptr)
        wxGetApp().mainframe->update_title();
    return opened;
}

std::string Plater::calibration_language() const
{
    // As the catalog folders spell it (de, pt_BR, zh_CN); empty for English and for a language with no catalog, whose
    // texts show in English. Slovak takes the Czech catalog, as the application's loader gives it.
    const std::string canonical = into_u8(wxGetApp().current_language_code());
    const std::string base = canonical.substr(0, canonical.find('_'));
    if (base == "sk")
        return "cs";
    boost::system::error_code ec;
    for (const std::string &code : {canonical, base})
        if (!code.empty() && code != "en" && fs::is_directory(fs::path(localization_dir()) / code, ec))
            return code;
    return {};
}

boost::filesystem::path Plater::calibration_menu_folder() const
{
#ifdef PREFLIGHT_TEST_HOOKS
    // PREFLIGHT_CAL_MENU_FOLDER=<folder> names the folder the menu lists, so that a gate's files stand in a scratch
    // folder and not in the build's resources, which are the repository's
    if (const char *folder = boost::nowide::getenv("PREFLIGHT_CAL_MENU_FOLDER"); folder != nullptr && *folder != '\0')
        return into_path(from_u8(folder));
#endif
    return fs::path(resources_dir()) / "calibration";
}

void Plater::render_calibration_window()
{
    if (GLCanvas3D *canvas = p->get_current_canvas3D(); canvas != nullptr)
        p->calibration_window.render(*this, *canvas);
}

uint64_t Plater::calibration_rows_count() const
{
    return p->calibration_rows_changes;
}

std::vector<Luminary::CalibrationRow> Plater::calibration_rows() const
{
    const Luminary::CalibrationPtr &calibration = p->model.calibration();
    if (calibration == nullptr)
        return {};
    // The presets as an update applies them, and the names of the printer and of the filament at the test's tool, by
    // which the runs shown are those made with them
    const PresetBundle &bundle = *wxGetApp().preset_bundle;
    const int tool = calibration->resolved().extruder;
    Luminary::CalibrationRowsContext context;
    context.notice = p->calibration_notice_now;
    context.runs = p->calibration_test_runs();
    context.printer = bundle.printers.get_selected_preset_name();
    if (tool >= 0 && size_t(tool) < bundle.extruders_filaments.size())
    {
        const ExtruderFilaments &filaments = bundle.extruders_filaments[size_t(tool)];
        context.filament = filaments.get_selected_preset_name();
        // The name the sidebar's filament box shows: the alias where the preset has one, and no mark of a changed
        // preset
        if (const Preset *preset = filaments.get_selected_preset(); preset != nullptr)
            context.filament_shown = preset->alias.empty() ? preset->name : preset->alias;
    }
    context.language = calibration_language();
    context.not_restored = p->calibration_not_restored;
    context.restored_run = p->calibration_restored_run;
    context.measured = p->calibration_measured;
    context.held = p->calibration_held_commit;
    // The first bed's print is empty where none of the plate's objects stands on that bed, as the error notifications
    // read it
    context.first_bed_empty = p->fff_prints.front()->empty();
    // The realised check's warning of the test's print, read only while its export is done: the export's thread writes
    // it while the step is started, and an invalidated export has nothing to say
    if (p->fff_prints.front()->is_step_done(psGCodeExport))
        context.realised = p->fff_prints.front()->calibration_realised_warning();
    return Luminary::calibration_rows(*calibration, p->background_full_config(), context);
}

bool Plater::commit_calibration_default(const std::string &id)
{
    const Luminary::CalibrationPtr &calibration = p->model.calibration();
    if (calibration == nullptr)
        return false;
    const Luminary::CalibrationCommitted &latest = p->calibration_held_commit ? *p->calibration_held_commit
                                                                              : calibration->committed();
    return commit_calibration(Luminary::calibration_without(latest, id));
}

bool Plater::commit_calibration_choice(const std::string &id, const std::string &option)
{
    const Luminary::CalibrationPtr &calibration = p->model.calibration();
    if (calibration == nullptr)
        return false;
    // A refusal with a test open is a guard: the window sends neither, the test hook can
    const auto refused = [&id](const char *reason)
    {
        DBG_COUNT_LOAD("CAL_CHOICE_REFUSED");
        dbg_log(DBG_ALL, 0., "CALLOCK", "CHOICE_REFUSED id=%s reason=%s", Luminary::calibration_token(id).c_str(),
                reason);
        return false;
    };
    // The extruder's choice and the firmware build's; the choices of a variant and a parameter come later
    if (id != "extruder" && id != "build")
        return refused("id");
    // An option the row does not list, or one that names no tool
    const std::vector<Luminary::CalibrationRow> rows = calibration_rows();
    const auto is_choice = [&id](const Luminary::CalibrationRow &row)
    {
        return row.kind == Luminary::CalibrationRowKind::Choice && row.id == id;
    };
    const auto is_option = [&option](const Luminary::CalibrationRowOption &row_option)
    {
        return row_option.id == option;
    };
    const auto row = std::find_if(rows.begin(), rows.end(), is_choice);
    if (row == rows.end() || std::none_of(row->options.begin(), row->options.end(), is_option))
        return refused("option");
    Luminary::CalibrationCommitted committed = p->calibration_held_commit ? *p->calibration_held_commit
                                                                          : calibration->committed();
    // The option is the build's id, which picks the file's copy in force
    if (id == "build")
    {
        committed.build = option;
        return commit_calibration(committed);
    }
    int tool = 0;
    const auto [end, error] = std::from_chars(option.data(), option.data() + option.size(), tool);
    if (error != std::errc() || end != option.data() + option.size() || tool < 1)
        return refused("option");
    // The option is the tool counted from 1
    committed.extruder = tool - 1;
    return commit_calibration(committed);
}

bool Plater::restore_calibration_run(uint64_t number)
{
    const Luminary::CalibrationPtr calibration = p->model.calibration();
    if (calibration == nullptr)
        return false;
    const std::vector<Luminary::CalibrationRun> &runs = p->calibration_test_runs();
    const auto found = std::find_if(runs.begin(), runs.end(),
                                    [number](const Luminary::CalibrationRun &run) { return run.number == number; });
    if (found == runs.end())
        return false;
    const Luminary::CalibrationRun run = *found;

    // The run's values held to the open test's file, against the latest commit and the printer an update applies
    const Luminary::CalibrationCommitted &latest = p->calibration_held_commit ? *p->calibration_held_commit
                                                                              : calibration->committed();
    const DynamicPrintConfig presets = p->background_full_config();
    const auto *nozzles = dynamic_cast<const ConfigOptionVectorBase *>(presets.option("nozzle_diameter"));
    const size_t extruders = nozzles != nullptr ? nozzles->size() : 1;
    const Luminary::CalibrationRestored restored = Luminary::calibration_restore(calibration->file_ptr(), presets,
                                                                                 latest, run, extruders);
    for (const Luminary::CalibrationLeftOut &entry : restored.left_out)
    {
        DBG_COUNT_LOAD("CAL_RESTORE_LEFT_OUT");
        dbg_log(DBG_ALL, 0., "CALLOCK", "RESTORE_LEFT_OUT id=%s", Luminary::calibration_left_out_token(entry).c_str());
    }

    // What was left out is kept for the rows before the commit, whose update builds them again
    p->calibration_not_restored = restored.left_out;
    p->calibration_restored_run = number;
    p->calibration_restoring = true;
    ScopeGuard restoring([this]() { p->calibration_restoring = false; });
    // A Restore that changes no value commits nothing, as any commit that changes none
    commit_calibration(restored.committed);
    p->raise_calibration_rows();
    return true;
}

bool Plater::delete_calibration_run(uint64_t number)
{
    const Luminary::CalibrationPtr &calibration = p->model.calibration();
    if (calibration == nullptr)
        return false;
    std::string why;
    const std::string folder = calibration_runs_folder().string();
    const bool deleted = Luminary::calibration_runs_delete(folder,
                                                           Luminary::calibration_offering_id(calibration->recipe()),
                                                           number, &why);
    if (!deleted)
    {
        DBG_COUNT_LOAD("CAL_RUN_DELETE_FAILED");
        dbg_log(DBG_ALL, 0., "CALLOCK", "RUN_DELETE_FAILED reason=%s", why.c_str());
        // TRN: A notification of the calibration window. %1% is a sentence that gives the cause.
        const std::string text = format(_u8L("This run could not be deleted. %1%"),
                                        Luminary::calibration_run_cause_text(why));
        p->push_calibration_note(text);
    }
    // Done or failed, the list is read again when the rows are next taken: another process's runs show then too
    p->calibration_runs_read.reset();
    p->raise_calibration_rows();
    return deleted;
}

void Plater::set_calibration_measured(uint64_t run, const std::string &text)
{
    if (p->model.calibration() == nullptr)
        return;
    std::vector<std::pair<uint64_t, std::string>> &measured = p->calibration_measured;
    const auto entry = std::find_if(measured.begin(), measured.end(),
                                    [run](const std::pair<uint64_t, std::string> &item) { return item.first == run; });
    // An emptied field has no entry, as a field nothing was entered into
    if (text.empty())
    {
        if (entry == measured.end())
            return;
        measured.erase(entry);
    }
    else if (entry == measured.end())
        measured.emplace_back(run, text);
    else if (entry->second == text)
        return;
    else
        entry->second = text;
    p->raise_calibration_rows();
}

void Plater::jump_to_calibration_link(const Luminary::CalibrationRowLink &link)
{
    const Preset::Type type = link.preset == Luminary::CalibrationPreset::Filament  ? Preset::TYPE_FILAMENT
                              : link.preset == Luminary::CalibrationPreset::Printer ? Preset::TYPE_PRINTER
                                                                                    : Preset::TYPE_PRINT;
    p->calibration_jump_key = link.key;
    p->calibration_jump_tab = type == Preset::TYPE_FILAMENT  ? "filament"
                              : type == Preset::TYPE_PRINTER ? "printer"
                                                             : "print";
    p->calibration_jump_page.clear();
    p->calibration_jump_field.clear();
    // A link with nowhere to land is counted with why
    const auto no_target = [&link](const char *reason)
    {
        note_calibration_link_no_target(Luminary::calibration_token(link.key), reason);
    };

    // The page is the row specification's; a key with no row, or a row the sidebar alone shows, has none
    const Luminary::SettingRow *row = Luminary::find_setting_row(link.key);
    Tab *tab = wxGetApp().get_tab(type);
    if (row == nullptr || row->page == nullptr || tab == nullptr)
    {
        p->calibration_jump_field = row == nullptr ? "no_row" : "no_page";
        no_target(p->calibration_jump_field.c_str());
        return;
    }
    // A printer key of one extruder stands on that extruder's page, as the field key#index
    std::string page = row->page;
    std::string field = link.key;
    if (type == Preset::TYPE_PRINTER && row->extruder_indexed)
    {
        const int index = std::max(0, link.extruder);
        if (page == "Extruder")
            page += " " + std::to_string(index + 1);
        field += "#" + std::to_string(index);
    }
    p->calibration_jump_page = page;

    // A filament link of an extruder the printer lacks has no filament to land on, and no tab is asked
    if (type == Preset::TYPE_FILAMENT && link.extruder >= 0 &&
        size_t(link.extruder) >= wxGetApp().preset_bundle->extruders_filaments.size())
    {
        p->calibration_jump_field = "no_extruder";
        no_target("no_extruder");
        return;
    }
    // A filament key is the link's extruder's: the Filament tab moves there first, and where its question about
    // unsaved changes is declined nothing else happens
    auto *filaments = type == Preset::TYPE_FILAMENT ? dynamic_cast<TabFilament *>(tab) : nullptr;
    if (filaments != nullptr && link.extruder >= 0 && filaments->get_active_extruder() != link.extruder &&
        !filaments->set_active_extruder(link.extruder))
    {
        p->calibration_jump_field = "cancelled";
        return;
    }

    // The jump selects the tab, then the page, then looks for the field: a tab holds the fields of its shown page
    // alone, so a page that holds none of the key is known only behind it, and the tab and the page stay as it left
    // them
    wxGetApp().jump_to_option(field, type, boost::nowide::widen(page));
    if (tab->get_field(field) != nullptr)
        p->calibration_jump_field = "shown";
    else
    {
        p->calibration_jump_field = "none";
        no_target("no_field");
    }
}

#ifdef PREFLIGHT_TEST_HOOKS
std::string Plater::calibration_window_probe() const
{
    return p->calibration_window.probe(*this);
}

void Plater::calibration_window_test_event(const Luminary::CalibrationWindowEvent &event)
{
    p->calibration_window.handle(*this, event);
    p->redraw_calibration_window();
}

void Plater::calibration_window_test_move(float left, float top)
{
    p->calibration_window.test_move_to(left, top);
    p->redraw_calibration_window();
}

void Plater::calibration_window_test_focus(const std::string &row_id)
{
    p->calibration_window.test_focus(row_id);
    p->redraw_calibration_window();
}

bool Plater::calibration_window_field_rect(const std::string &row_id, Luminary::CalibrationRect &rect) const
{
    return p->calibration_window.test_field_rect(row_id, rect);
}
#endif

void Plater::send_gcode_inner(DynamicPrintConfig *physical_printer_config)
{
    PrintHostJob upload_job(physical_printer_config);
    if (upload_job.empty())
        return;

    // Obtain default output path
    fs::path default_output_file;
    try
    {
        // Update the background processing, so that the placeholder parser will get the correct values for the ouput file template.
        // Also if there is something wrong with the current configuration, a pop-up dialog will be shown and the export will not be performed.
        unsigned int state = this->p->update_restart_background_process(false, false);
        if (state & priv::UPDATE_BACKGROUND_PROCESS_INVALID)
            return;
        default_output_file = this->p->background_process.output_filepath_for_project(
            into_path(get_project_filename(".3mf")));
    }
    catch (const Luminary::PlaceholderParserError &ex)
    {
        // Show the error with monospaced font.
        show_error(this, ex.what(), true);
        return;
    }
    catch (const std::exception &ex)
    {
        show_error(this, ex.what(), false);
        return;
    }
    default_output_file = p->calibration_default_output(
        fs::path(Luminary::fold_utf8_to_ascii(default_output_file.string())));

    // Repetier specific: Query the server for the list of file groups.
    wxArrayString groups;
    {
        wxBusyCursor wait;
        upload_job.printhost->get_groups(groups);
    }
    // PrusaLink specific: Query the server for the list of file groups.
    wxArrayString storage_paths;
    wxArrayString storage_names;
    {
        wxBusyCursor wait;
        try
        {
            upload_job.printhost->get_storage(storage_paths, storage_names);
        }
        catch (const Luminary::IOError &ex)
        {
            show_error(this, ex.what(), false);
            return;
        }
    }

    // Loop to allow the user to rename the file if it already exists on the host
    auto dialog_path = default_output_file;
    for (;;)
    {
        PrintHostSendDialog dlg(dialog_path, upload_job.printhost->get_post_upload_actions(), groups, storage_paths,
                                storage_names, upload_job.printhost.get());
        const int answer = dlg.ShowModal();
        if (answer == PrintHostSendDialog::ID_SAVE_LOCALLY)
        {
            // The dialog's Save locally...: the local export the Export button's Save locally runs, started from
            // the event loop once this send has returned and the dialog is destroyed
            CallAfter([this]() { export_gcode(false); });
            return;
        }
        if (answer != wxID_OK)
            return;

        const std::string ext = boost::algorithm::to_lower_copy(dlg.filename().extension().string());
        const bool binary_output = wxGetApp().preset_bundle->printers.get_edited_preset().config.opt_bool(
                                       "binary_gcode") &&
                                   wxGetApp().app_config->get_bool("use_binary_gcode_when_supported");
        const wxString error_str = check_binary_vs_ascii_gcode_extension(ext, binary_output);
        if (!error_str.IsEmpty())
        {
            ErrorDialog(this, error_str,
                        t_kill_focus([](const std::string &key) -> void { wxGetApp().jump_to_option(key); }))
                .ShowModal();
            return;
        }

        upload_job.upload_data.upload_path = dlg.filename();
        upload_job.upload_data.post_action = dlg.post_action();
        upload_job.upload_data.group = dlg.group();
        upload_job.upload_data.storage = dlg.storage();

        // Check if the file already exists on the host before uploading
        bool file_already_exists = false;
        {
            wxBusyCursor wait;
            wxString check_error;
            try
            {
                file_already_exists = upload_job.printhost->file_exists(upload_job.upload_data.upload_path,
                                                                        check_error);
            }
            catch (const std::exception &ex)
            {
                // A check that threw could not prove absence, so the overwrite question is asked
                file_already_exists = true;
                DBG_COUNT_LOAD("PRINTHOST_HOOK_EXCEPTION");
                BOOST_LOG_TRIVIAL(error) << "Print host file check threw, treated as may exist: " << ex.what();
            }
            catch (...)
            {
                file_already_exists = true;
                DBG_COUNT_LOAD("PRINTHOST_HOOK_EXCEPTION");
                BOOST_LOG_TRIVIAL(error) << "Print host file check threw an unknown exception, treated as may exist";
            }
        }
        if (file_already_exists)
        {
            // Check the stored preference for overwrite behavior
            std::string overwrite_pref = wxGetApp().app_config->has("upload_host_always_overwrite")
                                             ? wxGetApp().app_config->get("upload_host_always_overwrite")
                                             : "ask";

            if (overwrite_pref == "always")
            {
                // User previously chose to always overwrite - skip the dialog
            }
            else
            {
                RichMessageDialogBase overwrite_dlg(
                    this,
                    wxString::Format(_L("The file '%s' already exists on the printer.\n\nOverwrite it?"),
                                     upload_job.upload_data.upload_path.filename().wstring()),
                    _L("File Already Exists"), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING);
                overwrite_dlg.ShowCheckBox(_L("Remember my choice"));

                if (overwrite_dlg.ShowModal() != wxID_YES)
                {
                    // Let user pick a different name - loop back to the send dialog
                    dialog_path = dlg.filename();
                    continue;
                }

                if (overwrite_dlg.IsCheckBoxChecked())
                    wxGetApp().app_config->set("upload_host_always_overwrite", "always");
            }
        }

        p->export_gcode(fs::path(), false, std::move(upload_job));
        break;
    }
}

// Called when the Eject button is pressed.
void Plater::eject_drive()
{
    wxBusyCursor wait;
    wxGetApp().removable_drive_manager()->eject_drive();
}

void Plater::take_snapshot(const std::string &snapshot_name)
{
    p->take_snapshot(snapshot_name);
}
void Plater::take_snapshot(const wxString &snapshot_name)
{
    p->take_snapshot(snapshot_name);
}
void Plater::take_snapshot(const std::string &snapshot_name, UndoRedo::SnapshotType snapshot_type)
{
    p->take_snapshot(snapshot_name, snapshot_type);
}
void Plater::take_snapshot(const wxString &snapshot_name, UndoRedo::SnapshotType snapshot_type)
{
    p->take_snapshot(snapshot_name, snapshot_type);
}
void Plater::set_plater_dirty(bool is_dirty)
{
    p->dirty_state.update_from_undo_redo_stack(is_dirty);
}
void Plater::suppress_snapshots()
{
    p->suppress_snapshots();
}
void Plater::allow_snapshots()
{
    p->allow_snapshots();
}
void Plater::undo()
{
    p->undo();
}
void Plater::redo()
{
    p->redo();
}
void Plater::undo_to(int selection)
{
    CrashActionNote crash_note(crash::Action::Undo);
    if (selection == 0)
    {
        p->undo();
        return;
    }

    const int idx = p->get_active_snapshot_index() - selection - 1;
    p->undo_redo_to(p->undo_redo_stack().snapshots()[idx].timestamp);
}
void Plater::redo_to(int selection)
{
    CrashActionNote crash_note(crash::Action::Redo);
    if (selection == 0)
    {
        p->redo();
        return;
    }

    const int idx = p->get_active_snapshot_index() + selection + 1;
    p->undo_redo_to(p->undo_redo_stack().snapshots()[idx].timestamp);
}
bool Plater::undo_redo_string_getter(const bool is_undo, int idx, const char **out_text)
{
    const std::vector<UndoRedo::Snapshot> &ss_stack = p->undo_redo_stack().snapshots();
    const int idx_in_ss_stack = p->get_active_snapshot_index() + (is_undo ? -(++idx) : idx);

    if (0 < idx_in_ss_stack && (size_t) idx_in_ss_stack < ss_stack.size() - 1)
    {
        *out_text = ss_stack[idx_in_ss_stack].name.c_str();
        return true;
    }

    return false;
}

void Plater::undo_redo_topmost_string_getter(const bool is_undo, std::string &out_text)
{
    const std::vector<UndoRedo::Snapshot> &ss_stack = p->undo_redo_stack().snapshots();
    const int idx_in_ss_stack = p->get_active_snapshot_index() + (is_undo ? -1 : 0);

    if (0 < idx_in_ss_stack && (size_t) idx_in_ss_stack < ss_stack.size() - 1)
    {
        out_text = ss_stack[idx_in_ss_stack].name;
        return;
    }

    out_text = "";
}

bool Plater::update_filament_colors_in_full_config()
{
    // There is a case, when we use filament_color instead of extruder_color (when extruder_color == "").
    // Thus plater config option "filament_colour" should be filled with filament_presets values.
    // Otherwise, on 3dScene will be used last edited filament color for all volumes with extruder_color == "".
    const auto &extruders_filaments = wxGetApp().preset_bundle->extruders_filaments;
    if (extruders_filaments.size() == 1 || !p->config->has("filament_colour"))
        return false;

    const PresetCollection &filaments = wxGetApp().preset_bundle->filaments;
    std::vector<std::string> filament_colors;
    filament_colors.reserve(extruders_filaments.size());

    for (const auto &extr_filaments : extruders_filaments)
        filament_colors.push_back(filaments.find_preset(extr_filaments.get_selected_preset_name(), true)
                                      ->config.opt_string("filament_colour", (unsigned) 0));

    p->config->option<ConfigOptionStrings>("filament_colour")->values = filament_colors;
    return true;
}

void Plater::on_config_change(const DynamicPrintConfig &incoming)
{
    // With a calibration open the scene shows the test's print: its print overrides are laid over what comes in before
    // the plater's copy is compared with it. One preset's own configuration holds no nozzle_diameter, and the overlay
    // writes nothing where it cannot count the extruders, so the copy's own is added first.
    std::optional<DynamicPrintConfig> overlaid;
    if (const Luminary::CalibrationPtr &calibration = p->model.calibration(); calibration != nullptr)
    {
        overlaid.emplace(incoming);
        if (!overlaid->has("nozzle_diameter") && p->config->has("nozzle_diameter"))
            overlaid->set_key_value("nozzle_diameter", p->config->option("nozzle_diameter")->clone());
        Luminary::apply_calibration_print_overrides(*overlaid, *calibration);
    }
    const DynamicPrintConfig &config = overlaid ? *overlaid : incoming;

    bool update_scheduled = false;
    bool bed_shape_changed = false;
    for (auto opt_key : p->config->diff(config))
    {
        if (opt_key == "filament_colour")
        {
            update_scheduled = true; // update should be scheduled (for update 3DScene) #2738

            if (update_filament_colors_in_full_config())
            {
                p->sidebar->update_extruder_colors();
                continue;
            }
        }
        if (opt_key == "filament_transmission_distance")
        {
            // TD feeds the color mixing gizmo's palette (Beer-Lambert opacity per layer).
            // Scheduling an update ensures the 3D scene reload fires, which in turn fires
            // data_changed on the gizmo and triggers palette_inputs_changed + init_palette.
            update_scheduled = true;
        }

        p->config->set_key_value(opt_key, config.option(opt_key)->clone());
        if (opt_key == "printer_technology")
        {
            const PrinterTechnology printer_technology = config.opt_enum<PrinterTechnology>(opt_key);
            this->set_printer_technology(printer_technology);
            p->sidebar->show_sliced_info_sizer(false);
            p->reset_gcode_toolpaths();
            p->preview->get_canvas3d()->reset_volumes();
        }
        else if (opt_key == "bed_shape" || opt_key == "bed_custom_texture" || opt_key == "bed_custom_model")
        {
            bed_shape_changed = true;
            update_scheduled = true;
        }
        else if (boost::starts_with(opt_key, "wipe_tower") || opt_key == "single_extruder_multi_material")
        {
            update_scheduled = true;
        }
        else if (opt_key == "variable_layer_height")
        {
            if (p->config->opt_bool("variable_layer_height") != true)
            {
                p->view3D->enable_layers_editing(false);
                p->view3D->set_as_dirty();
            }
        }
        else if (opt_key == "extruder_colour")
        {
            update_scheduled = true;
            p->sidebar->update_extruder_colors();
        }
        else if (opt_key == "max_print_height")
        {
            bed_shape_changed = true;
            update_scheduled = true;
        }
        else if (opt_key == "printer_model")
        {
            p->reset_gcode_toolpaths();
            // update to force bed selection(for texturing)
            bed_shape_changed = true;
            update_scheduled = true;
        }
    }

    if (bed_shape_changed)
        set_bed_shape();

    if (update_scheduled)
        update();

    if (p->main_frame->is_loaded())
        this->p->schedule_background_process();
}

void Plater::set_bed_shape() const
{
    if (wxGetApp().is_gcode_viewer())
    {
        // In GCodeViewer mode, p->config has defaults, so use the main app's preset instead
        set_default_bed_shape();
        return;
    }
    set_bed_shape(p->config->option<ConfigOptionPoints>("bed_shape")->values,
                  p->config->option<ConfigOptionFloat>("max_print_height")->value,
                  p->config->option<ConfigOptionString>("bed_custom_texture")->value,
                  p->config->option<ConfigOptionString>("bed_custom_model")->value);
}

void Plater::set_bed_shape(const Pointfs &shape, const double max_print_height, const std::string &custom_texture,
                           const std::string &custom_model, bool force_as_custom) const
{
    p->set_bed_shape(shape, max_print_height, custom_texture, custom_model, force_as_custom);
}

void Plater::set_default_bed_shape() const
{
    // GCodeViewer uses a separate config file (preFlightGcodeViewer.ini), so we need to
    // load the main app's presets to get the correct bed shape from the user's printer selection.
    if (wxGetApp().is_gcode_viewer())
    {
        // Load a temporary AppConfig from the main editor's config file
        AppConfig editor_config(AppConfig::EAppMode::Editor);
        editor_config.load();

        // Create a temporary preset bundle and load presets using the editor's config
        PresetBundle temp_bundle;
        try
        {
            temp_bundle.setup_directories();
            temp_bundle.load_presets(editor_config, ForwardCompatibilitySubstitutionRule::EnableSilent);

            const DynamicPrintConfig full_config = temp_bundle.full_config();
            const auto *bed_shape_opt = full_config.option<ConfigOptionPoints>("bed_shape");
            if (bed_shape_opt && !bed_shape_opt->values.empty())
            {
                const auto *bed_model_opt = full_config.option<ConfigOptionString>("bed_custom_model");
                const auto *bed_texture_opt = full_config.option<ConfigOptionString>("bed_custom_texture");
                set_bed_shape(bed_shape_opt->values, 0.0, bed_model_opt ? bed_model_opt->value : "",
                              bed_texture_opt ? bed_texture_opt->value : "", true);
                return;
            }
        }
        catch (...)
        {
            // If loading fails, fall through to default
        }
    }
    else
    {
        // Normal editor mode - use existing preset bundle
        const PresetBundle *preset_bundle = wxGetApp().preset_bundle;
        if (preset_bundle)
        {
            const DynamicPrintConfig full_config = preset_bundle->full_config();
            const auto *bed_shape_opt = full_config.option<ConfigOptionPoints>("bed_shape");
            if (bed_shape_opt && !bed_shape_opt->values.empty())
            {
                const auto *bed_model_opt = full_config.option<ConfigOptionString>("bed_custom_model");
                const auto *bed_texture_opt = full_config.option<ConfigOptionString>("bed_custom_texture");
                set_bed_shape(bed_shape_opt->values, 0.0, bed_model_opt ? bed_model_opt->value : "",
                              bed_texture_opt ? bed_texture_opt->value : "", true);
                return;
            }
        }
    }
    // Fallback to hardcoded default if preset not available
    set_bed_shape({{0.0, 0.0}, {200.0, 0.0}, {200.0, 200.0}, {0.0, 200.0}}, 0.0, {}, {}, true);
}

void Plater::force_filament_colors_update()
{
    bool update_scheduled = false;
    DynamicPrintConfig *config = p->config;

    const auto &extruders_filaments = wxGetApp().preset_bundle->extruders_filaments;
    if (extruders_filaments.size() > 1 &&
        p->config->option<ConfigOptionStrings>("filament_colour")->values.size() == extruders_filaments.size())
    {
        std::vector<std::string> filament_colors;
        filament_colors.reserve(extruders_filaments.size());

        for (const auto &extr_filaments : extruders_filaments)
            filament_colors.push_back(
                extr_filaments.get_selected_preset()->config.opt_string("filament_colour", (unsigned) 0));

        if (config->option<ConfigOptionStrings>("filament_colour")->values != filament_colors)
        {
            config->option<ConfigOptionStrings>("filament_colour")->values = filament_colors;
            update_scheduled = true;
        }
    }

    if (update_scheduled)
    {
        update();
        p->sidebar->update_extruder_colors();
    }

    if (p->main_frame->is_loaded())
        this->p->schedule_background_process();
}

void Plater::force_filament_cb_update()
{
    // Update visibility for templates presets according to app_config
    PresetCollection &filaments = wxGetApp().preset_bundle->filaments;
    AppConfig &config = *wxGetApp().app_config;
    for (Preset &preset : filaments)
        preset.set_visible_from_appconfig(config);
    wxGetApp().preset_bundle->update_compatible(PresetSelectCompatibleType::Never,
                                                PresetSelectCompatibleType::OnlyIfWasCompatible);

    // Update preset comboboxes on sidebar and filaments tab
    p->sidebar->update_presets(Preset::TYPE_FILAMENT);

    TabFilament *tab = dynamic_cast<TabFilament *>(wxGetApp().get_tab(Preset::TYPE_FILAMENT));
    tab->select_preset(
        wxGetApp().preset_bundle->extruders_filaments[tab->get_active_extruder()].get_selected_preset_name());
}

void Plater::force_print_bed_update()
{
    // Fill in the printer model key with something which cannot possibly be valid, so that Plater::on_config_change() will update the print bed
    // once a new Printer profile config is loaded.
    p->config->opt_string("printer_model", true) = "\x01\x00\x01";
}

void Plater::on_activate(bool active)
{
    if (active)
    {
        this->p->show_delayed_error_message();
        // Resume the Preview canvas when the application regains focus.
        // The Platter (3D view) is never paused.
        if (auto *c = get_current_canvas3D(); c && c != canvas3D())
            c->resume_rendering();
    }
    else
    {
        // Don't pause rendering during slicing - the shell progress
        // animation and notification bar need continuous rendering.
        // The idle loop naturally winds down after slicing completes.
        if (is_slicing())
            return;

        // Only pause the Preview canvas on focus loss. The Platter (3D view)
        // must remain responsive for CSG preview updates and other model changes.
        if (auto *c = get_current_canvas3D(); c && c != canvas3D())
            c->pause_rendering();
        // Release the Preview's GL context so the GPU driver drops to idle.
        // Don't release the Platter's context - it must stay responsive.
        if (auto *c = get_current_canvas3D(); c && c != canvas3D())
            c->release_gl_context();
    }
}

// Get vector of extruder colors considering filament color, if extruder color is undefined.
// The printer's extruder_colour entries laid over the filament colors: an entry that is a valid
// hex color wins for its extruder, anything else leaves the filament color in place.
static std::vector<std::string> apply_extruder_color_overrides(const std::vector<std::string> &filament_colors,
                                                               const std::vector<std::string> &extruder_colors)
{
    const size_t n = std::max(filament_colors.size(), extruder_colors.size());
    std::vector<std::string> colors(n);
    for (size_t i = 0; i < n; ++i)
    {
        if (i < extruder_colors.size() && extruder_colors[i].size() == 7 && extruder_colors[i].front() == '#')
            colors[i] = extruder_colors[i];
        else if (i < filament_colors.size())
            colors[i] = filament_colors[i];
    }
    return colors;
}

std::vector<std::string> Plater::get_filament_color_strings(const GCodeProcessorResult *const result) const
{
    if (wxGetApp().is_gcode_viewer() && result != nullptr)
        return result->extruder_colors;

    if (p && p->config && p->config->has("filament_colour"))
        return p->config->option<ConfigOptionStrings>("filament_colour")->values;

    return {};
}

std::vector<std::string> Plater::get_extruder_color_strings_from_plater_config(
    const GCodeProcessorResult *const result) const
{
    if (wxGetApp().is_gcode_viewer() && result != nullptr)
        return apply_extruder_color_overrides(result->extruder_colors, result->extruder_color_overrides);

    if (p && p->config)
    {
        const std::vector<std::string> &filament_colors =
            p->config->has("filament_colour") ? p->config->option<ConfigOptionStrings>("filament_colour")->values
                                              : std::vector<std::string>();
        const std::vector<std::string> &extruder_colors =
            p->config->has("extruder_colour") ? p->config->option<ConfigOptionStrings>("extruder_colour")->values
                                              : std::vector<std::string>();
        return apply_extruder_color_overrides(filament_colors, extruder_colors);
    }

    return {};
}

// Append the colors of the color-change custom G-codes to a base palette.
static void append_color_change_colors(std::vector<std::string> &colors, const Model &model,
                                       const GCodeProcessorResult *const result)
{
    const std::vector<CustomGCode::Item> &items = (wxGetApp().is_gcode_viewer() && result != nullptr)
                                                      ? result->custom_gcode_per_print_z
                                                      : model.custom_gcode_per_print_z().gcodes;
    colors.reserve(colors.size() + items.size());
    for (const CustomGCode::Item &code : items)
    {
        if (code.type == CustomGCode::ColorChange)
            colors.emplace_back(code.color);
    }
}

std::vector<std::string> Plater::get_color_strings_for_color_print(const GCodeProcessorResult *const result) const
{
    std::vector<std::string> colors = get_filament_color_strings(result);
    append_color_change_colors(colors, p->model, result);
    return colors;
}

std::vector<ColorRGBA> Plater::get_extruder_colors_from_plater_config() const
{
    std::vector<std::string> colors = get_extruder_color_strings_from_plater_config();
    std::vector<ColorRGBA> ret;
    decode_colors(colors, ret);
    return ret;
}

std::vector<ColorRGBA> Plater::get_colors_for_color_print() const
{
    std::vector<std::string> colors = get_color_strings_for_color_print();
    std::vector<ColorRGBA> ret;
    decode_colors(colors, ret);
    return ret;
}

wxString Plater::get_project_filename(const wxString &extension) const
{
    return p->get_project_filename(extension);
}

void Plater::set_project_filename(const wxString &filename)
{
    p->set_project_filename(filename);
}

bool Plater::is_export_gcode_scheduled() const
{
    return p->background_process.is_export_scheduled();
}

const Selection &Plater::get_selection() const
{
    return p->get_selection();
}

int Plater::get_selected_object_idx()
{
    return p->get_selected_object_idx();
}

bool Plater::is_single_full_object_selection() const
{
    return p->get_selection().is_single_full_object();
}

GLCanvas3D *Plater::canvas3D()
{
    return p->view3D->get_canvas3d();
}

const GLCanvas3D *Plater::canvas3D() const
{
    return p->view3D->get_canvas3d();
}

GLCanvas3D *Plater::get_current_canvas3D()
{
    return p->get_current_canvas3D();
}

void Plater::render_sliders(GLCanvas3D &canvas)
{
    p->render_sliders(canvas);
}

static std::string concat_strings(const std::set<std::string> &strings, const std::string &delim = "\n")
{
    return std::accumulate(strings.begin(), strings.end(), std::string(""),
                           [delim](const std::string &s, const std::string &name) { return s + name + delim; });
}

void Plater::arrange(bool current_bed_only)
{
    CrashActionNote crash_note(crash::Action::Arrange);
    // With a calibration test open, every form of the press puts the test's objects back at their places, and no
    // arranger runs
    if (is_calibration_open())
    {
        p->arrange_calibration();
        return;
    }
    ArrangeSelectionMode mode;
    if (current_bed_only)
        mode = wxGetKeyState(WXK_SHIFT) ? ArrangeSelectionMode::CurrentBedSelectionOnly
                                        : ArrangeSelectionMode::CurrentBedFull;
    else
        mode = wxGetKeyState(WXK_SHIFT) ? ArrangeSelectionMode::SelectionOnly : ArrangeSelectionMode::Full;

    const bool sequential = p->config->has("complete_objects") && p->config->opt_bool("complete_objects");

    if (p->can_arrange())
    {
        if (sequential)
        {
            try
            {
                replace_job(this->get_ui_job_worker(),
                            std::make_unique<SeqArrangeJob>(this->model(), *p->config, current_bed_only));
                // Holds the open of a calibration test until the job has ended
                p->calibration_arrange_running = true;
            }
            catch (const ExceptionCannotAttemptSeqArrange &)
            {
                ErrorDialog dlg(
                    this,
                    _L("Sequential arrange for a single plate is only allowed when all instances of the affected objects are on the same plate."),
                    false);
                dlg.ShowModal();
            }
        }
        else
        {
            auto &w = get_ui_job_worker();
            arrange(w, mode);
            // Holds the open of a calibration test until the job has ended
            p->calibration_arrange_running = true;
        }
    }
}

void Plater::arrange(Worker &w, const ArrangeSelectionMode &mode)
{
    // The arranger never moves a calibration test's objects: Arrange puts them back at their places itself
    if (calibration_refuses("arrange"))
        return;
    arr2::Scene arrscene{build_scene(*this, mode)};

    ArrangeJob2::Callbacks cbs;

    cbs.on_processed = [this](arr2::ArrangeTaskBase &t)
    {
        // The arrange was noted when it was asked for
        CrashActionNote crash_note(crash::Action::Arrange, false);
        p->take_snapshot(_L("Arrange"));
    };

    cbs.on_finished = [this](arr2::ArrangeTaskResult &t)
    {
        std::set<std::string> names;

        auto collect_unarranged = [this, &names](const arr2::TrafoOnlyArrangeItem &itm)
        {
            if (!arr2::is_arranged(itm))
            {
                std::optional<ObjectID> id = arr2::retrieve_id(itm);
                if (id)
                {
                    auto [mi, pos] = arr2::find_instance_by_id(p->model, *id);
                    if (mi && mi->get_object())
                    {
                        names.insert(mi->get_object()->name);
                    }
                }
            }
        };

        for (const arr2::TrafoOnlyArrangeItem &itm : t.items)
            collect_unarranged(itm);

        if (!names.empty())
        {
            get_notification_manager()->push_notification(
                DSKY::format(_L("Arrangement ignored the following objects which "
                                "can't fit into a single plate:\n%s"),
                             concat_strings(names, "\n")));
        }

        s_multiple_beds.update_shown_beds(model(), build_volume());
        canvas3D()->check_volumes_outside_state();

        update(static_cast<unsigned int>(UpdateParams::FORCE_FULL_SCREEN_REFRESH));
        wxGetApp().obj_manipul()->set_dirty();
    };

    replace_job(w, std::make_unique<ArrangeJob2>(std::move(arrscene), cbs));
}

void Plater::set_current_canvas_as_dirty()
{
    p->set_current_canvas_as_dirty();
}

void Plater::unbind_canvas_event_handlers()
{
    // The frame closes, beside the plater's jobs: an open of a calibration file that waits is dropped, and neither its
    // timer nor the Runs list's asks any more
    p->drop_calibration_open("closed");
    p->calibration_open_timer.Stop();
    p->calibration_runs_timer.Stop();
    // The frame's own hide that follows is a focus loss: no edit is taken from a plater whose teardown has begun
    if (p->view3D != nullptr && p->view3D->get_wxglcanvas() != nullptr)
        p->view3D->get_wxglcanvas()->Unbind(wxEVT_KILL_FOCUS, &priv::on_canvas_kill_focus, p.get());
    if (p->preview != nullptr && p->preview->get_wxglcanvas() != nullptr)
        p->preview->get_wxglcanvas()->Unbind(wxEVT_KILL_FOCUS, &priv::on_canvas_kill_focus, p.get());
    p->unbind_canvas_event_handlers();
}

void Plater::reset_canvas_volumes()
{
    p->reset_canvas_volumes();
}

PrinterTechnology Plater::printer_technology() const
{
    return p->printer_technology;
}

const DynamicPrintConfig *Plater::config() const
{
    return p->config;
}

bool Plater::set_printer_technology(PrinterTechnology printer_technology)
{
    p->printer_technology = printer_technology;
    bool ret = p->background_process.select_technology(printer_technology);
    if (ret)
    {
        s_print_statuses.fill(PrintStatus::idle);
        // Update the active presets.
    }
    p->label_btn_export = L("Export G-code");
    p->label_btn_send = L("Send G-code");

    if (wxGetApp().mainframe != nullptr)
        wxGetApp().mainframe->update_menubar();

    p->update_main_toolbar_tooltips();

    p->notification_manager->set_fff(true);
    p->notification_manager->set_slicing_progress_hidden();

    return ret;
}

void Plater::clear_before_change_volume(ModelVolume &mv, const std::string &notification_msg)
{
    // When we change the geometry of the volume, we remove any custom supports/seams/multi-material/fuzzy skin painting.
    if (const bool paint_removed = !mv.supported_facets.empty() || !mv.seam_facets.empty() ||
                                   !mv.mm_segmentation_facets.empty() || !mv.fuzzy_skin_facets.empty() ||
                                   !mv.counterbore_bridge_facets.empty();
        paint_removed)
    {
        mv.supported_facets.reset();
        mv.seam_facets.reset();
        mv.mm_segmentation_facets.reset();
        mv.fuzzy_skin_facets.reset();
        mv.counterbore_bridge_facets.reset();

        get_notification_manager()->push_notification(NotificationType::CustomSupportsAndSeamRemovedAfterRepair,
                                                      NotificationManager::NotificationLevel::PrintInfoNotificationLevel,
                                                      notification_msg);
    }
}

void Plater::clear_before_change_mesh(int obj_idx, const std::string &notification_msg)
{
    ModelObject *mo = model().objects[obj_idx];

    // If there are custom supports/seams/mm segmentation/fuzzy skin, remove them. Fixed mesh
    // may be different and they would make no sense.
    bool paint_removed = false;
    for (ModelVolume *mv : mo->volumes)
    {
        paint_removed |= !mv->supported_facets.empty() || !mv->seam_facets.empty() ||
                         !mv->mm_segmentation_facets.empty() || !mv->fuzzy_skin_facets.empty() ||
                         !mv->counterbore_bridge_facets.empty();
        mv->supported_facets.reset();
        mv->seam_facets.reset();
        mv->mm_segmentation_facets.reset();
        mv->fuzzy_skin_facets.reset();
        mv->counterbore_bridge_facets.reset();
    }
    if (paint_removed)
    {
        // snapshot_time is captured by copy so the lambda knows where to undo/redo to.
        get_notification_manager()->push_notification(NotificationType::CustomSupportsAndSeamRemovedAfterRepair,
                                                      NotificationManager::NotificationLevel::PrintInfoNotificationLevel,
                                                      notification_msg);
        //                    _u8L("Undo the repair"),
        //                    [this, snapshot_time](wxEvtHandler*){
        //                        // Make sure the snapshot is still available and that
        //                        // we are in the main stack and not in a gizmo-stack.
        //                        if (undo_redo_stack().has_undo_snapshot(snapshot_time)
        //                         && q->canvas3D()->get_gizmos_manager().get_current() == nullptr)
        //                            undo_redo_to(snapshot_time);
        //                        else
        //                            notification_manager->push_notification(
        //                                NotificationType::CustomSupportsAndSeamRemovedAfterRepair,
        //                                NotificationManager::NotificationLevel::RegularNotificationLevel,
        //                                _u8L("Cannot undo to before the mesh repair!"));
        //                        return true;
        //                    });
    }
}

void Plater::changed_mesh(int obj_idx)
{
    p->object_list_changed();
    p->schedule_background_process();
}

void Plater::changed_object(ModelObject &object)
{
    assert(object.get_model() == &p->model); // is object from same model?
    object.invalidate_bounding_box();

    // recenter and re - align to Z = 0
    object.ensure_on_bed(true);

    p->view3D->reload_scene(false);

    // update print
    p->schedule_background_process();

    // Check outside bed
    get_current_canvas3D()->requires_check_outside_state();
}

void Plater::changed_object(int obj_idx)
{
    if (obj_idx < 0)
        return;
    ModelObject *object = p->model.objects[obj_idx];
    if (object == nullptr)
        return;
    changed_object(*object);
}

void Plater::changed_objects(const std::vector<size_t> &object_idxs)
{
    if (object_idxs.empty())
        return;

    for (size_t obj_idx : object_idxs)
    {
        if (obj_idx < p->model.objects.size())
        {
            if (p->model.objects[obj_idx]->min_z() >= SINKING_Z_THRESHOLD)
                // re - align to Z = 0
                p->model.objects[obj_idx]->ensure_on_bed();
        }
    }
    p->view3D->reload_scene(false);
    p->view3D->get_canvas3d()->update_instance_printable_state_for_objects(object_idxs);

    // update print
    this->p->schedule_background_process();
}

void Plater::schedule_background_process(bool schedule /* = true*/)
{
    if (schedule)
        this->p->schedule_background_process();

    this->p->suppressed_backround_processing_update = false;
}

bool Plater::is_background_process_update_scheduled() const
{
    return this->p->background_process_timer.IsRunning();
}

void Plater::suppress_background_process(const bool stop_background_process)
{
    if (stop_background_process)
        this->p->background_process_timer.Stop();

    this->p->suppressed_backround_processing_update = true;
}

void Plater::force_invalidate_slice()
{
    // While a fault is being recovered the print's objects may still be in use: nothing is freed
    if (crash::tainted())
        return;
    // Invalidates slicing when a setting changes

    // Step 1: Stop any running background process
    p->background_process.stop();

    // Step 2: Check if we have sliced data before reset
    bool had_sliced_data = p->background_process.finished();

    // Step 3: Reset the background process completely
    // This is the nuclear option but it ensures everything is clean
    p->background_process.reset();

    // Step 4: Clear preview data only if we had sliced data
    if (had_sliced_data)
    {
        p->gcode_results[s_multiple_beds.get_active_bed()].reset();
        p->reset_gcode_toolpaths();

        // Step 5: Update UI elements
        p->sidebar->show_sliced_info_sizer(false);

        // Step 6: Disable the Preview tab and reset Slice button
        if (wxGetApp().mainframe && wxGetApp().mainframe->m_modern_tabbar)
        {
            wxGetApp().mainframe->m_modern_tabbar->EnableTab(DSKY::ModernTabBar::TAB_PREVIEW, false);
            wxGetApp().mainframe->m_modern_tabbar->UpdateSliceButtonState(false);
        }

        // Step 7: Switch to 3D view if in Preview
        if (p->is_preview_shown())
        {
            p->set_current_panel(p->view3D);
            p->view_toolbar.select_item("3D");
        }

        // Step 8: Update action buttons to show "Slice now"
        p->show_action_buttons(true);
    }

    // Step 9: Re-initialize the background process with current model and config
    // This is necessary after reset() to make slicing work again
    p->update_background_process(false);

    // Step 10: Reset print status to idle so slice button works; an invalid print stays invalid
    if (!p->background_process.empty() && !p->background_process.validate().empty())
    {
        s_print_statuses[s_multiple_beds.get_active_bed()] = PrintStatus::invalid;
        DBG_COUNT_LOAD("PRINT_STATUS_KEPT_INVALID");
        p->kept_invalid_reason = "invalidated";
        dbg_log(DBG_ALL, 0., "CALLOCK", "KEPT_INVALID reason=invalidated");
    }
    else
        s_print_statuses[s_multiple_beds.get_active_bed()] = PrintStatus::idle;

    // Step 11: Schedule background process
    p->schedule_background_process();
}

void Plater::mirror(Axis axis)
{
    CrashActionNote crash_note(crash::Action::Mirror);
    p->mirror(axis);
}
void Plater::split_object()
{
    CrashActionNote crash_note(crash::Action::Split);
    p->split_object();
}
void Plater::split_volume()
{
    CrashActionNote crash_note(crash::Action::Split);
    p->split_volume();
}
void Plater::update_menus()
{
    p->menus.update();
}
void Plater::show_action_buttons(const bool ready_to_slice) const
{
    p->show_action_buttons(ready_to_slice);
}
void Plater::show_action_buttons() const
{
    p->show_action_buttons(p->ready_to_slice);
}

void Plater::show_autoslicing_action_buttons() const
{
    p->show_autoslicing_action_buttons();
};

void Plater::copy_selection_to_clipboard()
{
    CrashActionNote crash_note(crash::Action::Copy);
    // At first try to copy selected values to the ObjectList's clipboard
    // to check if Settings or Layers are selected in the list
    // and then copy to 3DCanvas's clipboard if not
    if (can_copy_to_clipboard() && !p->sidebar->obj_list()->copy_to_clipboard())
        p->view3D->get_canvas3d()->get_selection().copy_to_clipboard();
}

void Plater::paste_from_clipboard()
{
    // Nothing is added to a calibration's plate
    if (calibration_refuses("paste"))
        return;
    if (!can_paste_from_clipboard())
        return;

    CrashActionNote crash_note(crash::Action::Paste);
    Plater::TakeSnapshot snapshot(this, _L("Paste From Clipboard"));

    // At first try to paste values from the ObjectList's clipboard
    // to check if Settings or Layers were copied
    // and then paste from the 3DCanvas's clipboard if not
    if (!p->sidebar->obj_list()->paste_from_clipboard())
        p->view3D->get_canvas3d()->get_selection().paste_from_clipboard();
}

void Plater::msw_rescale()
{
    p->preview->msw_rescale();

    p->view3D->get_canvas3d()->msw_rescale();

    p->sidebar->msw_rescale();

    Layout();
    GetParent()->Layout();
}

void Plater::sys_color_changed()
{
    p->sidebar->sys_color_changed();

    p->menus.sys_color_changed();

    if (wxGetApp().mainframe && wxGetApp().mainframe->m_modern_tabbar)
    {
        wxGetApp().mainframe->m_modern_tabbar->sys_color_changed();
    }

    Layout();
    GetParent()->Layout();
}

bool Plater::init_view_toolbar()
{
    return p->init_view_toolbar();
}

void Plater::enable_view_toolbar(bool enable)
{
    p->view_toolbar.set_enabled(enable);
}

bool Plater::init_collapse_toolbar()
{
    return p->init_collapse_toolbar();
}

void Plater::enable_collapse_toolbar(bool enable)
{
    p->collapse_toolbar.set_enabled(enable);
}

const Camera &Plater::get_camera() const
{
    return p->camera;
}

Camera &Plater::get_camera()
{
    return p->camera;
}

#if ENABLE_ENVIRONMENT_MAP
void Plater::init_environment_texture()
{
    if (p->environment_texture.get_id() == 0)
        p->environment_texture.load_from_file(resources_dir() + "/icons/Pmetal_001.png", false,
                                              GLTexture::SingleThreaded, false);
}

unsigned int Plater::get_environment_texture_id() const
{
    return p->environment_texture.get_id();
}
#endif // ENABLE_ENVIRONMENT_MAP

const BuildVolume &Plater::build_volume() const
{
    return p->bed.build_volume();
}

const GLToolbar &Plater::get_view_toolbar() const
{
    return p->view_toolbar;
}

GLToolbar &Plater::get_view_toolbar()
{
    return p->view_toolbar;
}

const GLToolbar &Plater::get_collapse_toolbar() const
{
    return p->collapse_toolbar;
}

GLToolbar &Plater::get_collapse_toolbar()
{
    return p->collapse_toolbar;
}

void Plater::set_preview_layers_slider_values_range(int bottom, int top)
{
    p->set_preview_layers_slider_values_range(bottom, top);
}

void Plater::update_preview_moves_slider(std::optional<int> visible_range_min, std::optional<int> visible_range_max)
{
    p->update_preview_moves_slider(visible_range_min, visible_range_max);
}

void Plater::enable_preview_moves_slider(bool enable)
{
    p->enable_preview_moves_slider(enable);
}

void Plater::reset_gcode_toolpaths()
{
    p->reset_gcode_toolpaths();
}

const Mouse3DController &Plater::get_mouse3d_controller() const
{
    return p->mouse3d_controller;
}

Mouse3DController &Plater::get_mouse3d_controller()
{
    return p->mouse3d_controller;
}

NotificationManager *Plater::get_notification_manager()
{
    return p->notification_manager.get();
}

const NotificationManager *Plater::get_notification_manager() const
{
    return p->notification_manager.get();
}

void Plater::show_notes_dialog(int preselect_object_idx)
{
    p->notes_dialog.show(preselect_object_idx);
}

void Plater::toggle_notes_dialog()
{
    p->notes_dialog.toggle();
}

void Plater::render_notes_dialog()
{
    p->notes_dialog.render();
}

UserAccount *Plater::get_user_account()
{
    return nullptr;
}

const UserAccount *Plater::get_user_account() const
{
    return nullptr;
}

void Plater::toggle_remember_user_account_session() {}

void Plater::act_with_user_account() {}

void Plater::init_notification_manager()
{
    p->init_notification_manager();
}

bool Plater::can_delete() const
{
    return p->can_delete();
}
bool Plater::can_delete_all() const
{
    return p->can_delete_all();
}
bool Plater::can_increase_instances() const
{
    return p->can_increase_instances();
}
bool Plater::can_decrease_instances(int obj_idx /* = -1*/) const
{
    return p->can_decrease_instances(obj_idx);
}
bool Plater::can_set_instance_to_object() const
{
    return p->can_set_instance_to_object();
}
bool Plater::can_fix_through_winsdk() const
{
    return p->can_fix_through_winsdk();
}
bool Plater::can_simplify() const
{
    return p->can_simplify();
}
bool Plater::can_split_to_objects() const
{
    return p->can_split_to_objects();
}
bool Plater::can_split_to_volumes() const
{
    return p->can_split_to_volumes();
}
bool Plater::can_arrange() const
{
    return p->can_arrange();
}
bool Plater::can_layers_editing() const
{
    return p->can_layers_editing();
}
bool Plater::can_paste_from_clipboard() const
{
    const Selection &selection = p->view3D->get_canvas3d()->get_selection();
    const Selection::Clipboard &clipboard = selection.get_clipboard();

    if (clipboard.is_empty() && p->sidebar->obj_list()->clipboard_is_empty())
        return false;

    Selection::EMode mode = clipboard.get_mode();
    if ((mode == Selection::Volume) && !selection.is_from_single_instance())
        return false;

    if ((mode == Selection::Instance) && (selection.get_mode() != Selection::Instance))
        return false;

    return true;
}

bool Plater::can_copy_to_clipboard() const
{
    if (is_selection_empty())
        return false;

    return true;
}

bool Plater::can_undo() const
{
    return p->undo_redo_stack().has_undo_snapshot();
}
bool Plater::can_redo() const
{
    return p->undo_redo_stack().has_redo_snapshot();
}
bool Plater::can_reload_from_disk() const
{
    return p->can_reload_from_disk();
}
bool Plater::can_replace_with_stl() const
{
    return p->can_replace_with_stl();
}
bool Plater::can_mirror() const
{
    return p->can_mirror();
}
bool Plater::can_split(bool to_objects) const
{
    return p->can_split(to_objects);
}
bool Plater::can_scale_to_print_volume() const
{
    return p->can_scale_to_print_volume();
}

const UndoRedo::Stack &Plater::undo_redo_stack_main() const
{
    return p->undo_redo_stack_main();
}
void Plater::clear_undo_redo_stack_main()
{
    p->undo_redo_stack_main().clear();
}
void Plater::enter_gizmos_stack()
{
    p->enter_gizmos_stack();
}
void Plater::leave_gizmos_stack()
{
    p->leave_gizmos_stack();
}
bool Plater::inside_snapshot_capture()
{
    return p->inside_snapshot_capture();
}

void Plater::toggle_render_statistic_dialog()
{
    p->show_render_statistic_dialog = !p->show_render_statistic_dialog;
}

bool Plater::is_render_statistic_dialog_visible() const
{
    return p->show_render_statistic_dialog;
}

void Plater::set_keep_current_preview_type(bool value)
{
    p->preview->set_keep_current_preview_type(value);
}

Plater::TakeSnapshot::TakeSnapshot(Plater *plater, const std::string &snapshot_name)
    : TakeSnapshot(plater, from_u8(snapshot_name))
{
}
Plater::TakeSnapshot::TakeSnapshot(Plater *plater, const std::string &snapshot_name,
                                   UndoRedo::SnapshotType snapshot_type)
    : TakeSnapshot(plater, from_u8(snapshot_name), snapshot_type)
{
}

// Wrapper around wxWindow::PopupMenu to use our custom themed popup menu.
// Also suppresses error messages popping out while tracking the popup menu.
bool Plater::PopupMenu(wxMenu *menu, const wxPoint &pos)
{
    // Convert to CustomMenu for consistent theming
    auto customMenu = CustomMenu::FromWxMenu(menu, this);
    if (!customMenu)
    {
        // Fallback to native menu if conversion failed
        SuppressBackgroundProcessingUpdate sbpu;
        m_tracking_popup_menu = true;
        bool out = this->wxPanel::PopupMenu(menu, pos);
        m_tracking_popup_menu = false;
        if (!m_tracking_popup_menu_error_message.empty())
        {
            wxString message = std::move(m_tracking_popup_menu_error_message);
            wxTheApp->CallAfter([message, this]() { show_error(this, message); });
            m_tracking_popup_menu_error_message.clear();
        }
        return out;
    }

    // No SuppressBackgroundProcessingUpdate here. CustomMenu is non-blocking (ShowAt returns
    // immediately), so the global background-processing gate could only be released by the
    // dismiss callback; if that callback does not fire, the gate leaks "true" and silently
    // blocks every slice invalidation, object and global alike. The menu only needs error
    // messages postponed, which m_tracking_popup_menu handles below.

    // When tracking a pop-up menu, postpone error messages from the slicing result
    m_tracking_popup_menu = true;

    // Set dismiss callback to clean up when menu closes
    customMenu->SetDismissCallback(
        [this]()
        {
            m_tracking_popup_menu = false;
            if (!m_tracking_popup_menu_error_message.empty())
            {
                wxString message = std::move(m_tracking_popup_menu_error_message);
                wxTheApp->CallAfter([message, this]() { show_error(this, message); });
                m_tracking_popup_menu_error_message.clear();
            }
        });

    // Keep the menu alive until dismissed
    customMenu->KeepAliveUntilDismissed(customMenu);

    // Explicitly create the menu window (required before showing)
    if (!customMenu->GetParent())
        customMenu->Create(this);

    // Convert position to screen coordinates and show the menu
    wxPoint screenPos = ClientToScreen(pos);
    customMenu->ShowAt(screenPos, this);

    return true;
}
void Plater::bring_instance_forward()
{
    p->bring_instance_forward();
}

std::vector<std::unique_ptr<Print>> &Plater::get_fff_prints()
{
    return p->fff_prints;
}

const std::vector<GCodeProcessorResult> &Plater::get_gcode_results() const
{
    return p->gcode_results;
}

wxMenu *Plater::object_menu()
{
    return p->menus.object_menu();
}
wxMenu *Plater::part_menu()
{
    return p->menus.part_menu();
}
wxMenu *Plater::text_part_menu()
{
    return p->menus.text_part_menu();
}
wxMenu *Plater::svg_part_menu()
{
    return p->menus.svg_part_menu();
}
wxMenu *Plater::default_menu()
{
    return p->menus.default_menu();
}
wxMenu *Plater::instance_menu()
{
    return p->menus.instance_menu();
}
wxMenu *Plater::multi_selection_menu()
{
    return p->menus.multi_selection_menu();
}

Print &Plater::active_fff_print()
{
    return *p->fff_prints[s_multiple_beds.get_active_bed()];
}

SuppressBackgroundProcessingUpdate::SuppressBackgroundProcessingUpdate()
    : m_was_scheduled(wxGetApp().plater()->is_background_process_update_scheduled())
{
    wxGetApp().plater()->suppress_background_process(m_was_scheduled);
}

SuppressBackgroundProcessingUpdate::~SuppressBackgroundProcessingUpdate()
{
    wxGetApp().plater()->schedule_background_process(m_was_scheduled);
}

PlaterAfterLoadAutoArrange::PlaterAfterLoadAutoArrange()
{
    Plater *plater = wxGetApp().plater();
    m_enabled = plater->model().objects.empty() && is_XL_printer(plater->active_fff_print().config());
}

PlaterAfterLoadAutoArrange::~PlaterAfterLoadAutoArrange()
{
    if (m_enabled)
        wxGetApp().plater()->arrange(false);
}

} // namespace DSKY
