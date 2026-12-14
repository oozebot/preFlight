///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2018 - 2023 Tomáš Mészáros @tamasmeszaros, Oleksandra Iushchenko @YuSanka, Enrico Turri @enricoturri1966, David Kocík @kocikdav, Lukáš Hejl @hejllukas, Vojtěch Bubník @bubnikv, Lukáš Matěna @lukasmatena, Pavel Mikuš @Godrak, Filip Sykala @Jony01, Vojtěch Král @vojtechkral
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
#pragma once

#include <cstdint>
#include <memory>
#include <vector>
#include <boost/filesystem/path.hpp>

#include <wx/panel.h>

#include "Sidebar.hpp"
#include "Selection.hpp"

#include "luminary/gcode/interpret/GCodeProcessor.hpp"
#include "Jobs/Job.hpp"
#include "Jobs/Worker.hpp"
#include "luminary/config/thumbnails/ThumbnailData.hpp"
#include "DSKY/GUI/Camera.hpp"
#include "DSKY/Utils/PrintHost.hpp"

class wxString;

namespace Luminary
{
class BuildVolume;
class Model;
class ModelObject;
class ModelInstance;
class Print;
enum PrintObjectStep : unsigned int;
enum class ConversionType : int;

using ModelInstancePtrs = std::vector<ModelInstance *>;

// The calibration test's types the plate's functions take and return
struct CalibrationCause;
struct CalibrationCommitted;
struct CalibrationFieldState;
struct CalibrationNoticeLine;
struct CalibrationRect;
struct CalibrationRow;
struct CalibrationRowLink;
struct CalibrationTestRead;
struct CalibrationWindowEvent;

namespace UndoRedo
{
class Stack;
enum class SnapshotType : unsigned char;
struct Snapshot;
} // namespace UndoRedo

// The crash report's user-action ids, named by Plater::CrashActionNote
namespace crash
{
enum class Action : uint16_t;
} // namespace crash
} // namespace Luminary

namespace DSKY
{
using namespace Luminary;

wxDECLARE_EVENT(EVT_SCHEDULE_BACKGROUND_PROCESS, SimpleEvent);
wxDECLARE_EVENT(EVT_REGENERATE_BED_THUMBNAILS, SimpleEvent);
wxDECLARE_EVENT(EVT_FORCE_INVALIDATE_SLICE, SimpleEvent);

class MainFrame;
class GLCanvas3D;
class Mouse3DController;
class NotificationManager;
class NotesDialog;
struct Camera;
class GLToolbar;
class UserAccount;
class PresetArchiveDatabase;
enum class ArrangeSelectionMode;

class Plater : public wxPanel
{
public:
    using fs_path = boost::filesystem::path;

    Plater(wxWindow *parent, MainFrame *main_frame);
    Plater(Plater &&) = delete;
    Plater(const Plater &) = delete;
    Plater &operator=(Plater &&) = delete;
    Plater &operator=(const Plater &) = delete;
    ~Plater();

    bool is_project_dirty() const;
    bool is_presets_dirty() const;
    void update_project_dirty_from_presets();
    // Mark the project dirty for an edit the preset-diff recompute cannot see
    void set_project_dirty();
    int save_project_if_dirty(const wxString &reason);
    void reset_project_dirty_after_save();
    void reset_project_dirty_initial_presets();
#if ENABLE_PROJECT_DIRTY_STATE_DEBUG_WINDOW
    void render_project_state_debug_window() const;
#endif // ENABLE_PROJECT_DIRTY_STATE_DEBUG_WINDOW

    bool is_project_temp() const;

    Sidebar &sidebar();
    const Model &model() const;
    Model &model();
    //const Print& fff_print() const;
    //Print& fff_print();

    Print &active_fff_print();

    std::vector<std::unique_ptr<Print>> &get_fff_prints();
    const std::vector<GCodeProcessorResult> &get_gcode_results() const;

    void new_project();
    void load_project();
    void load_project(const wxString &filename);
    void add_model(bool imperial_units = false);
    void import_zip_archive();
    void extract_config_from_project();
    void load_gcode();
    void load_gcode(const wxString &filename);
    void reload_gcode_from_disk();
    void convert_gcode_to_ascii();
    void convert_gcode_to_binary();
    void reload_print();
    void object_list_changed();
    void generate_thumbnail(ThumbnailData &data, unsigned int w, unsigned int h,
                            const ThumbnailsParams &thumbnail_params, Camera::EType camera_type);

    std::vector<size_t> load_files(const std::vector<boost::filesystem::path> &input_files, bool load_model = true,
                                   bool load_config = true, bool imperial_units = false);
    // To be called when providing a list of files to the GUI on the command line.
    std::vector<size_t> load_files(const std::vector<std::string> &input_files, bool load_model = true,
                                   bool load_config = true, bool imperial_units = false);
    // to be called on drag and drop
    bool load_files(const wxArrayString &filenames, bool delete_after_load = false);
    void notify_about_installed_presets();
    // Warns that a project, config or G-code file's printer had more than MAX_EXTRUDERS extruders
    void notify_extruders_capped(const std::string &source, size_t original_count);
    // Names the printer presets loaded with more than MAX_EXTRUDERS extruders since the last call
    void notify_capped_printer_presets();
    // Takes what the last load did to the installed build plate. When the file installed another plate, the breadcrumb
    // that says so is shown, in place of the one shown before.
    void notify_bed_type_installed_by_file();
    // Closes that breadcrumb once the selected printer, its installed build plate or that plate's Z offset is no longer
    // what the breadcrumb says. The sidebar calls it wherever it refreshes the Build plate row.
    void close_stale_bed_type_notice();
    // The selected printer preset was renamed: the breadcrumb keeps naming it
    void rename_printer_of_bed_type_notice(const std::string &old_name, const std::string &new_name);
    // Every assignment to an extruder above `count` goes to default, silently: the objects', parts'
    // and layer ranges' (no undo snapshot; an undo or redo resets them again) and the print
    // settings' role extruders
    void reset_extruder_assignments_above(size_t count);

    bool preview_zip_archive(const boost::filesystem::path &input_file);

    const wxString &get_last_loaded_gcode() const { return m_last_loaded_gcode; }

    enum class UpdateParams
    {
        FORCE_FULL_SCREEN_REFRESH = 1,
        FORCE_BACKGROUND_PROCESSING_UPDATE = 2,
        POSTPONE_VALIDATION_ERROR_MESSAGE = 4,
    };
    void update(unsigned int flags = 0);

    // Get the worker handling the UI jobs (arrange, fill bed, etc...)
    // Here is an example of starting up an ad-hoc job:
    //    queue_job(
    //        get_ui_job_worker(),
    //        [](Job::Ctl &ctl) {
    //            // Executed in the worker thread
    //
    //            CursorSetterRAII cursor_setter{ctl};
    //            std::string msg = "Running";
    //
    //            ctl.update_status(0, msg);
    //            for (int i = 0; i < 100; i++) {
    //                usleep(100000);
    //                if (ctl.was_canceled()) break;
    //                ctl.update_status(i + 1, msg);
    //            }
    //            ctl.update_status(100, msg);
    //        },
    //        [](bool, std::exception_ptr &e) {
    //            // Executed in UI thread after the work is done
    //
    //            try {
    //                if (e) std::rethrow_exception(e);
    //            } catch (std::exception &e) {
    //                BOOST_LOG_TRIVIAL(error) << e.what();
    //            }
    //            e = nullptr;
    //        });
    // This would result in quick run of the progress indicator notification
    // from 0 to 100. Use replace_job() instead of queue_job() to cancel all
    // pending jobs.
    Worker &get_ui_job_worker();
    const Worker &get_ui_job_worker() const;

    void select_view(const std::string &direction);
    void select_view_3D(const std::string &name);

    bool is_preview_shown() const;
    bool is_preview_loaded() const;
    bool is_view3D_shown() const;
    bool is_slicing() const;

    bool are_view3D_labels_shown() const;
    void show_view3D_labels(bool show);

    bool is_sidebar_collapsed() const;
    void collapse_sidebar(bool show);

    bool is_view3D_layers_editing_enabled() const;

    // Called after the Preferences dialog is closed and the program settings are saved.
    // Update the UI based on the current preferences.
    void update_ui_from_settings();

    void select_all();
    void deselect_all();
    void remove(size_t obj_idx);
    void reset();
    void reset_with_confirm();
    bool delete_object_from_model(size_t obj_idx);
    void remove_selected();
    void increase_instances(size_t num = 1, int obj_idx = -1, int inst_idx = -1);
    void decrease_instances(size_t num = 1, int obj_idx = -1);
    void set_number_of_copies();
    void fill_bed_with_instances();
    bool is_selection_empty() const;
    void scale_selection_to_fit_print_volume();
    void convert_unit(ConversionType conv_type);
    void toggle_layers_editing(bool enable);

    void apply_cut_object_to_model(size_t init_obj_idx, const ModelObjectPtrs &cut_objects);

    void with_mocked_fff_background_process(Print &print, GCodeProcessorResult &result, const int bed_index,
                                            const std::function<void()> &callable);
    void export_gcode(bool prefer_removable);
    void export_all_gcodes(bool prefer_removable);
    void export_stl_obj(bool extended = false, bool selection_only = false);
    bool export_3mf(const boost::filesystem::path &output_path = boost::filesystem::path());
    void reload_from_disk();
    void replace_with_stl();
    void reload_all_from_disk();
    bool has_toolpaths_to_export() const;
    void export_toolpaths_to_obj() const;
    void reslice();
    // Re-runs only the G-code export of the active bed to rebuild preview data that was freed after an
    // earlier GPU upload; the slicing steps stay cached.
    void regenerate_active_preview_data();
    // The Preview Detail preference changed: the editor re-runs every bed's G-code export, now when the Preview
    // is up, otherwise on the next Slice; the G-code viewer reloads its file.
    void preview_detail_changed();
    void reslice_FFF_until_step(PrintObjectStep step, const ModelObject &object, bool postpone_error_messages = false);

    void clear_before_change_volume(ModelVolume &mv, const std::string &notification_msg);
    void clear_before_change_mesh(int obj_idx, const std::string &notification_msg);
    void changed_mesh(int obj_idx);

    void changed_object(ModelObject &object);
    void changed_object(int obj_idx);
    void changed_objects(const std::vector<size_t> &object_idxs);
    void schedule_background_process(bool schedule = true);
    bool is_background_process_update_scheduled() const;
    void suppress_background_process(const bool stop_background_process);
    void force_invalidate_slice();
    void send_gcode();
    void send_gcode_inner(DynamicPrintConfig *physical_printer_config);
    void export_to_script();
    void eject_drive();

    std::optional<PrintHostJob> get_connect_print_host_job(bool multiple_beds);
    void connect_gcode();
    void connect_gcode_all();
    void printables_to_connect_gcode(const std::string &url);
    std::string get_upload_filename();

    // ---- the plate of a calibration test -----------------------------------------------------

    // True while the model carries a calibration.
    bool is_calibration_open() const;

    enum class CalibrationOpen
    {
        Opened,
        Refused,
        Cancelled
    };
    // The window's values, committed. False, with nothing changed, when they equal the committed
    // ones or no calibration is open. While calibration_can_rebuild is false the commit is held
    // and counted (CAL_COMMIT_HELD), the latest one kept, and it runs at the first update at
    // which the predicate is true.
    bool commit_calibration(const Luminary::CalibrationCommitted &committed);

    // The field in edit and its text as typed, kept until it is committed or cleared.
    void set_calibration_pending_edit(const std::string &id, const std::string &text);
    void clear_calibration_pending_edit();
    // Commits the pending edit, if there is one, through calibration_with_typed and
    // commit_calibration, and clears it. True when a commit ran or was held.
    bool commit_calibration_edit();

    // No drag of the 3D view is in progress, no mouse button is held on it, no arrange is running
    // and no undo snapshot is being suppressed.
    bool calibration_can_rebuild() const;

    // The gate of the exits. True when no calibration is open; otherwise true only for a
    // finished slice of the test as it now stands.
    bool calibration_output_gate();

    // The lock. True while a calibration is open: the caller then changes nothing and returns.
    // Shows the one line, as one notification that a second refusal does not stack, raises
    // CAL_LOCK_REFUSED and keeps site, a literal that names the caller, as the reason.
    bool calibration_refuses(const char *site);

    // The path test of a writer that takes its target from the user. True when the target is a
    // calibration file: the caller then writes nothing and returns. Shows the sentence of
    // target_is_calibration_file with the path and raises CAL_TARGET_REFUSED.
    bool refuses_calibration_target(const boost::filesystem::path &target);

    // What the six surfaces merge: the field states of the open test; nothing when none is.
    std::vector<Luminary::CalibrationFieldState> calibration_field_states() const;

    // Why the open test cannot slice, as of the last update; nothing while it can.
    std::vector<Luminary::CalibrationNoticeLine> calibration_notice() const;

    // The open test's title in the interface language; empty when none is open.
    std::string calibration_title() const;

    // Whether the scene's print is sequential: the print preset's value, and with a calibration
    // open the value its print has.
    bool scene_complete_objects() const;

#ifdef PREFLIGHT_TEST_HOOKS
    // The test hook's open of a calibration file by its path, read against the release's table. While
    // calibration_can_rebuild is false or a fault is being recovered it answers Refused with the plate
    // unchanged and *refused left with no code. The file is read first: a file the reader refuses
    // changes nothing, and *refused then contains its cause. Then the open project ends as it ends for
    // File > Open, through its own prompts; it returns Cancelled when the user cancels one. Then the plate is
    // reset, the test is built from the file's recipe with nothing committed and the print is
    // updated, all before the call returns. A test that cannot be built still opens, with its causes
    // and an empty plate. It asks nothing of its own and shows nothing: no question about units, parts
    // or versions.
    CalibrationOpen open_calibration(const boost::filesystem::path &path,
                                     Luminary::CalibrationCause *refused = nullptr);
    // The plate's state for the calibration test hook, as the fields of one JSON line.
    std::string calibration_probe() const;
    // The centre lines of the drawn pattern that the 3D view and the Preview's shells show for the test's first
    // object, as the fields of one JSON line.
    std::string calibration_shown_lines() const;
    // Makes calibration_can_rebuild behave as if the 3D view were being dragged.
    void set_calibration_test_drag(bool dragging);
    // Changes a test's object, the plate or the open test's recipe without going through the lock, for the rows
    // that break the seal and the row that reaches a guard.
    bool calibration_test_breach(const std::string &what);
#endif

    // ---- the calibration window, the way in and the runs -------------------------------------

    // Opens the test of the release's table with this id and the object of that number in the test's submenu, 1 for a
    // test with no submenu, read from the file of that row in the folder the menu reads. This is the only way to open a
    // calibration test, and the Calibration menu uses it. The file must be that row's test and number at one of the
    // row's versions. The open project ends through its own prompts, and the call returns Cancelled when the user
    // cancels one; then the plate is reset, the test is built and its window is shown. While calibration_can_rebuild is
    // false the open waits: nothing is read or asked, the latest test and its number are kept, the answer is Refused,
    // and the open runs when the predicate is true and no modal dialog is shown. A waiting open is dropped when the
    // project ends another way. A file that is missing or that the reader refuses opens nothing, asks nothing and is
    // reported in one box that names the row's file, counted as CAL_OPEN_TEST_FAILED. An id no row has, a number no row
    // of that id has and a row with no file name answer Refused and are counted as CAL_OPEN_NOT_LISTED.
    CalibrationOpen open_calibration_test(const std::string &id, int object);

    // Returns the interface language in the form a test's translations are keyed by, a catalog folder's code, or an
    // empty string for English.
    std::string calibration_language() const;
    // The folder the Calibration menu reads its tests' files from.
    boost::filesystem::path calibration_menu_folder() const;

    // Draws the calibration window on the canvas that is shown. Called once a frame by both canvases.
    void render_calibration_window();

    // A number that changes whenever the rows of the window must be built again: at both ends of an update
    // with a calibration open, when a commit is held and when it is taken, and when the test's run list,
    // what Restore left out or what was entered into a run's field changes.
    uint64_t calibration_rows_count() const;
    // The rows of the open test's window as they now stand; none when no calibration is open.
    std::vector<Luminary::CalibrationRow> calibration_rows() const;

    // The committed values with one field back at its default, committed.
    bool commit_calibration_default(const std::string &id);
    // The committed values with one option picked, committed: id "extruder" takes the tool, counted from 1.
    bool commit_calibration_choice(const std::string &id, const std::string &option);
    // A run's values held to the open test's recipe and committed as one commit; what was left out is kept
    // for the rows. False when the test has no run of that number.
    bool restore_calibration_run(uint64_t number);
    // The run taken off the test's list. False where the list could not be written: one notification says so,
    // and CAL_RUN_DELETE_FAILED rises.
    bool delete_calibration_run(uint64_t number);
    // The text entered into the field of the run of that number, kept for the window's rows until a test is opened
    // or the test ends, and never written to a file. An empty text takes the run's entry away. Nothing is kept
    // while no calibration is open.
    void set_calibration_measured(uint64_t run, const std::string &text);
    // The jump to the field of a setting the window names: the tab, its page and the field, with the Filament
    // tab moved to the link's extruder first. A link with no row or no page does nothing. One whose page holds
    // no field of the key lands on the page and focuses nothing. Each raises CAL_LINK_NO_TARGET.
    void jump_to_calibration_link(const Luminary::CalibrationRowLink &link);

#ifdef PREFLIGHT_TEST_HOOKS
    // The window for the calibration test hook, as the fields of one JSON line.
    std::string calibration_window_probe() const;
    // One event of the window, as its renderer sends it.
    void calibration_window_test_event(const Luminary::CalibrationWindowEvent &event);
    // The window moved as a drag of its title bar leaves it, and the keyboard put into a field.
    void calibration_window_test_move(float left, float top);
    void calibration_window_test_focus(const std::string &row_id);
    // The text field of a Number row or of a Run row as the window's last frame drew it; false where it drew none.
    bool calibration_window_field_rect(const std::string &row_id, Luminary::CalibrationRect &rect) const;
#endif

    void take_snapshot(const std::string &snapshot_name);
    void take_snapshot(const wxString &snapshot_name);
    void take_snapshot(const std::string &snapshot_name, UndoRedo::SnapshotType snapshot_type);
    void take_snapshot(const wxString &snapshot_name, UndoRedo::SnapshotType snapshot_type);
    void set_plater_dirty(bool is_dirty);

    void undo();
    void redo();
    void undo_to(int selection);
    void redo_to(int selection);
    bool undo_redo_string_getter(const bool is_undo, int idx, const char **out_text);
    void undo_redo_topmost_string_getter(const bool is_undo, std::string &out_text);
    // For the memory statistics.
    const Luminary::UndoRedo::Stack &undo_redo_stack_main() const;
    void clear_undo_redo_stack_main();
    // Enter / leave the Gizmos specific Undo / Redo stack.
    void enter_gizmos_stack();
    void leave_gizmos_stack();

    bool update_filament_colors_in_full_config();
    void on_config_change(const DynamicPrintConfig &config);
    void force_filament_colors_update();
    void force_filament_cb_update();
    void force_print_bed_update();
    // On activating the parent window.
    void on_activate(bool active);

    // Extruder colors: the printer's extruder_colour where set, else the filament color (Tool
    // view, thumbnails).
    std::vector<std::string> get_extruder_color_strings_from_plater_config(
        const GCodeProcessorResult *const result = nullptr) const;
    // Filament colors only (the filament color print view).
    std::vector<std::string> get_filament_color_strings(const GCodeProcessorResult *const result = nullptr) const;
    // Filament colors followed by the color-change colors (the Color print view).
    std::vector<std::string> get_color_strings_for_color_print(const GCodeProcessorResult *const result = nullptr) const;
    std::vector<ColorRGBA> get_extruder_colors_from_plater_config() const;
    std::vector<ColorRGBA> get_colors_for_color_print() const;

    void update_menus();
    void show_action_buttons(const bool is_ready_to_slice) const;
    void show_action_buttons() const;
    void show_autoslicing_action_buttons() const;

    wxString get_project_filename(const wxString &extension = wxEmptyString) const;
    void set_project_filename(const wxString &filename);

    bool is_export_gcode_scheduled() const;

    const Selection &get_selection() const;
    int get_selected_object_idx();
    bool is_single_full_object_selection() const;
    GLCanvas3D *canvas3D();
    const GLCanvas3D *canvas3D() const;
    GLCanvas3D *get_current_canvas3D();

    void render_sliders(GLCanvas3D &canvas);

    void arrange(bool current_bed_only);
    void arrange(Worker &w, const ArrangeSelectionMode &selected);

    void set_current_canvas_as_dirty();
    void unbind_canvas_event_handlers();
    void reset_canvas_volumes();

    PrinterTechnology printer_technology() const;
    const DynamicPrintConfig *config() const;
    bool set_printer_technology(PrinterTechnology printer_technology);

    void copy_selection_to_clipboard();
    void paste_from_clipboard();
    void mirror(Axis axis);
    void split_object();
    void split_volume();

    bool can_delete() const;
    bool can_delete_all() const;
    bool can_increase_instances() const;
    bool can_decrease_instances(int obj_idx = -1) const;
    bool can_set_instance_to_object() const;
    bool can_fix_through_winsdk() const;
    bool can_simplify() const;
    bool can_split_to_objects() const;
    bool can_split_to_volumes() const;
    bool can_arrange() const;
    bool can_layers_editing() const;
    bool can_paste_from_clipboard() const;
    bool can_copy_to_clipboard() const;
    bool can_undo() const;
    bool can_redo() const;
    bool can_reload_from_disk() const;
    bool can_replace_with_stl() const;
    bool can_mirror() const;
    bool can_split(bool to_objects) const;
    bool can_scale_to_print_volume() const;

    void msw_rescale();
    void sys_color_changed();

    bool init_view_toolbar();
    void enable_view_toolbar(bool enable);
    bool init_collapse_toolbar();
    void enable_collapse_toolbar(bool enable);

    const Camera &get_camera() const;
    Camera &get_camera();

#if ENABLE_ENVIRONMENT_MAP
    void init_environment_texture();
    unsigned int get_environment_texture_id() const;
#endif // ENABLE_ENVIRONMENT_MAP

    const BuildVolume &build_volume() const;

    const GLToolbar &get_view_toolbar() const;
    GLToolbar &get_view_toolbar();

    const GLToolbar &get_collapse_toolbar() const;
    GLToolbar &get_collapse_toolbar();

    void set_preview_layers_slider_values_range(int bottom, int top);

    void update_preview_moves_slider(std::optional<int> visible_range_min = std::nullopt,
                                     std::optional<int> visible_range_max = std::nullopt);
    void enable_preview_moves_slider(bool enable);

    void reset_gcode_toolpaths();
    void reset_last_loaded_gcode() { m_last_loaded_gcode = ""; }

    const Mouse3DController &get_mouse3d_controller() const;
    Mouse3DController &get_mouse3d_controller();

    void set_bed_shape() const;
    void set_bed_shape(const Pointfs &shape, const double max_print_height, const std::string &custom_texture,
                       const std::string &custom_model, bool force_as_custom = false) const;
    void set_default_bed_shape() const;

    NotificationManager *get_notification_manager();
    const NotificationManager *get_notification_manager() const;

    // Notes dialog methods
    void show_notes_dialog(int preselect_object_idx = -1);
    void toggle_notes_dialog();
    void render_notes_dialog();

    UserAccount *get_user_account();
    const UserAccount *get_user_account() const;

    void toggle_remember_user_account_session();
    void act_with_user_account();

    void init_notification_manager();

    void bring_instance_forward();

    // ROII wrapper for suppressing the Undo / Redo snapshot to be taken.
    class SuppressSnapshots
    {
    public:
        SuppressSnapshots(Plater *plater) : m_plater(plater) { m_plater->suppress_snapshots(); }
        ~SuppressSnapshots() { m_plater->allow_snapshots(); }

    private:
        Plater *m_plater;
    };

    // RAII wrapper for taking an Undo / Redo snapshot while disabling the snapshot taking by the methods called from inside this snapshot.
    class TakeSnapshot
    {
    public:
        TakeSnapshot(Plater *plater, const std::string &snapshot_name);
        TakeSnapshot(Plater *plater, const wxString &snapshot_name) : m_plater(plater)
        {
            m_plater->take_snapshot(snapshot_name);
            m_plater->suppress_snapshots();
        }
        TakeSnapshot(Plater *plater, const std::string &snapshot_name, UndoRedo::SnapshotType snapshot_type);
        TakeSnapshot(Plater *plater, const wxString &snapshot_name, UndoRedo::SnapshotType snapshot_type)
            : m_plater(plater)
        {
            m_plater->take_snapshot(snapshot_name, snapshot_type);
            m_plater->suppress_snapshots();
        }

        ~TakeSnapshot() { m_plater->allow_snapshots(); }

    private:
        Plater *m_plater;
    };

    bool inside_snapshot_capture();

    // The crash report's breadcrumb for a workflow action, noted when constructed by the outermost of nested
    // ones; the snapshots taken while one lives are not noted again as other edits. With `note` false it only
    // keeps those snapshots from being noted. UI thread only.
    class CrashActionNote
    {
    public:
        explicit CrashActionNote(Luminary::crash::Action action, bool note = true);
        ~CrashActionNote();
        CrashActionNote(const CrashActionNote &) = delete;
        CrashActionNote &operator=(const CrashActionNote &) = delete;
    };

    // What a recovery copy holds: the restarted instance compares the objects, instances and volumes it loaded
    // with those written; the triangles are information only, as loading a 3MF may repair a mesh
    struct RecoveryCounts
    {
        uint64_t objects{0};
        uint64_t instances{0};
        uint64_t volumes{0};
        uint64_t triangles{0};
    };
    // Crash recovery in the process that faulted: a running slice is told to stop, never waited for
    void cancel_slicing_without_waiting();
    // Crash recovery in the process that faulted: the project written to `path` by store_3mf with the full
    // configuration, without a thumbnail, a dialog, a rename of the open project or a recent-projects entry.
    // The counts are the model's. False with a reason that names no path or object on failure.
    bool write_recovery_copy(const std::string &path, std::string &reason, RecoveryCounts &counts);
    // The restarted instance: a recovery copy loaded under its own name, marked modified and kept out of the
    // recent projects. Its first save is a Save As that suggests `original` (empty for a project never saved).
    // The counts are those of the model loaded.
    bool load_recovery_copy(const wxString &copy, const wxString &original, RecoveryCounts &counts);
    // The open project is a recovery copy that no Save As has replaced yet
    bool is_recovery_copy_open() const;

    void toggle_render_statistic_dialog();
    bool is_render_statistic_dialog_visible() const;

    void set_keep_current_preview_type(bool value);

    // Wrapper around wxWindow::PopupMenu to suppress error messages popping out while tracking the popup menu.
    bool PopupMenu(wxMenu *menu, const wxPoint &pos = wxDefaultPosition);
    bool PopupMenu(wxMenu *menu, int x, int y) { return this->PopupMenu(menu, wxPoint(x, y)); }

    // get same Plater/ObjectList menus
    wxMenu *object_menu();
    wxMenu *part_menu();
    wxMenu *text_part_menu();
    wxMenu *svg_part_menu();
    wxMenu *default_menu();
    wxMenu *instance_menu();
    wxMenu *multi_selection_menu();

private:
    std::optional<fs_path> get_default_output_file();
    std::optional<wxString> check_output_path_has_error(const boost::filesystem::path &path) const;
    std::optional<fs_path> get_output_path(const std::string &start_dir, const fs_path &default_output_file);
    std::optional<fs_path> get_multiple_output_dir(const std::string &start_dir);

    void export_gcode_to_path(const fs_path &output_path, const std::function<void(bool)> &export_callback);
    void reslice_until_step_inner(int step, const ModelObject &object, bool postpone_error_messages);

    // Where an open of a calibration file was held because the plate could not be rebuilt
    struct CalibrationOpenHold
    {
        const char *clause = nullptr; // the clause that held it; null: it was not held
        bool after_questions = false; // the open project's questions had been answered before it
    };
    // How an open reads its file. It returns the reader's answer, or absent when there is no file.
    using CalibrationReading = std::function<Luminary::CalibrationTestRead()>;
    // The open of open_calibration_test, and of the test hook's open by a path. reading runs after the plate's test and
    // before the open project's questions; a file it returns as absent or refused changes nothing, and *failed then
    // contains what it returned. project_end_asked: the caller has asked the open project's questions, and they are not
    // asked again. With hold given, an open the plate holds is reported there and the caller counts its own wait; a
    // fault is counted here whoever calls.
    CalibrationOpen run_calibration_open(const CalibrationReading &reading, Luminary::CalibrationTestRead *failed,
                                         bool project_end_asked, CalibrationOpenHold *hold);
    // Runs the open of open_calibration_test. An open that waits runs it again with the same object, passing whether it
    // asked the open project's questions.
    CalibrationOpen open_calibration_row(const std::string &id, int object, bool project_end_asked);

    struct priv;
    std::unique_ptr<priv> p;

    // Set true during PopupMenu() tracking to suppress immediate error message boxes.
    // The error messages are collected to m_tracking_popup_menu_error_message instead and these error messages
    // are shown after the pop-up dialog closes.
    bool m_tracking_popup_menu = false;
    wxString m_tracking_popup_menu_error_message;

    wxString m_last_loaded_gcode;

    void suppress_snapshots();
    void allow_snapshots();

    friend class SuppressBackgroundProcessingUpdate;
};

class SuppressBackgroundProcessingUpdate
{
public:
    SuppressBackgroundProcessingUpdate();
    ~SuppressBackgroundProcessingUpdate();

private:
    bool m_was_scheduled;
};

class PlaterAfterLoadAutoArrange
{
    bool m_enabled{false};

public:
    PlaterAfterLoadAutoArrange();
    ~PlaterAfterLoadAutoArrange();
    void disable() { m_enabled = false; }
};

} // namespace DSKY
