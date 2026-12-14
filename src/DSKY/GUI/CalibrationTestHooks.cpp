///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "CalibrationTestHooks.hpp"

#include "3DScene.hpp"
#include "Event.hpp"
#include "GLCanvas3D.hpp"
#include "GLToolbar.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "GUI_ObjectLayers.hpp"
#include "GUI_ObjectList.hpp"
#include "GUI_ObjectManipulation.hpp"
#include "GUI_ObjectSettings.hpp"
#include "GuiTestHooks.hpp"
#include "I18N.hpp"
#include "ImGuiWrapper.hpp"
#include "MainFrame.hpp"
#include "ModernTabBar.hpp"
#include "NotificationManager.hpp"
#include "ObjectDataViewModel.hpp"
#include "Plater.hpp"
#include "Selection.hpp"
#include "Sidebar.hpp"
#include "Tab.hpp"
#include "ThemePalette.hpp"
#include "Gizmos/GLGizmoEmboss.hpp"
#include "Gizmos/GLGizmoSVG.hpp"
#include "Gizmos/GLGizmosManager.hpp"
#include "Jobs/ArrangeJob2.hpp"
#include "luminary/calibration/Calibration.hpp"
#include "luminary/calibration/CalibrationPlate.hpp"
#include "luminary/calibration/CalibrationRows.hpp"
#include "luminary/calibration/CalibrationRuns.hpp"
#include "luminary/calibration/CalibrationWindowModel.hpp"
#include "luminary/core/Prelude.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/mesh/core/TriangleMesh.hpp"
#include "luminary/model/edit/ModelProcessing.hpp"
#include "luminary/model/scene/Model.hpp"
#include "luminary/platform/crash/CrashReport.hpp"
#include "luminary/platform/paths/Paths.hpp"
#include "luminary/presets/app_config/AppConfig.hpp"
#include "luminary/presets/bundle/PresetBundle.hpp"

#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>

#include <wx/dataview.h>
#include <wx/dialog.h>
#include <wx/event.h>
#include <wx/glcanvas.h>
#include <wx/timer.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iomanip>
#include <locale>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace DSKY::CalibrationTestHooks
{
namespace
{

// ---- the script ---------------------------------------------------------------------------------

// One action of PREFLIGHT_CAL_SCRIPT
struct Step
{
    long long ms = 0;
    std::string action;
    // Why the step cannot run, found when the script was read
    std::string error;
};

// The script's steps grouped by time, in ascending time: the steps of one group run in one turn of the event loop
std::vector<std::vector<Step>> s_groups;
// The script's clock: the moment the main window was up
std::chrono::steady_clock::time_point s_start = std::chrono::steady_clock::now();
// Set once an action closed the frame; a group armed before that runs nothing
bool s_ended = false;
// The files the script's last app_drop: dropped, which lock:drop_files drops again; empty before the first
std::vector<std::string> s_drop_paths;

std::string env(const char *name)
{
    const char *value = std::getenv(name);
    return value != nullptr ? value : "";
}

long long elapsed_ms()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - s_start).count();
}

// Runs fn once, ms from now, from a one-shot timer that is deleted after it fires
void after_ms(long long ms, std::function<void()> fn)
{
    auto *timer = new wxTimer();
    timer->Bind(wxEVT_TIMER,
                [timer, fn = std::move(fn)](wxTimerEvent &)
                {
                    timer->Stop();
                    wxGetApp().CallAfter([timer]() { delete timer; });
                    fn();
                });
    timer->StartOnce(int(std::clamp<long long>(ms, 1, 24LL * 3600 * 1000)));
}

std::string trimmed(const std::string &text)
{
    const size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        return {};
    return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

// "<ms>:<action>[;<ms>:<action>...]": a step whose time is not a whole number of milliseconds runs first and reports
// itself malformed. Equal times keep the order written.
std::vector<std::vector<Step>> parse_script(const std::string &value)
{
    std::vector<Step> steps;
    std::istringstream entries(value);
    for (std::string entry; std::getline(entries, entry, ';');)
    {
        entry = trimmed(entry);
        if (entry.empty())
            continue;
        Step step;
        const size_t colon = entry.find(':');
        const std::string ms_text = colon == std::string::npos ? std::string() : trimmed(entry.substr(0, colon));
        step.action = colon == std::string::npos ? entry : trimmed(entry.substr(colon + 1));
        if (!ms_text.empty() && ms_text.size() <= 9 && ms_text.find_first_not_of("0123456789") == std::string::npos)
            step.ms = std::atoll(ms_text.c_str());
        else
            step.error = "malformed_step";
        steps.push_back(std::move(step));
    }
    std::stable_sort(steps.begin(), steps.end(), [](const Step &a, const Step &b) { return a.ms < b.ms; });
    std::vector<std::vector<Step>> groups;
    for (Step &step : steps)
    {
        if (groups.empty() || groups.back().front().ms != step.ms)
            groups.emplace_back();
        groups.back().push_back(std::move(step));
    }
    return groups;
}

// ---- the trace ----------------------------------------------------------------------------------

// The text as the inside of a JSON string: quote and backslash escaped, bytes below 0x20 as \u00XX
std::string json_escape(const std::string &text)
{
    std::string escaped;
    for (const char c : text)
    {
        if (c == '"' || c == '\\')
            escaped += {'\\', c};
        else if (static_cast<unsigned char>(c) < 0x20)
        {
            char code[8];
            std::snprintf(code, sizeof(code), "\\u%04x", static_cast<unsigned int>(static_cast<unsigned char>(c)));
            escaped += code;
        }
        else
            escaped += c;
    }
    return escaped;
}

std::string json_text(const char *name, const std::string &value)
{
    return std::string(", \"") + name + "\": \"" + json_escape(value) + "\"";
}

std::string json_int(const char *name, long long value)
{
    return std::string(", \"") + name + "\": " + std::to_string(value);
}

std::string json_list(const char *name, const std::vector<std::string> &values)
{
    std::string list;
    for (const std::string &value : values)
        list += (list.empty() ? "\"" : ", \"") + json_escape(value) + "\"";
    return std::string(", \"") + name + "\": [" + list + "]";
}

std::string yes_no(bool value)
{
    return value ? "yes" : "no";
}

// A number as JSON writes it, whatever the process's locale
std::string number_text(double value)
{
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(10) << value;
    return out.str();
}

// A probe's fields as the tail of a JSON object (a leading comma, no braces), whichever of the three forms they come
// in: bare, with a leading comma, or as a whole object. No field is read or named
std::string as_fields(const std::string &probe)
{
    std::string fields = trimmed(probe);
    if (fields.size() >= 2 && fields.front() == '{' && fields.back() == '}')
        fields = trimmed(fields.substr(1, fields.size() - 2));
    if (!fields.empty() && fields.front() == ',')
        fields = trimmed(fields.substr(1));
    return fields.empty() ? std::string() : ", " + fields;
}

std::string probe_fields(const Plater &plater)
{
    return as_fields(plater.calibration_probe());
}

// One line of PREFLIGHT_CAL_TRACE: the time, the action as written, its own fields, then the plater's probe
void trace(const std::string &action, const std::string &fields)
{
    const std::string path = env("PREFLIGHT_CAL_TRACE");
    if (path.empty())
        return;
    std::string probe;
    if (const Plater *plater = wxGetApp().plater())
        probe = probe_fields(*plater);
    boost::nowide::ofstream out(path, std::ios::app | std::ios::binary);
    out << "{\"t_ms\": " << std::to_string(elapsed_ms()) << ", \"action\": \"" << json_escape(action) << "\"" << fields
        << probe << "}\n"
        << std::flush;
}

// ---- small readers ------------------------------------------------------------------------------

// A whole number of one to nine digits, no sign and no space
bool parse_digits(const std::string &text, int &number)
{
    if (text.empty() || text.size() > 9 || text.find_first_not_of("0123456789") != std::string::npos)
        return false;
    number = std::atoi(text.c_str());
    return true;
}

// A number with a point for its decimal separator, the whole text and nothing else
bool parse_number(const std::string &text, double &value)
{
    std::istringstream in(trimmed(text));
    in.imbue(std::locale::classic());
    in >> value;
    return !in.fail() && in.peek() == std::char_traits<char>::eof();
}

// "<name>=<text>": false when there is no name
bool split_assignment(const std::string &rest, std::string &name, std::string &text)
{
    const size_t equals = rest.find('=');
    if (equals == std::string::npos || equals == 0)
        return false;
    name = rest.substr(0, equals);
    text = rest.substr(equals + 1);
    return true;
}

// The preset type a target names: print, filament or printer, before any @<n>
bool preset_type_of(const std::string &target, Preset::Type &type)
{
    const std::string name = target.substr(0, target.find('@'));
    if (name == "print")
        type = Preset::TYPE_PRINT;
    else if (name == "filament")
        type = Preset::TYPE_FILAMENT;
    else if (name == "printer")
        type = Preset::TYPE_PRINTER;
    else
        return false;
    return true;
}

boost::filesystem::path path_of(const std::string &utf8)
{
    return into_path(from_u8(utf8));
}

// The committed values of the model's test; none when no test is open
Luminary::CalibrationCommitted committed_values(const Plater &plater)
{
    const Luminary::CalibrationPtr &calibration = plater.model().calibration();
    return calibration ? calibration->committed() : Luminary::CalibrationCommitted{};
}

// The value of a registered counter; 0 for a name the registry does not hold yet
uint64_t counter_value(const char *name)
{
    for (const auto &[row, value] : Luminary::DbgCounters::inst().values())
        if (row == name)
            return value;
    return 0;
}

// Every counter above 0 with its value, as one JSON object sorted by name
std::string counters_object()
{
    std::vector<std::pair<std::string, uint64_t>> rows = Luminary::DbgCounters::inst().values();
    std::sort(rows.begin(), rows.end());
    std::string object;
    for (const auto &[name, value] : rows)
        if (value > 0)
            object += (object.empty() ? "\"" : ", \"") + json_escape(name) + "\": " + std::to_string(value);
    return "{" + object + "}";
}

// ---- the plate ----------------------------------------------------------------------------------

// The object at a place of the plate's list, counted from 0, selected as a click on it in the object list selects it,
// which selects it in the 3D view too. False when the plate holds no object there
bool select_object(Plater &plater, size_t index)
{
    ObjectList *object_list = wxGetApp().obj_list();
    if (index >= plater.model().objects.size() || object_list == nullptr || object_list->GetModel()->IsEmpty())
        return false;
    object_list->UnselectAll();
    object_list->Select(object_list->GetModel()->GetItemById(int(index)));
    object_list->selection_changed();
    return true;
}

// The first object selected: every site of the lock reads and changes the first object
bool select_first_object(Plater &plater)
{
    return select_object(plater, 0);
}

// The place in the plate's list of the object move: selects, set by select:; the first until a select: names another
size_t s_move_object = 0;

// The selection moved as a drag in the 3D view ends it: translated, then GLCanvas3D::do_move with its snapshot
void move_selection(Plater &plater, const Vec3d &displacement)
{
    GLCanvas3D *canvas = plater.canvas3D();
    Selection &selection = canvas->get_selection();
    selection.setup_cache();
    TransformationType transformation_type;
    transformation_type.set_relative();
    selection.translate(displacement, transformation_type);
    canvas->do_move("Move Object");
}

// Whether the 3D view shows the first object's first instance as the model holds it: model where the instance matrix
// of every volume of that instance in the scene equals the model's within 1e-9, differs otherwise and where the
// scene holds no such volume
std::string scene_state(Plater &plater)
{
    const ModelObject &object = *plater.model().objects.front();
    if (object.instances.empty())
        return "differs";
    const Transform3d &model_matrix = object.instances.front()->get_matrix();
    bool found = false;
    for (const GLVolume *volume : plater.canvas3D()->get_volumes().volumes)
    {
        if (volume == nullptr || volume->is_wipe_tower() || volume->object_idx() != 0 || volume->instance_idx() != 0 ||
            volume->volume_idx() < 0)
            continue;
        found = true;
        const Transform3d &scene_matrix = volume->get_instance_transformation().get_matrix();
        if ((scene_matrix.matrix() - model_matrix.matrix()).cwiseAbs().maxCoeff() > 1e-9)
            return "differs";
    }
    return found ? "model" : "differs";
}

// The fields a site adds to its own line, gathered while it runs
std::string s_site_fields;

// The selection turned 10 degrees about Z as a rotation in the sidebar's field turns a whole instance
void turn_selection(Selection &selection)
{
    TransformationType transformation_type;
    transformation_type.set_relative();
    if (selection.is_single_full_instance())
        transformation_type.set_independent();
    selection.setup_cache();
    selection.rotate(Vec3d(0., 0., PI / 18.), transformation_type);
}

// One of the four transforms other than the move: the selection changed in the scene as a gizmo or a field leaves
// it, the scene read (scene_before), the transform that writes it into the model called, the scene read again (scene)
void run_transform(Plater &plater, const std::function<void(Selection &)> &change,
                   const std::function<void(GLCanvas3D &)> &transform)
{
    GLCanvas3D &canvas = *plater.canvas3D();
    change(canvas.get_selection());
    s_site_fields += json_text("scene_before", scene_state(plater));
    transform(canvas);
    s_site_fields += json_text("scene", scene_state(plater));
}

// The first object's first height range; false when it holds none
bool first_range(Plater &plater, t_layer_height_range &range)
{
    const ModelObject &object = *plater.model().objects.front();
    if (object.layer_config_ranges.empty())
        return false;
    range = object.layer_config_ranges.begin()->first;
    return true;
}

// The control's event posted to the 3D view's canvas, as its toolbar item posts it
std::string post_canvas_event(Plater &plater, wxEventType type)
{
    wxGLCanvas *canvas = plater.canvas3D()->get_wxglcanvas();
    if (canvas == nullptr)
        return "no_canvas";
    wxPostEvent(canvas, SimpleEvent(type));
    return {};
}

// The middle of the 3D view, where a dropped or placed SVG or text lands
Vec2d canvas_middle(Plater &plater)
{
    const wxSize size = plater.canvas3D()->get_wxglcanvas()->GetClientSize();
    return Vec2d(0.5 * size.GetWidth(), 0.5 * size.GetHeight());
}

GLGizmoSVG *svg_gizmo(Plater &plater)
{
    return dynamic_cast<GLGizmoSVG *>(plater.canvas3D()->get_gizmos_manager().get_gizmo(GLGizmosManager::Svg));
}

GLGizmoEmboss *text_gizmo(Plater &plater)
{
    return dynamic_cast<GLGizmoEmboss *>(plater.canvas3D()->get_gizmos_manager().get_gizmo(GLGizmosManager::Emboss));
}

// A shipped SVG, for the overloads that take a file
std::string svg_file()
{
    return Luminary::resources_dir() + "/icons/add.svg";
}

// The shipped box of the shape gallery
std::string gallery_box()
{
    return Luminary::resources_dir() + "/shapes/box.stl";
}

// The folder of the launch: the trace's, else the system's temporary folder
boost::filesystem::path launch_folder()
{
    const std::string trace_path = env("PREFLIGHT_CAL_TRACE");
    if (!trace_path.empty())
    {
        const boost::filesystem::path folder = path_of(trace_path).parent_path();
        if (!folder.empty())
            return folder;
    }
    return boost::filesystem::temp_directory_path();
}

// A file the gate wrote into the launch's folder, dropped on the window alone; no_file when the folder holds no such
// file
std::string drop_launch_file(Plater &plater, const char *name)
{
    const boost::filesystem::path path = launch_folder() / name;
    boost::system::error_code ec;
    if (!boost::filesystem::is_regular_file(path, ec))
        return "no_file";
    wxArrayString files;
    files.Add(from_path(path));
    plater.load_files(files);
    return {};
}

// ---- the sidebar's four fields ------------------------------------------------------------------

// The first object's Z value of a row of the sidebar's fields, in the model and in the field's units: the instance's
// offset and its size in mm (inches with imperial units), its rotation in degrees, its scale in percent
double field_model_value(Plater &plater, const std::string &row)
{
    const ModelObject &object = *plater.model().objects.front();
    if (object.instances.empty())
        return 0.;
    const ModelInstance &instance = *object.instances.front();
    const bool inches = wxGetApp().app_config->get_bool("use_inches");
    if (row == "position")
        return instance.get_offset().z() * (inches ? ObjectManipulation::mm_to_in : 1.);
    if (row == "rotation")
        return instance.get_rotation().z() * 180. / PI;
    if (row == "scale")
        return instance.get_scaling_factor().z() * 100.;
    return object.instance_bounding_box(0).size().z() * (inches ? ObjectManipulation::mm_to_in : 1.);
}

// The field's change as its handler hands it to ObjectManipulation::on_change: the panel filled from the selection
// first, since the change returns while the panel's cache is empty, then a value the field cannot hold already: the
// model's own value and 1 more
std::string change_field(Plater &plater, const std::string &row)
{
    ObjectManipulation *manipulation = wxGetApp().obj_manipul();
    if (manipulation == nullptr || plater.model().objects.front()->instances.empty())
        return "no_field";
    manipulation->set_dirty();
    manipulation->update_if_dirty();
    manipulation->on_change(row, 2, field_model_value(plater, row) + 1.);
    return {};
}

// ---- the lock's sites ---------------------------------------------------------------------------

// How a site is reached: its own function, the public function in front of it, the control's event posted to the
// 3D view's canvas, the sidebar field's change, or a move of the selection
enum class By
{
    Itself,
    Function,
    Event,
    Field,
    Move
};

const char *by_name(By by)
{
    switch (by)
    {
    case By::Itself:
        return "itself";
    case By::Function:
        return "function";
    case By::Event:
        return "event";
    case By::Field:
        return "field";
    case By::Move:
        return "move";
    }
    return "";
}

// One site the hook drives, with the first object of the plate selected. drive returns why it could not run, empty
// when it ran; row names the sidebar field's row for a field's site
struct LockSite
{
    const char *token;
    By by;
    std::string (*drive)(Plater &plater);
    const char *row = nullptr;
};

ObjectList &list()
{
    return *wxGetApp().obj_list();
}

// The tokens of every site the hook drives, in the order of the sites' tables
const LockSite LOCK_SITES[] = {
    // The plater's own sites
    {"export_3mf", By::Itself,
     [](Plater &p) -> std::string
     {
         p.export_3mf(launch_folder() / "lock_export_3mf.3mf");
         return {};
     }},
    {"add_model", By::Itself,
     [](Plater &p) -> std::string
     {
         p.add_model();
         return {};
     }},
    // The gallery's box loaded as a model, through the public function in front of the site
    {"load_files", By::Function,
     [](Plater &p) -> std::string
     {
         p.load_files(std::vector<boost::filesystem::path>{path_of(gallery_box())}, true, false);
         return {};
     }},
    // The drop's three refusals, each reached through the drop itself. The first two drop a file the gate wrote into
    // the launch's folder: a 3MF with no settings that preFlight did not save, and a preFlight project, which the
    // launch's settings import as geometry alone
    {"drop_model_3mf", By::Itself, [](Plater &p) -> std::string { return drop_launch_file(p, "lock_drop_model.3mf"); }},
    {"drop_project_geometry", By::Itself,
     [](Plater &p) -> std::string { return drop_launch_file(p, "lock_drop_project.3mf"); }},
    {"drop_files", By::Itself,
     [](Plater &p) -> std::string
     {
         // The files the script's last app_drop: dropped, else the gallery's box
         wxArrayString files;
         for (const std::string &path : s_drop_paths)
             files.Add(from_u8(path));
         if (files.IsEmpty())
             files.Add(from_u8(gallery_box()));
         p.load_files(files);
         return {};
     }},
    {"replace", By::Function,
     [](Plater &p) -> std::string
     {
         p.replace_with_stl();
         return {};
     }},
    {"reload", By::Function,
     [](Plater &p) -> std::string
     {
         p.reload_from_disk();
         return {};
     }},
    {"reload_all", By::Function,
     [](Plater &p) -> std::string
     {
         p.reload_all_from_disk();
         return {};
     }},
    {"import_config", By::Itself,
     [](Plater &p) -> std::string
     {
         p.extract_config_from_project();
         return {};
     }},
    {"copies_more", By::Itself,
     [](Plater &p) -> std::string
     {
         p.increase_instances();
         return {};
     }},
    {"copies_fewer", By::Itself,
     [](Plater &p) -> std::string
     {
         p.decrease_instances();
         return {};
     }},
    {"copies_set", By::Itself,
     [](Plater &p) -> std::string
     {
         p.set_number_of_copies();
         return {};
     }},
    {"fill_bed", By::Itself,
     [](Plater &p) -> std::string
     {
         p.fill_bed_with_instances();
         return {};
     }},
    {"paste", By::Itself,
     [](Plater &p) -> std::string
     {
         p.paste_from_clipboard();
         return {};
     }},
    {"remove", By::Function,
     [](Plater &p) -> std::string
     {
         p.remove(0);
         return {};
     }},
    {"delete_object", By::Function,
     [](Plater &p) -> std::string
     {
         p.delete_object_from_model(0);
         return {};
     }},
    {"delete_all", By::Event, [](Plater &p) -> std::string { return post_canvas_event(p, EVT_GLTOOLBAR_DELETE_ALL); }},
    {"delete_all_confirm", By::Itself,
     [](Plater &p) -> std::string
     {
         p.reset_with_confirm();
         return {};
     }},
    {"remove_selected", By::Itself,
     [](Plater &p) -> std::string
     {
         p.remove_selected();
         return {};
     }},
    {"plater_mirror", By::Function,
     [](Plater &p) -> std::string
     {
         p.mirror(Luminary::X);
         return {};
     }},
    {"split", By::Function,
     [](Plater &p) -> std::string
     {
         p.split_object();
         return {};
     }},
    {"split_volume", By::Function,
     [](Plater &p) -> std::string
     {
         p.split_volume();
         return {};
     }},
    {"scale_to_fit", By::Function,
     [](Plater &p) -> std::string
     {
         p.scale_selection_to_fit_print_volume();
         return {};
     }},
    {"convert", By::Itself,
     [](Plater &p) -> std::string
     {
         p.convert_unit(ConversionType::CONV_FROM_INCH);
         return {};
     }},
    {"cut", By::Itself,
     [](Plater &p) -> std::string
     {
         p.apply_cut_object_to_model(0, ModelObjectPtrs());
         return {};
     }},
    {"layers_editing", By::Itself,
     [](Plater &p) -> std::string
     {
         p.toggle_layers_editing(true);
         return {};
     }},
    {"layers_editing_toolbar", By::Event,
     [](Plater &p) -> std::string { return post_canvas_event(p, EVT_GLTOOLBAR_LAYERSEDITING); }},
    {"export_all", By::Itself,
     [](Plater &p) -> std::string
     {
         p.export_all_gcodes(false);
         return {};
     }},
    // The arrange of the whole plate. Arrange pressed with a test open puts the objects at their places instead and
    // never reaches it, so the site is called by itself
    {"arrange", By::Itself,
     [](Plater &p) -> std::string
     {
         p.arrange(p.get_ui_job_worker(), ArrangeSelectionMode::Full);
         return {};
     }},

    // The object list's sites
    {"add_part", By::Itself,
     [](Plater &) -> std::string
     {
         list().load_subobject(ModelVolumeType::MODEL_PART);
         return {};
     }},
    {"add_generic_part", By::Itself,
     [](Plater &) -> std::string
     {
         list().load_generic_subobject("Box", ModelVolumeType::MODEL_PART);
         return {};
     }},
    {"add_shape", By::Itself,
     [](Plater &) -> std::string
     {
         list().load_shape_object("Box");
         return {};
     }},
    {"add_gallery", By::Itself,
     [](Plater &) -> std::string
     {
         list().load_shape_object_from_gallery();
         return {};
     }},
    {"add_gallery_files", By::Itself,
     [](Plater &) -> std::string
     {
         wxArrayString files;
         files.Add(from_u8(gallery_box()));
         list().load_shape_object_from_gallery(files);
         return {};
     }},
    {"add_mesh", By::Itself,
     [](Plater &) -> std::string
     {
         list().load_mesh_object(Luminary::make_cube(10., 10., 10.), "Cube");
         return {};
     }},
    {"paste_layers", By::Itself,
     [](Plater &) -> std::string
     {
         list().paste_layers_into_list();
         return {};
     }},
    {"list_remove", By::Itself,
     [](Plater &) -> std::string
     {
         list().remove();
         return {};
     }},
    {"delete_item", By::Itself,
     [](Plater &) -> std::string
     {
         list().delete_from_model_and_list(itObject, 0, -1);
         return {};
     }},
    {"delete_items", By::Itself,
     [](Plater &) -> std::string
     {
         list().delete_from_model_and_list(std::vector<ItemForDelete>{ItemForDelete(itObject, 0, -1)});
         return {};
     }},
    {"del_object", By::Itself,
     [](Plater &) -> std::string
     {
         list().del_object(0);
         return {};
     }},
    {"del_subobject_item", By::Itself,
     [](Plater &) -> std::string
     {
         // The first volume's row, or the object's where the list shows no row for a lone volume
         wxDataViewItem item = list().GetModel()->GetItemByVolumeId(0, 0);
         if (!item.IsOk())
             item = list().GetModel()->GetItemById(0);
         list().del_subobject_item(item);
         return {};
     }},
    {"del_info_item", By::Itself,
     [](Plater &) -> std::string
     {
         list().del_info_item(0, InfoItemType::CustomSupports);
         return {};
     }},
    {"del_instances", By::Itself,
     [](Plater &) -> std::string
     {
         list().del_instances_from_object(0);
         return {};
     }},
    {"del_layer", By::Itself,
     [](Plater &p) -> std::string
     {
         t_layer_height_range range;
         if (!first_range(p, range))
             return "no_range";
         list().del_layer_from_object(0, range);
         return {};
     }},
    {"del_layers", By::Itself,
     [](Plater &) -> std::string
     {
         list().del_layers_from_object(0);
         return {};
     }},
    {"del_from_cut", By::Itself,
     [](Plater &) -> std::string
     {
         list().del_from_cut_object(false);
         return {};
     }},
    {"del_subobject", By::Itself,
     [](Plater &) -> std::string
     {
         list().del_subobject_from_object(0, 0, itVolume);
         return {};
     }},
    {"del_layer_range", By::Itself,
     [](Plater &p) -> std::string
     {
         t_layer_height_range range;
         if (!first_range(p, range))
             return "no_range";
         list().del_layer_range(range);
         return {};
     }},
    {"list_split", By::Itself,
     [](Plater &) -> std::string
     {
         list().split();
         return {};
     }},
    {"merge", By::Itself,
     [](Plater &) -> std::string
     {
         list().merge(false);
         return {};
     }},
    {"list_layers_editing", By::Itself,
     [](Plater &) -> std::string
     {
         list().layers_editing();
         return {};
     }},
    {"add_layer_range", By::Itself,
     [](Plater &p) -> std::string
     {
         t_layer_height_range range;
         if (!first_range(p, range))
             return "no_range";
         list().add_layer_range_after_current(range);
         return {};
     }},
    {"edit_layer_height", By::Itself,
     [](Plater &p) -> std::string
     {
         t_layer_height_range range;
         if (!first_range(p, range))
             return "no_range";
         const double height = ObjectList::layer_range_height(*p.model().objects.front(), range);
         list().edit_layer_range(range, height + 0.05);
         return {};
     }},
    {"edit_layer_range", By::Itself,
     [](Plater &p) -> std::string
     {
         t_layer_height_range range;
         if (!first_range(p, range))
             return "no_range";
         list().edit_layer_range(range, t_layer_height_range(range.first, range.second + 1.));
         return {};
     }},
    {"part_type", By::Itself,
     [](Plater &) -> std::string
     {
         list().change_part_type();
         return {};
     }},
    {"instances_to_object", By::Itself,
     [](Plater &) -> std::string
     {
         list().instances_to_separated_object(0, std::set<int>{0});
         return {};
     }},
    {"instances_to_objects", By::Itself,
     [](Plater &) -> std::string
     {
         list().instances_to_separated_objects(0);
         return {};
     }},
    {"split_instances", By::Itself,
     [](Plater &) -> std::string
     {
         list().split_instances();
         return {};
     }},
    {"rename_item", By::Itself,
     [](Plater &) -> std::string
     {
         list().rename_item();
         return {};
     }},
    {"rename", By::Itself,
     [](Plater &) -> std::string
     {
         list().update_name_in_model(list().GetModel()->GetItemById(0));
         return {};
     }},
    {"repair", By::Itself,
     [](Plater &) -> std::string
     {
         list().fix_through_winsdk();
         return {};
     }},
    {"simplify", By::Itself,
     [](Plater &) -> std::string
     {
         list().simplify();
         return {};
     }},
    {"set_extruder", By::Itself,
     [](Plater &) -> std::string
     {
         list().set_extruder_for_selected_items(1);
         return {};
     }},
    {"extruder_column", By::Itself,
     [](Plater &) -> std::string
     {
         list().update_extruder_in_config(list().GetModel()->GetItemById(0));
         return {};
     }},
    {"printable", By::Itself,
     [](Plater &) -> std::string
     {
         list().toggle_printable_state();
         return {};
     }},

    // The sites of the other files
    {"save_project", By::Itself,
     [](Plater &p) -> std::string
     {
         wxGetApp().mainframe->save_project_as(p.get_project_filename(".3mf"));
         return {};
     }},
    {"svg_file_at", By::Itself,
     [](Plater &p) -> std::string
     {
         GLGizmoSVG *svg = svg_gizmo(p);
         if (svg == nullptr)
             return "no_gizmo";
         const std::string file = svg_file();
         svg->create_volume(std::string_view(file), canvas_middle(p), ModelVolumeType::MODEL_PART);
         return {};
     }},
    {"svg_file", By::Itself,
     [](Plater &p) -> std::string
     {
         GLGizmoSVG *svg = svg_gizmo(p);
         if (svg == nullptr)
             return "no_gizmo";
         const std::string file = svg_file();
         svg->create_volume(std::string_view(file), ModelVolumeType::MODEL_PART);
         return {};
     }},
    {"svg_at", By::Itself,
     [](Plater &p) -> std::string
     {
         GLGizmoSVG *svg = svg_gizmo(p);
         if (svg == nullptr)
             return "no_gizmo";
         svg->create_volume(ModelVolumeType::MODEL_PART, canvas_middle(p));
         return {};
     }},
    {"svg", By::Itself,
     [](Plater &p) -> std::string
     {
         GLGizmoSVG *svg = svg_gizmo(p);
         if (svg == nullptr)
             return "no_gizmo";
         svg->create_volume(ModelVolumeType::MODEL_PART);
         return {};
     }},
    {"text_at", By::Itself,
     [](Plater &p) -> std::string
     {
         GLGizmoEmboss *text = text_gizmo(p);
         if (text == nullptr)
             return "no_gizmo";
         text->create_volume(ModelVolumeType::MODEL_PART, canvas_middle(p));
         return {};
     }},
    {"text", By::Itself,
     [](Plater &p) -> std::string
     {
         GLGizmoEmboss *text = text_gizmo(p);
         if (text == nullptr)
             return "no_gizmo";
         text->create_volume(ModelVolumeType::MODEL_PART);
         return {};
     }},
    // The four transforms other than the move: the selection turned, scaled or mirrored first, as a gizmo or a
    // field leaves it, then the transform that writes it into the model
    {"rotate", By::Itself,
     [](Plater &p) -> std::string
     {
         run_transform(p, turn_selection, [](GLCanvas3D &canvas) { canvas.do_rotate("Rotate Object"); });
         return {};
     }},
    {"scale", By::Itself,
     [](Plater &p) -> std::string
     {
         run_transform(
             p,
             [](Selection &selection)
             {
                 selection.setup_cache();
                 selection.scale(Vec3d(1.1, 1.1, 1.1), TransformationType());
             },
             [](GLCanvas3D &canvas) { canvas.do_scale("Scale Object"); });
         return {};
     }},
    {"mirror", By::Itself,
     [](Plater &p) -> std::string
     {
         run_transform(
             p,
             [](Selection &selection)
             {
                 TransformationType transformation_type;
                 transformation_type.set_relative();
                 selection.setup_cache();
                 selection.mirror(Luminary::X, transformation_type);
             },
             [](GLCanvas3D &canvas) { canvas.do_mirror("Mirror Object"); });
         return {};
     }},
    // Turned first, as rotate is: a reset of a skew that is not there changes nothing in the scene
    {"reset_skew", By::Itself,
     [](Plater &p) -> std::string
     {
         run_transform(
             p,
             [](Selection &selection)
             {
                 turn_selection(selection);
                 selection.setup_cache();
                 selection.reset_skew();
             },
             [](GLCanvas3D &canvas) { canvas.do_reset_skew("Reset skew"); });
         return {};
     }},
    // A move with more than X and Y, as move:0,0,1 runs it
    {"move_z", By::Move,
     [](Plater &p) -> std::string
     {
         move_selection(p, Vec3d(0., 0., 1.));
         return {};
     }},
    // A move of the first volume alone
    {"move_volume", By::Itself,
     [](Plater &p) -> std::string
     {
         Selection &selection = p.canvas3D()->get_selection();
         // Cleared first: a lone volume that is the whole selected instance would match and leave the mode as it is
         selection.remove_all();
         selection.add_volume(0, 0, 0, true);
         if (selection.is_empty())
             return "no_volume";
         move_selection(p, Vec3d(1., 0., 0.));
         return {};
     }},
    {"gizmo", By::Function,
     [](Plater &p) -> std::string
     {
         p.canvas3D()->get_gizmos_manager().open_gizmo(GLGizmosManager::Scale);
         return {};
     }},

    // The sidebar's four fields, through ObjectManipulation::on_change
    {"field_z", By::Field, [](Plater &p) -> std::string { return change_field(p, "position"); }, "position"},
    {"field_rotation", By::Field, [](Plater &p) -> std::string { return change_field(p, "rotation"); }, "rotation"},
    {"field_scale", By::Field, [](Plater &p) -> std::string { return change_field(p, "scale"); }, "scale"},
    {"field_size", By::Field, [](Plater &p) -> std::string { return change_field(p, "size"); }, "size"},
};

// The tokens of the lock the hook does not drive, each with its reason, and the refusal of the first bed
const std::pair<const char *, const char *> UNDRIVEN_TOKENS[] = {
    {"load_objects", "every caller passes a site"},
    {"replace_volume", "behind replace and reload"},
    {"list_drag", "an event's handler"},
    {"slider_ticks", "a callback of a panel"},
    {"move_other_bed", "a refusal of the first bed, driven by move:"},
};

const LockSite *find_site(const std::string &token)
{
    for (const LockSite &site : LOCK_SITES)
        if (token == site.token)
            return &site;
    return nullptr;
}

const char *undriven_reason(const std::string &token)
{
    for (const auto &[name, reason] : UNDRIVEN_TOKENS)
        if (token == name)
            return reason;
    return nullptr;
}

// lock:<token>: only while a test is open, with the first object selected, one site driven as its row says. A field's
// site that did nothing in this turn (no refusal and the model's value unchanged) found the panel's cache empty: the
// selection, the panel's fill and the change run again in a later turn, and the line is written then
void run_lock(Plater &plater, const std::string &action, const std::string &token)
{
    std::string fields = json_text("token", token);
    if (!plater.is_calibration_open())
    {
        trace(action, fields + json_text("error", "no_test"));
        return;
    }
    const LockSite *site = find_site(token);
    if (site == nullptr)
    {
        const char *reason = undriven_reason(token);
        trace(action, fields + (reason != nullptr ? json_text("error", "not_driven") + json_text("reason", reason)
                                                  : json_text("error", "unknown_token")));
        return;
    }
    fields += json_text("by", by_name(site->by));
    if (!select_first_object(plater))
    {
        trace(action, fields + json_text("error", "no_object"));
        return;
    }
    if (site->row == nullptr)
    {
        s_site_fields.clear();
        const std::string error = site->drive(plater);
        fields += s_site_fields;
        trace(action, error.empty() ? fields : fields + json_text("error", error));
        return;
    }

    const uint64_t refusals = counter_value("CAL_LOCK_REFUSED");
    const double before = field_model_value(plater, site->row);
    const std::string error = site->drive(plater);
    if (!error.empty() || counter_value("CAL_LOCK_REFUSED") != refusals ||
        field_model_value(plater, site->row) != before)
    {
        trace(action, fields + json_text("turn", "same") + (error.empty() ? std::string() : json_text("error", error)));
        return;
    }
    wxGetApp().CallAfter(
        [action, fields, site]()
        {
            Plater *later = wxGetApp().plater();
            if (later == nullptr || s_ended)
                return;
            const std::string later_error = select_first_object(*later) ? site->drive(*later) : "no_object";
            trace(action, fields + json_text("turn", "later") +
                              (later_error.empty() ? std::string() : json_text("error", later_error)));
        });
}

// lock_tokens: every token the hook drives
std::string lock_tokens_field()
{
    std::vector<std::string> tokens;
    for (const LockSite &site : LOCK_SITES)
        tokens.emplace_back(site.token);
    return json_list("tokens", tokens);
}

// ---- the actions --------------------------------------------------------------------------------

// The rest after prefix, when the action starts with it
bool after_prefix(const std::string &action, const char *prefix, std::string &rest)
{
    const size_t length = std::char_traits<char>::length(prefix);
    if (action.compare(0, length, prefix) != 0)
        return false;
    rest = action.substr(length);
    return true;
}

const char *open_name(Plater::CalibrationOpen opened)
{
    switch (opened)
    {
    case Plater::CalibrationOpen::Opened:
        return "opened";
    case Plater::CalibrationOpen::Refused:
        return "refused";
    case Plater::CalibrationOpen::Cancelled:
        return "cancelled";
    }
    return "";
}

void run_open(Plater &plater, const std::string &action, const std::string &path)
{
    Luminary::CalibrationCause cause;
    const Plater::CalibrationOpen opened = plater.open_calibration(path_of(path), &cause);
    trace(action, json_text("path", path) + json_text("opened", open_name(opened)) + json_text("code", cause.code) +
                      json_list("args", cause.args));
}

// File > Open once its dialog has returned the name: the open project's prompts, then the load
void run_app_open(Plater &plater, const std::string &action, const std::string &path)
{
    const bool allowed = wxGetApp().can_load_project();
    if (allowed)
        plater.load_project(from_u8(path));
    trace(action, json_text("path", path) + json_text("allowed", yes_no(allowed)));
}

// app_drop:<path>[|<path>...]: the files of one drop on the window. A path left empty writes its error and drops nothing
void run_app_drop(Plater &plater, const std::string &action, const std::string &rest)
{
    std::vector<std::string> paths;
    for (size_t start = 0;;)
    {
        const size_t bar = rest.find('|', start);
        paths.push_back(rest.substr(start, bar == std::string::npos ? std::string::npos : bar - start));
        if (bar == std::string::npos)
            break;
        start = bar + 1;
    }
    const std::string fields = json_text("path", rest) + json_list("paths", paths);
    if (std::any_of(paths.begin(), paths.end(), [](const std::string &path) { return trimmed(path).empty(); }))
    {
        trace(action, fields + json_text("error", "malformed_drop"));
        return;
    }
    s_drop_paths = paths;
    wxArrayString files;
    for (const std::string &path : paths)
        files.Add(from_u8(path));
    const bool loaded = plater.load_files(files);
    wxGetApp().mainframe->update_title();
    trace(action, fields + json_text("loaded", yes_no(loaded)));
}

// Import once its dialog has returned the file: the snapshot, then the load of the model alone
void run_app_import(Plater &plater, const std::string &action, const std::string &path)
{
    const boost::filesystem::path file = path_of(path);
    Plater::CrashActionNote crash_note(Luminary::crash::Action::AddPart);
    bool loaded = false;
    {
        Plater::TakeSnapshot snapshot(&plater, _L("Import Object") + ": " +
                                                   wxString::FromUTF8(file.filename().string().c_str()));
        loaded = !plater.load_files(std::vector<boost::filesystem::path>{file}, true, false, false).empty();
    }
    if (loaded)
        wxGetApp().mainframe->update_title();
    trace(action, json_text("path", path) + json_text("loaded", yes_no(loaded)));
}

// option:<target>:<key>=<value>, as PREFLIGHT_SET_OPTION sets it; the line holds the key as the tab's edited preset
// then serializes it
void run_option(const std::string &action, const std::string &rest)
{
    const size_t colon = rest.find(':');
    std::string key, value;
    if (colon == std::string::npos || !split_assignment(rest.substr(colon + 1), key, value))
    {
        trace(action, json_text("error", "malformed_option"));
        return;
    }
    const std::string target = rest.substr(0, colon);
    std::string fields = json_text("target", target) + json_text("set", rest.substr(colon + 1));
    GuiTestHooks::set_options(target, rest.substr(colon + 1));
    Preset::Type type = Preset::TYPE_INVALID;
    Tab *tab = preset_type_of(target, type) ? wxGetApp().get_tab(type) : nullptr;
    const std::string name = trimmed(key.substr(0, key.find('#')));
    if (tab == nullptr || tab->get_config() == nullptr)
        fields += json_text("error", "unknown_target");
    else if (!tab->get_config()->has(name))
        fields += json_text("error", "not_in_preset");
    else
        fields += json_text("edited", tab->get_config()->opt_serialize(name));
    // The plater is given the tab's configuration, as the end of a tab's own update gives it
    if (tab != nullptr && tab->get_config() != nullptr)
        wxGetApp().mainframe->on_config_changed(tab->get_config());
    trace(action, fields);
}

// page:<tab>[:<title>]: the Settings tab shown, then its page of that title as the settings search brings it up
void run_page(const std::string &action, const std::string &rest)
{
    const size_t colon = rest.find(':');
    const std::string name = rest.substr(0, colon);
    const std::string title = colon == std::string::npos ? std::string() : rest.substr(colon + 1);
    std::string fields = json_text("tab", name) + json_text("title", title);
    Preset::Type type = Preset::TYPE_INVALID;
    Tab *tab = preset_type_of(name, type) && name.find('@') == std::string::npos ? wxGetApp().get_tab(type) : nullptr;
    if (tab == nullptr)
    {
        trace(action, fields + json_text("error", "unknown_tab"));
        return;
    }
    wxGetApp().mainframe->select_tab(tab);
    if (!title.empty())
        tab->activate_option(std::string(), from_u8(title), {});
    trace(action, fields);
}

// Whether the main frame's tab bar has the tab selected, its bar type mapped as MainFrame::select_tab maps it: yes or
// no, null where the frame has no tab bar or the tab no bar type
std::string tab_shown_field(const char *name, const Tab &tab)
{
    const MainFrame *frame = wxGetApp().mainframe;
    const ModernTabBar *bar = frame != nullptr ? frame->m_modern_tabbar : nullptr;
    ModernTabBar::TabType type = ModernTabBar::TAB_COUNT;
    switch (tab.type())
    {
    case Preset::TYPE_PRINT:
        type = ModernTabBar::TAB_PRINT_SETTINGS;
        break;
    case Preset::TYPE_FILAMENT:
        type = ModernTabBar::TAB_FILAMENTS;
        break;
    case Preset::TYPE_PRINTER:
        type = ModernTabBar::TAB_PRINTERS;
        break;
    default:
        break;
    }
    if (bar == nullptr || type == ModernTabBar::TAB_COUNT)
        return std::string(", \"") + name + "\": null";
    return json_text(name, yes_no(bar->IsSelected(type)));
}

// jump:<key>:<tab>: GUI_App::jump_to_option given "<key>;<tab>", the text a dialog's hyperlink hands it, <tab> being a
// Settings tab's name (print, filament or printer). An argument with no separator, or a tab of no such name, writes its
// error and calls nothing. A call's line holds whether the tab was shown before it and after it, and whether the key
// has a field on the tab's active page after it
void run_jump(const std::string &action, const std::string &rest)
{
    const size_t separator = rest.find(':');
    const std::string key = rest.substr(0, separator);
    const std::string name = separator == std::string::npos ? std::string() : rest.substr(separator + 1);
    const std::string fields = json_text("key", key) + json_text("tab", name);
    if (separator == std::string::npos)
    {
        trace(action, fields + json_text("error", "malformed_jump"));
        return;
    }
    const std::vector<Tab *> &tabs = wxGetApp().tabs_list;
    const auto found = std::find_if(tabs.begin(), tabs.end(), [&name](const Tab *tab) { return tab->name() == name; });
    if (found == tabs.end())
    {
        trace(action, fields + json_text("error", "unknown_tab"));
        return;
    }
    const Tab &tab = **found;
    const std::string shown_before = tab_shown_field("shown_before", tab);
    wxGetApp().jump_to_option(key + ";" + name);
    trace(action, fields + shown_before + tab_shown_field("shown", tab) +
                      json_text("on_page", yes_no(tab.get_field(key) != nullptr)));
}

// error:<link or close>:<n>, n counted from 1 in the probe's calibration_errors: link does what a click on that error
// notification's link does, close asks what a click on its close button asks. A notification the list does not have
// writes no_notification, and nothing is clicked
void run_error(Plater &plater, const std::string &action, const std::string &rest)
{
    const size_t separator = rest.find(':');
    const std::string verb = rest.substr(0, separator);
    int number = 0;
    if (separator == std::string::npos || (verb != "link" && verb != "close") ||
        !parse_digits(rest.substr(separator + 1), number) || number < 1)
    {
        trace(action, json_text("error", "malformed_error"));
        return;
    }
    const std::string fields = json_text("verb", verb) + json_int("n", number);
    NotificationManager *manager = plater.get_notification_manager();
    const size_t index = size_t(number - 1);
    const bool found = manager != nullptr && (verb == "link" ? manager->click_calibration_error_link(index)
                                                             : manager->close_calibration_error_as_user(index));
    trace(action, fields + (found ? std::string() : json_text("error", "no_notification")));
}

// The value of set:, unset:, pending: and extruder: committed, or the edit kept
void run_commit(Plater &plater, const std::string &action, const std::string &verb, const std::string &rest)
{
    if (verb == "unset")
    {
        const bool result = plater.commit_calibration(Luminary::calibration_without(committed_values(plater), rest));
        trace(action, json_text("id", rest) + json_text("result", yes_no(result)));
        return;
    }
    if (verb == "extruder")
    {
        int number = 0;
        if (!parse_digits(rest, number) || number < 1)
        {
            trace(action, json_text("error", "malformed_extruder"));
            return;
        }
        Luminary::CalibrationCommitted committed = committed_values(plater);
        committed.extruder = number - 1;
        const bool result = plater.commit_calibration(committed);
        trace(action, json_int("n", number) + json_text("result", yes_no(result)));
        return;
    }
    std::string id, text;
    if (!split_assignment(rest, id, text))
    {
        trace(action, json_text("error", "malformed_assignment"));
        return;
    }
    std::string fields = json_text("id", id) + json_text("text", text);
    if (verb == "pending")
        plater.set_calibration_pending_edit(id, text);
    else
        fields += json_text("result", yes_no(plater.commit_calibration(
                                          Luminary::calibration_with_typed(committed_values(plater), id, text))));
    trace(action, fields);
}

void run_move(Plater &plater, const std::string &action, const std::string &rest)
{
    std::vector<std::string> parts;
    std::istringstream pieces(rest);
    for (std::string piece; std::getline(pieces, piece, ',');)
        parts.push_back(piece);
    double values[3] = {0., 0., 0.};
    bool parsed = parts.size() == 3;
    for (size_t i = 0; parsed && i < 3; ++i)
        parsed = parse_number(parts[i], values[i]);
    if (!parsed)
    {
        trace(action, json_text("error", "malformed_move"));
        return;
    }
    const Vec3d displacement(values[0], values[1], values[2]);
    const std::string fields = json_text("dx", number_text(displacement.x())) +
                               json_text("dy", number_text(displacement.y())) +
                               json_text("dz", number_text(displacement.z()));
    if (!select_object(plater, s_move_object))
    {
        trace(action, fields + json_text("error", "no_object"));
        return;
    }
    move_selection(plater, displacement);
    trace(action, fields);
}

// select:<k>: the object at place k of the plate's list, counted from 0 as the probe's places count it, selected now,
// and the one every later move: selects. lock: still selects the first object, which its sites change. A place the
// plate does not hold writes no_object and leaves the object move: selects as it was
void run_select(Plater &plater, const std::string &action, const std::string &rest)
{
    int index = 0;
    if (!parse_digits(rest, index))
    {
        trace(action, json_text("error", "malformed_select"));
        return;
    }
    const std::string fields = json_int("k", index);
    if (!select_object(plater, size_t(index)))
    {
        trace(action, fields + json_text("error", "no_object"));
        return;
    }
    s_move_object = size_t(index);
    trace(action, fields);
}

void run_undo_to(Plater &plater, const std::string &action, const std::string &rest)
{
    int number = 0;
    if (!parse_digits(rest, number))
    {
        trace(action, json_text("error", "malformed_number"));
        return;
    }
    // undo_to indexes the snapshots with no test of its own
    const char *name = nullptr;
    if (!plater.undo_redo_string_getter(true, number, &name) || name == nullptr)
    {
        trace(action, json_int("n", number) + json_text("error", "no_step"));
        return;
    }
    const std::string step = name;
    plater.undo_to(number);
    trace(action, json_int("n", number) + json_text("step", step));
}

// breach:<what>: only while a test is open
void run_breach(Plater &plater, const std::string &action, const std::string &what)
{
    static const std::set<std::string> kinds = {"rotate", "config", "range", "gcode_item", "foreign", "recipe"};
    const std::string fields = json_text("what", what);
    if (!plater.is_calibration_open())
    {
        trace(action, fields + json_text("error", "no_test"));
        return;
    }
    if (kinds.count(what) == 0)
    {
        trace(action, fields + json_text("error", "unknown_breach"));
        return;
    }
    const bool breached = plater.calibration_test_breach(what);
    trace(action, fields + json_text("breached", yes_no(breached)) +
                      (breached ? std::string() : json_text("error", "not_breached")));
}

// fields:<folder>: the settings registry of the sidebar's three panels, of the three Settings tabs, of the Objects
// tab's override panel and of its layers panel
void run_fields(Plater &plater, const std::string &action, const std::string &folder)
{
    boost::system::error_code ec;
    boost::filesystem::create_directories(path_of(folder), ec);
    wxGetApp().sidebar().dump_settings_registry(folder);
    for (Tab *tab : wxGetApp().tabs_list)
    {
        const char *name = tab->type() == Preset::TYPE_PRINT      ? "print"
                           : tab->type() == Preset::TYPE_FILAMENT ? "filament"
                           : tab->type() == Preset::TYPE_PRINTER  ? "printer"
                                                                  : nullptr;
        if (name != nullptr)
            tab->dump_registry(folder + "/tab_" + name + ".txt");
    }
    // The override panel as a press on the first object's Overrides cell opens it (a selection alone opens none),
    // then closed again so the manipulation panel returns for the steps behind it. With no object the panel stays
    // closed and its file holds the header alone.
    ObjectList *object_list = wxGetApp().obj_list();
    ObjectSettings *settings = wxGetApp().obj_settings();
    std::string error = ec ? "no_folder" : "";
    if (settings == nullptr || object_list == nullptr)
        error = "no_panel";
    else
    {
        if (!plater.model().objects.empty() && !object_list->GetModel()->IsEmpty())
            object_list->open_overrides(object_list->GetModel()->GetItemById(0));
        settings->dump_registry(folder + "/objects_tab.txt");
        if (settings->is_open())
            object_list->close_overrides();
    }
    // The layers panel as a click on the first object's Layers item in the list shows it, then the list's selection
    // as it was before. With no such item the panel is dumped as it stands.
    ObjectLayers *layers = wxGetApp().obj_layers();
    if (layers == nullptr || object_list == nullptr)
        error = "no_panel";
    else
    {
        wxDataViewItem layers_item;
        if (!plater.model().objects.empty() && !object_list->GetModel()->IsEmpty())
            layers_item = object_list->GetModel()->GetLayerRootItem(object_list->GetModel()->GetItemById(0));
        wxDataViewItemArray selected;
        object_list->GetSelections(selected);
        if (layers_item.IsOk())
            object_list->select_item(layers_item);
        layers->dump_registry(folder + "/layers_panel.txt");
        if (layers_item.IsOk())
            object_list->select_items(selected);
    }
    trace(action, json_text("folder", folder) + (error.empty() ? std::string() : json_text("error", error)));
}

// ---- the calibration menu and the window --------------------------------------------------------

// How long after a window step asks for its frame the probe is written. The frame is drawn on the paint that the
// canvas's idle handler asks for, which can come after an event posted at once; every step a script puts behind a
// window step stands at least 300 ms after it, so the lines keep the steps' order.
constexpr long long WINDOW_PROBE_MS = 200;

// A frame of the canvas that is shown asked for, as a change of what it draws asks for one
void ask_frame(Plater &plater)
{
    if (GLCanvas3D *canvas = plater.get_current_canvas3D(); canvas != nullptr)
    {
        canvas->set_as_dirty();
        canvas->request_extra_frame();
    }
}

// menu: the Calibration menu as the frame built it, its probe written whole. A probe that is a list alone is the
// entries
void run_menu(const std::string &action)
{
    const MainFrame *frame = wxGetApp().mainframe;
    if (frame == nullptr)
    {
        trace(action, json_text("error", "no_frame"));
        return;
    }
    const std::string probe = trimmed(frame->calibration_menu_probe());
    trace(action, !probe.empty() && probe.front() == '[' ? ", \"entries\": " + probe : as_fields(probe));
}

// Whether a modal dialog stands, so that no click reaches the menu bar: the frame disabled, or a dialog among the
// top-level windows shown modally
bool modal_shown(const MainFrame &frame)
{
    if (!frame.IsEnabled())
        return true;
    for (wxWindowList::compatibility_iterator node = wxTopLevelWindows.GetFirst(); node; node = node->GetNext())
        if (const wxDialog *dialog = dynamic_cast<const wxDialog *>(node->GetData());
            dialog != nullptr && dialog->IsModal())
            return true;
    return false;
}

// menu_pick:<file name>: that entry's handler, as a click runs it. While a modal dialog stands, and for a name the menu
// does not hold, it writes its error, and in the first case calls nothing
void run_menu_pick(Plater &plater, const std::string &action, const std::string &file_name)
{
    const std::string fields = json_text("file", file_name);
    MainFrame *frame = wxGetApp().mainframe;
    if (frame == nullptr)
    {
        trace(action, fields + json_text("error", "no_frame"));
        return;
    }
    if (modal_shown(*frame))
    {
        trace(action, fields + json_text("error", "modal"));
        return;
    }
    if (trimmed(file_name).empty() || !frame->calibration_menu_run(file_name))
    {
        trace(action, fields + json_text("error", "no_entry"));
        return;
    }
    ask_frame(plater);
    trace(action, fields);
}

// window: a frame asked for, then the window's probe written whole once that frame has been drawn
void run_window(Plater &plater, const std::string &action)
{
    ask_frame(plater);
    after_ms(WINDOW_PROBE_MS,
             [action]()
             {
                 const Plater *later = wxGetApp().plater();
                 if (s_ended)
                     return;
                 trace(action, later != nullptr ? as_fields(later->calibration_window_probe())
                                                : json_text("error", "no_plater"));
             });
}

// A run's number: one to ten digits, above 0
bool parse_run(const std::string &text, uint64_t &run)
{
    if (text.empty() || text.size() > 10 || text.find_first_not_of("0123456789") != std::string::npos)
        return false;
    run = std::stoull(text);
    return run > 0;
}

// A heading's section by the name the window's probe writes for it
bool section_of(const std::string &name, Luminary::CalibrationSection &section)
{
    static const std::pair<const char *, Luminary::CalibrationSection> sections[] = {
        {"BeforeYouSlice", Luminary::CalibrationSection::BeforeYouSlice},
        {"SetByThisTest", Luminary::CalibrationSection::SetByThisTest},
        {"ReadThePrint", Luminary::CalibrationSection::ReadThePrint},
        {"Runs", Luminary::CalibrationSection::Runs},
    };
    for (const auto &[text, value] : sections)
        if (name == text)
        {
            section = value;
            return true;
        }
    return false;
}

Luminary::CalibrationWindowEvent window_event(Luminary::CalibrationWindowEventKind kind,
                                              const std::string &id = std::string())
{
    Luminary::CalibrationWindowEvent event;
    event.kind = kind;
    event.id = id;
    return event;
}

// One event of a win: action, and how many times in a row it is sent
struct WinEvent
{
    Luminary::CalibrationWindowEvent event;
    size_t times = 1;
};

// One win: action as read: the events it sends in order, or the move or the focus it asks for, and what the list of
// rows must hold for it
struct WinStep
{
    std::vector<WinEvent> events;
    std::optional<std::pair<float, float>> move;
    bool focus = false;
    // The row it names, the link of that row, the run, the heading or the More row; none: it names nothing
    std::string row;
    int link = -1;
    uint64_t run = 0;
    std::optional<Luminary::CalibrationSection> heading;
    bool more = false;
    // The action's own fields for its line
    std::string fields;
};

// Reads a win: action; why it cannot be read, empty when it can. A row's id may hold a colon, so the action's own
// fields are counted from its end, and before = the id is everything behind the action's name
std::string read_win(const std::string &rest, WinStep &step)
{
    using Kind = Luminary::CalibrationWindowEventKind;
    const size_t colon = rest.find(':');
    const std::string verb = rest.substr(0, colon);
    const bool bare = colon == std::string::npos;
    const std::string arg = bare ? std::string() : rest.substr(colon + 1);

    if (verb == "collapse" || verb == "more")
    {
        if (!bare)
            return "malformed_win";
        step.events.push_back({window_event(verb == "collapse" ? Kind::CollapseClicked : Kind::MoreClicked)});
        step.more = verb == "more";
        return {};
    }
    if (verb == "type" || verb == "pick")
    {
        std::string id, text;
        if (!split_assignment(arg, id, text))
            return "malformed_win";
        Luminary::CalibrationWindowEvent event = window_event(verb == "type" ? Kind::Typed : Kind::ChoicePicked, id);
        event.text = text;
        step.events.push_back({event});
        step.row = id;
        step.fields = json_text("id", id) + json_text("text", text);
        return {};
    }
    if (verb == "enter" || verb == "escape" || verb == "leave" || verb == "reset" || verb == "focus")
    {
        if (arg.empty())
            return "malformed_win";
        step.row = arg;
        step.fields = json_text("id", arg);
        if (verb == "focus")
            step.focus = true;
        else
            step.events.push_back({window_event(verb == "enter"    ? Kind::Entered
                                                : verb == "escape" ? Kind::Escaped
                                                : verb == "leave"  ? Kind::Left
                                                                   : Kind::ResetClicked,
                                                arg)});
        return {};
    }
    if (verb == "step")
    {
        // <id>:<+ or ->:<n>: pressed, held for n less 1 repeats, released
        const size_t count_at = arg.rfind(':');
        const size_t sign_at = count_at == std::string::npos || count_at == 0 ? std::string::npos
                                                                              : arg.rfind(':', count_at - 1);
        int count = 0;
        if (sign_at == std::string::npos || sign_at == 0 || !parse_digits(arg.substr(count_at + 1), count) || count < 1)
            return "malformed_win";
        const std::string id = arg.substr(0, sign_at);
        const std::string sign = arg.substr(sign_at + 1, count_at - sign_at - 1);
        if (sign != "+" && sign != "-")
            return "malformed_win";
        Luminary::CalibrationWindowEvent pressed = window_event(Kind::StepPressed, id);
        pressed.number = sign == "+" ? 1 : -1;
        Luminary::CalibrationWindowEvent repeated = pressed;
        repeated.kind = Kind::StepRepeated;
        step.events = {{pressed}, {repeated, size_t(count - 1)}, {window_event(Kind::StepReleased, id)}};
        step.row = id;
        step.fields = json_text("id", id) + json_text("direction", sign) + json_int("n", count);
        return {};
    }
    if (verb == "link")
    {
        // <row id>:<n>, n the index of the row's link
        const size_t index_at = arg.rfind(':');
        int index = 0;
        if (index_at == std::string::npos || index_at == 0 || !parse_digits(arg.substr(index_at + 1), index))
            return "malformed_win";
        const std::string id = arg.substr(0, index_at);
        Luminary::CalibrationWindowEvent event = window_event(Kind::LinkClicked, id);
        event.number = index;
        step.events.push_back({event});
        step.row = id;
        step.link = index;
        step.fields = json_text("id", id) + json_int("n", index);
        return {};
    }
    if (verb == "fold")
    {
        Luminary::CalibrationSection section = Luminary::CalibrationSection::None;
        step.fields = json_text("section", arg);
        if (!section_of(arg, section))
            return "unknown_section";
        Luminary::CalibrationWindowEvent event = window_event(Kind::HeadingClicked);
        event.section = section;
        step.events.push_back({event});
        step.heading = section;
        return {};
    }
    if (verb == "restore" || verb == "delete")
    {
        // restore:<run>, delete:<run>, delete:<run>:<yes or no>
        const size_t answer_at = verb == "delete" ? arg.find(':') : std::string::npos;
        const std::string answer = answer_at == std::string::npos ? std::string() : arg.substr(answer_at + 1);
        uint64_t run = 0;
        if (!parse_run(arg.substr(0, answer_at), run) ||
            (answer_at != std::string::npos && answer != "yes" && answer != "no"))
            return "malformed_win";
        Luminary::CalibrationWindowEvent event = window_event(verb == "restore"                ? Kind::RestoreClicked
                                                              : answer_at == std::string::npos ? Kind::DeleteClicked
                                                                                               : Kind::DeleteAnswered);
        event.run = run;
        event.yes = answer == "yes";
        step.events.push_back({event});
        step.run = run;
        step.fields = json_int("run", static_cast<long long>(run)) +
                      (answer.empty() ? std::string() : json_text("answer", answer));
        return {};
    }
    if (verb == "move")
    {
        // <x>,<y> in canvas pixels
        const size_t comma = arg.find(',');
        double x = 0., y = 0.;
        if (comma == std::string::npos || !parse_number(arg.substr(0, comma), x) ||
            !parse_number(arg.substr(comma + 1), y) || !std::isfinite(x) || !std::isfinite(y))
            return "malformed_win";
        step.move = std::make_pair(float(x), float(y));
        step.fields = json_text("x", number_text(x)) + json_text("y", number_text(y));
        return {};
    }
    return "unknown_action";
}

// no_row where the list of rows lacks the row, the run, the heading or the More row the step names, no_link where
// that row lacks the link; empty where the list holds it or the step names nothing. The list is built only for a step
// that names something
std::string missing_in_rows(const Plater &plater, const WinStep &step)
{
    if (step.row.empty() && step.run == 0 && !step.heading && !step.more)
        return {};
    const std::vector<Luminary::CalibrationRow> rows = plater.calibration_rows();
    const auto holds = [&rows](const std::function<bool(const Luminary::CalibrationRow &)> &test)
    {
        return std::any_of(rows.begin(), rows.end(), test);
    };
    if (!step.row.empty())
    {
        const auto row = std::find_if(rows.begin(), rows.end(),
                                      [&step](const Luminary::CalibrationRow &r) { return r.id == step.row; });
        if (row == rows.end())
            return "no_row";
        if (step.link >= 0 && size_t(step.link) >= row->links.size())
            return "no_link";
    }
    if (step.run != 0 && !holds([&step](const Luminary::CalibrationRow &r)
                                { return r.kind == Luminary::CalibrationRowKind::Run && r.run == step.run; }))
        return "no_row";
    if (step.heading &&
        !holds([&step](const Luminary::CalibrationRow &r)
               { return r.kind == Luminary::CalibrationRowKind::Heading && r.section == *step.heading; }))
        return "no_row";
    if (step.more &&
        !holds([](const Luminary::CalibrationRow &r) { return r.kind == Luminary::CalibrationRowKind::More; }))
        return "no_row";
    return {};
}

// win:<verb>[:...]: one event of the window sent as its renderer sends it, through the plater, which hands it to the
// window's own handler; win:move and win:focus call the plater's two functions of the window instead. Only while a test
// is open, and only for a row or a run the list holds. A frame is asked for behind it, which the move and the focus
// take effect in
void run_win(Plater &plater, const std::string &action, const std::string &rest)
{
    WinStep step;
    const std::string problem = read_win(rest, step);
    if (!problem.empty())
    {
        trace(action, step.fields + json_text("error", problem));
        return;
    }
    if (!plater.is_calibration_open())
    {
        trace(action, step.fields + json_text("error", "no_test"));
        return;
    }
    if (const std::string missing = missing_in_rows(plater, step); !missing.empty())
    {
        trace(action, step.fields + json_text("error", missing));
        return;
    }
    if (step.move)
        plater.calibration_window_test_move(step.move->first, step.move->second);
    else if (step.focus)
        plater.calibration_window_test_focus(step.row);
    else
        for (const WinEvent &sent : step.events)
            for (size_t k = 0; k < sent.times; ++k)
                plater.calibration_window_test_event(sent.event);
    ask_frame(plater);
    trace(action, step.fields);
}

// frame:left:<x>: the main frame, restored first where it is maximized or minimized, moved so that its left edge stands
// at screen pixel x and its top where it was. x is a screen pixel as the drawn menu trace gives one, and may be
// negative. The line holds x and the frame's rectangle as it then stands, [left, top, width, height]
void run_frame_left(const std::string &action, const std::string &value)
{
    const bool negative = !value.empty() && value.front() == '-';
    int x = 0;
    if (!parse_digits(negative ? value.substr(1) : value, x))
    {
        trace(action, json_text("error", "malformed_frame"));
        return;
    }
    x = negative ? -x : x;
    MainFrame *frame = wxGetApp().mainframe;
    if (frame == nullptr)
    {
        trace(action, json_text("error", "no_frame"));
        return;
    }
    if (frame->IsIconized())
        frame->Iconize(false);
    if (frame->IsMaximized())
        frame->Maximize(false);
    frame->Move(wxPoint(x, frame->GetScreenRect().GetTop()));
    const wxRect taken = frame->GetScreenRect();
    trace(action, json_int("x", x) + ", \"frame\": [" + std::to_string(taken.x) + ", " + std::to_string(taken.y) +
                      ", " + std::to_string(taken.width) + ", " + std::to_string(taken.height) + "]");
}

// frame:size:<w>x<h>: the main frame given that size, restored first where it is maximized or minimized, as the user
// restores it before dragging its border. The line holds the size it took. On Windows the size is given at 100 percent
// and taken at the display's scale, and the line holds the frame's DPI and the application's em as well
void run_frame(const std::string &action, const std::string &rest)
{
    std::string left;
    if (after_prefix(rest, "left:", left))
    {
        run_frame_left(action, left);
        return;
    }
    std::string size;
    const size_t x = after_prefix(rest, "size:", size) ? size.find('x') : std::string::npos;
    int width = 0, height = 0;
    if (x == std::string::npos || !parse_digits(size.substr(0, x), width) ||
        !parse_digits(size.substr(x + 1), height) || width < 1 || height < 1)
    {
        trace(action, json_text("error", "malformed_frame"));
        return;
    }
    MainFrame *frame = wxGetApp().mainframe;
    if (frame == nullptr)
    {
        trace(action, json_text("error", "no_frame"));
        return;
    }
    if (frame->IsIconized())
        frame->Iconize(false);
    if (frame->IsMaximized())
        frame->Maximize(false);
#ifdef _WIN32
    // The size is given at 100 percent and taken at the display's scale; the line holds the frame's DPI and the em
    frame->SetSize(frame->FromDIP(wxSize(width, height)));
    const std::string scale_fields = json_int("dpi", get_dpi_for_window(frame)) + json_int("em", wxGetApp().em_unit());
#else
    frame->SetSize(wxSize(width, height));
    const std::string scale_fields;
#endif
    const wxSize taken = frame->GetSize();
    trace(action, json_int("w", width) + json_int("h", height) +
                      json_text("size", std::to_string(taken.GetWidth()) + "x" + std::to_string(taken.GetHeight())) +
                      scale_fields);
}

// sidebar:collapse and sidebar:expand in Prepare, preview:legend and preview:sidebar in the Preview: the call the
// sidebar's toggle button makes, where the sidebar is not already as asked. In the Preview the legend takes the
// sidebar's corner when it folds
void run_sidebar(Plater &plater, const std::string &action, bool preview, bool collapse)
{
    if (preview ? !plater.is_preview_shown() : !plater.is_view3D_shown())
    {
        trace(action, json_text("error", preview ? "not_preview" : "not_prepare"));
        return;
    }
    const bool changed = plater.is_sidebar_collapsed() != collapse;
    if (changed)
        plater.collapse_sidebar(collapse);
    trace(action,
          json_text("changed", yes_no(changed)) + json_text("collapsed", yes_no(plater.is_sidebar_collapsed())));
}

// theme:<name>: the selection Preferences writes, and the palette loaded from it as a recreated window loads it. The
// frame is not recreated, which would end the open test: it is recoloured by the event a change of the system's
// colours sends it, as every system's colour change recolours it
void run_theme(const std::string &action, const std::string &name)
{
    std::string fields = json_text("name", name);
    bool known = name == auto_theme_key() || name == default_dark_key() || name == default_light_key();
    for (const ThemeInfo &theme : available_themes())
        known = known || theme.name == name;
    MainFrame *frame = wxGetApp().mainframe;
    if (!known || frame == nullptr)
    {
        trace(action, fields + json_text("error", known ? "no_frame" : "unknown_theme"));
        return;
    }
    wxGetApp().app_config->set("theme", name);
    load_active_theme();
    if (ImGuiWrapper *imgui = wxGetApp().imgui(); imgui != nullptr)
        imgui->invalidate_font();
    wxSysColourChangedEvent event;
    event.SetEventObject(frame);
    frame->GetEventHandler()->ProcessEvent(event);
    if (Plater *plater = wxGetApp().plater(); plater != nullptr)
        ask_frame(*plater);
    trace(action, fields + json_text("selection", current_theme_selection()) +
                      json_text("dark", yes_no(active_theme_is_dark())));
}

// preset:<type>:<name>: the preset selected as a pick in its Settings tab's list selects it. The line holds the
// selection's answer (no where a question was cancelled) and, as preset_selected, the preset the tab then has selected.
// It is not called selected because the probe's fields that follow it have a selected of their own.
void run_preset(const std::string &action, const std::string &rest)
{
    const size_t colon = rest.find(':');
    const std::string kind = rest.substr(0, colon);
    const std::string name = colon == std::string::npos ? std::string() : rest.substr(colon + 1);
    const std::string fields = json_text("type", kind) + json_text("name", name);
    Preset::Type type = Preset::TYPE_INVALID;
    if (trimmed(name).empty() || kind.find('@') != std::string::npos || !preset_type_of(kind, type))
    {
        trace(action, fields + json_text("error", "malformed_preset"));
        return;
    }
    Tab *tab = wxGetApp().get_tab(type);
    if (tab == nullptr || tab->get_presets() == nullptr)
    {
        trace(action, fields + json_text("error", "unknown_tab"));
        return;
    }
    if (tab->get_presets()->find_preset(name) == nullptr)
    {
        trace(action, fields + json_text("error", "no_preset"));
        return;
    }
    // The list's handler leaves a physical printer for a printer preset picked by its own name
    if (type == Preset::TYPE_PRINTER)
        wxGetApp().preset_bundle->physical_printers.unselect_printer();
    const bool selected = tab->select_preset(name);
    trace(action, fields + json_text("result", yes_no(selected)) +
                      json_text("preset_selected", tab->get_presets()->get_selected_preset_name()));
}

// The folder of the run lists: calibration_runs under the data directory
std::string runs_folder()
{
    return Luminary::data_dir() + "/calibration_runs";
}

// The mark of a test's list as its file holds it, the line break taken off; null where there is no mark
std::string mark_field(const std::string &folder, const std::string &test_id)
{
    boost::nowide::ifstream in(folder + "/runs_" + test_id + ".mark", std::ios::binary);
    if (!in)
        return ", \"mark\": null";
    std::ostringstream text;
    text << in.rdbuf();
    std::string mark = text.str();
    while (!mark.empty() && (mark.back() == '\n' || mark.back() == '\r'))
        mark.pop_back();
    return json_text("mark", mark);
}

// runs: the open test's list as its files hold it, every run whatever printer or filament made it, in the list's
// order: the numbers, the file names, the mark. A list that cannot be read writes its error with the reader's word
void run_runs(Plater &plater, const std::string &action)
{
    const Luminary::CalibrationPtr &calibration = plater.model().calibration();
    if (!plater.is_calibration_open() || !calibration)
    {
        trace(action, json_text("error", "no_test"));
        return;
    }
    // The list of the test with the object it was opened with
    const std::string folder = runs_folder();
    const std::string test_id = Luminary::calibration_offering_id(calibration->recipe());
    std::string why;
    const std::vector<Luminary::CalibrationRun> runs = Luminary::calibration_runs_load(folder, test_id, &why);
    std::string numbers;
    std::vector<std::string> files;
    for (const Luminary::CalibrationRun &run : runs)
    {
        numbers += (numbers.empty() ? "" : ", ") + std::to_string(run.number);
        files.push_back(run.file_name);
    }
    std::string fields = ", \"numbers\": [" + numbers + "]" + json_list("files", files) + mark_field(folder, test_id);
    if (!why.empty())
        fields += json_text("error", "list_unread") + json_text("why", why);
    trace(action, fields);
}

// The state line's fields: whether the keyboard is in the window of the 3D view's canvas or of the canvas shown (the
// Preview's while the Preview is shown), whether the application is the active one, and the mouse buttons ImGui holds
// down (imgui_buttons: left 1, right 2, middle 4, summed; the text none where there is no ImGui context)
std::string keyboard_fields(Plater &plater)
{
    const wxWindow *focus = wxWindow::FindFocus();
    const auto holds = [focus](const GLCanvas3D *canvas)
    {
        return focus != nullptr && canvas != nullptr && canvas->get_wxglcanvas() == focus;
    };
    const bool on_canvas = holds(plater.canvas3D()) || holds(plater.get_current_canvas3D());
    const std::string fields = json_text("keyboard_on_canvas", yes_no(on_canvas)) +
                               json_text("app_active", yes_no(wxGetApp().IsActive()));
    if (ImGui::GetCurrentContext() == nullptr)
        return fields + json_text("imgui_buttons", "none");
    const ImGuiIO &io = ImGui::GetIO();
    const int buttons = (io.MouseDown[0] ? 1 : 0) | (io.MouseDown[1] ? 2 : 0) | (io.MouseDown[2] ? 4 : 0);
    return fields + json_int("imgui_buttons", buttons);
}

// Runs one action; false when it closed the frame, which ends the script
bool run_action(const Step &step)
{
    const std::string &action = step.action;
    if (!step.error.empty())
    {
        trace(action, json_text("error", step.error));
        return true;
    }
    Plater *plater_ptr = wxGetApp().plater();
    if (plater_ptr == nullptr)
    {
        trace(action, json_text("error", "no_plater"));
        return true;
    }
    Plater &plater = *plater_ptr;
    std::string rest;

    if (action == "close")
    {
        trace(action, "");
        if (wxGetApp().mainframe != nullptr)
            wxGetApp().mainframe->Close(true);
        return false;
    }
    if (after_prefix(action, "open:", rest))
        run_open(plater, action, rest);
    else if (after_prefix(action, "app_open:", rest))
        run_app_open(plater, action, rest);
    else if (after_prefix(action, "app_drop:", rest))
        run_app_drop(plater, action, rest);
    else if (after_prefix(action, "app_import:", rest))
        run_app_import(plater, action, rest);
    else if (after_prefix(action, "set:", rest))
        run_commit(plater, action, "set", rest);
    else if (after_prefix(action, "unset:", rest))
        run_commit(plater, action, "unset", rest);
    else if (after_prefix(action, "pending:", rest))
        run_commit(plater, action, "pending", rest);
    else if (after_prefix(action, "extruder:", rest))
        run_commit(plater, action, "extruder", rest);
    else if (after_prefix(action, "option:", rest))
        run_option(action, rest);
    else if (after_prefix(action, "extruders:", rest))
    {
        int count = 0;
        if (!parse_digits(rest, count) || count < 1)
            trace(action, json_text("error", "malformed_count"));
        else
        {
            wxGetApp().sidebar().set_printer_extruders_count(count);
            trace(action, json_int("n", count));
        }
    }
    else if (after_prefix(action, "page:", rest))
        run_page(action, rest);
    else if (after_prefix(action, "jump:", rest))
        run_jump(action, rest);
    else if (after_prefix(action, "error:", rest))
        run_error(plater, action, rest);
    else if (action == "view:prepare" || action == "view:preview")
    {
        plater.select_view_3D(action == "view:prepare" ? "3D" : "Preview");
        trace(action, "");
    }
    else if (action == "slice")
    {
        plater.reslice();
        trace(action, "");
    }
    else if (action == "update")
    {
        plater.schedule_background_process();
        trace(action, "");
    }
    else if (action == "invalidate")
    {
        plater.force_invalidate_slice();
        trace(action, "");
    }
    else if (action == "exit:gcode")
    {
        plater.export_gcode(false);
        trace(action, "");
    }
    else if (action == "exit:send")
    {
        plater.send_gcode();
        trace(action, "");
    }
    else if (action == "exit:script")
    {
        plater.export_to_script();
        trace(action, "");
    }
    else if (action == "exit:upload_name")
        trace(action, json_text("upload_name", plater.get_upload_filename()));
    else if (action == "export:stl")
    {
        plater.export_stl_obj(false, false);
        trace(action, "");
    }
    else if (action == "save_as")
        trace(action, json_text("result", yes_no(plater.export_3mf())));
    // Saved through the frame, which writes the file and marks the project saved
    else if (after_prefix(action, "save:", rest))
        trace(action, json_text("path", rest) +
                          json_text("result", yes_no(wxGetApp().mainframe->save_project_as(from_u8(rest)))));
    else if (after_prefix(action, "move:", rest))
        run_move(plater, action, rest);
    else if (after_prefix(action, "select:", rest))
        run_select(plater, action, rest);
    else if (action == "arrange")
    {
        // Whether Arrange was enabled when it was pressed: the press is sent either way, as the key sends it
        const bool enabled = plater.can_arrange();
        plater.arrange(false);
        trace(action, json_text("can_arrange", yes_no(enabled)));
    }
    else if (action == "undo")
    {
        plater.undo();
        trace(action, "");
    }
    else if (action == "redo")
    {
        plater.redo();
        trace(action, "");
    }
    else if (action == "new_project")
    {
        plater.new_project();
        trace(action, "");
    }
    else if (after_prefix(action, "undo_to:", rest))
        run_undo_to(plater, action, rest);
    else if (after_prefix(action, "lock:", rest))
        run_lock(plater, action, rest);
    else if (action == "lock_tokens")
        trace(action, lock_tokens_field());
    else if (action == "drag:begin" || action == "drag:end")
    {
        plater.set_calibration_test_drag(action == "drag:begin");
        trace(action, "");
    }
    else if (after_prefix(action, "breach:", rest))
        run_breach(plater, action, rest);
    else if (after_prefix(action, "fields:", rest))
        run_fields(plater, action, rest);
    else if (action == "menu")
        run_menu(action);
    else if (after_prefix(action, "menu_pick:", rest))
        run_menu_pick(plater, action, rest);
    else if (action == "window")
        run_window(plater, action);
    else if (after_prefix(action, "win:", rest))
        run_win(plater, action, rest);
    else if (after_prefix(action, "frame:", rest))
        run_frame(action, rest);
    else if (action == "sidebar:collapse" || action == "sidebar:expand")
        run_sidebar(plater, action, false, action == "sidebar:collapse");
    else if (action == "preview:legend" || action == "preview:sidebar")
        run_sidebar(plater, action, true, action == "preview:legend");
    else if (after_prefix(action, "theme:", rest))
        run_theme(action, rest);
    else if (after_prefix(action, "preset:", rest))
        run_preset(action, rest);
    else if (action == "runs")
        run_runs(plater, action);
    else if (action == "state")
        trace(action, keyboard_fields(plater));
    else if (action == "counters")
        trace(action, std::string(", \"counters\": ") + counters_object());
    else if (action == "shown_lines")
        trace(action, as_fields(plater.calibration_shown_lines()));
    else
        trace(action, json_text("error", "unknown_action"));
    return true;
}

// Each group arms the next at its time before it runs, so the groups keep their times whatever each takes, and a
// modal loop an action enters runs the later groups from inside it
void run_group(size_t index)
{
    if (index >= s_groups.size() || s_ended)
        return;
    if (index + 1 < s_groups.size())
        after_ms(s_groups[index + 1].front().ms - elapsed_ms(), [index]() { run_group(index + 1); });
    for (const Step &step : s_groups[index])
        if (!run_action(step))
        {
            s_ended = true;
            return;
        }
}

// ---- the drawn menu trace -----------------------------------------------------------------------

#ifndef __APPLE__
// How often the drawn menus are read while PREFLIGHT_DRAWN_MENU_TRACE is set, in milliseconds
constexpr int DRAWN_MENU_TRACE_MS = 50;

// The timer that reads them, deleted with the frame, and the last line written less its time
wxTimer *s_drawn_menu_timer = nullptr;
std::string s_drawn_menu_fields;

// Appends one line to the trace's file where what the frame's probe reads differs from the line before, the time
// apart: t_ms on the script's clock, then the probe's fields
void trace_drawn_menus()
{
    const std::string path = env("PREFLIGHT_DRAWN_MENU_TRACE");
    const MainFrame *frame = wxGetApp().mainframe;
    if (path.empty() || frame == nullptr || frame->IsBeingDeleted())
        return;
    const std::string fields = frame->drawn_menu_probe();
    if (fields == s_drawn_menu_fields)
        return;
    s_drawn_menu_fields = fields;
    boost::nowide::ofstream out(path, std::ios::app | std::ios::binary);
    out << "{\"t_ms\": " << std::to_string(elapsed_ms()) << ", " << fields << "}\n" << std::flush;
}

// PREFLIGHT_DRAWN_MENU_TRACE=<file>: the drawn menu bar and its open menus are read every DRAWN_MENU_TRACE_MS from
// the moment the main window is up until the frame is destroyed, and a line is written on each change, so a test waits
// for a state and not for a time. On the Mac the bar's menus are the system's own, and nothing is read or written.
void start_drawn_menu_trace()
{
    MainFrame *frame = wxGetApp().mainframe;
    if (env("PREFLIGHT_DRAWN_MENU_TRACE").empty() || frame == nullptr || s_drawn_menu_timer != nullptr)
        return;
    s_drawn_menu_timer = new wxTimer();
    s_drawn_menu_timer->Bind(wxEVT_TIMER, [](wxTimerEvent &) { trace_drawn_menus(); });
    frame->Bind(wxEVT_DESTROY,
                [frame](wxWindowDestroyEvent &event)
                {
                    event.Skip();
                    if (event.GetWindow() != frame || s_drawn_menu_timer == nullptr)
                        return;
                    s_drawn_menu_timer->Stop();
                    delete s_drawn_menu_timer;
                    s_drawn_menu_timer = nullptr;
                });
    trace_drawn_menus();
    s_drawn_menu_timer->Start(DRAWN_MENU_TRACE_MS);
}
#endif

} // namespace

void on_window_up(GUI_App &)
{
    s_start = std::chrono::steady_clock::now();
#ifndef __APPLE__
    start_drawn_menu_trace();
#endif
    const std::string script = env("PREFLIGHT_CAL_SCRIPT");
    if (script.empty())
        return;
    s_groups = parse_script(script);
    if (!s_groups.empty())
        after_ms(s_groups.front().front().ms, []() { run_group(0); });
}

} // namespace DSKY::CalibrationTestHooks
